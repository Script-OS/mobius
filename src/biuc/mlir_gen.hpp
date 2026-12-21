// 纯 $IR 规则集 AST → MLIR 生成（docs/compile.md §1 流程⑤ / §3；transform.hpp IR_RULE_SET）
//
// 本头文件实现「输入一个新的 MLIR 上下文、返回一个 ModuleOp 节点」的降级函数
//（MLIR C++ API，mlir/ 头；C API 仅冒烟测试 mlir_smoke_test 仍在使用）：
//   mlir::OwningOpRef<mlir::ModuleOp> generateIR(mlir::MLIRContext &ctx,
//                                                const AST &root,
//                                                std::u8string_view moduleName)
//
// 分工（三个头文件的依赖链 mlir_util.hpp ← mlir_exp.hpp ← mlir_gen.hpp）：
//   - mlir_util.hpp：与规则无关的生成辅助（IrGenState、模块名 mangle、常量 / 全局字符串、
//     runtime C 函数声明、外部调用）；
//   - mlir_exp.hpp：commonExp 求值 lowering（帧即求值栈，docs/grammar/exp.md §9）；
//   - 本头文件：语句级规则表 irGenTable + 通用分派 irDispatch + generateIR。
//
// 表驱动：$IR 规则 → MLIR 生成的规则表 irGenTable（RuleKey → 生成回调 IrGenHandler）
// 与通用分派函数 irDispatch——parent 的直接 AST 子节点按表查回调生成 MLIR 节点，
// 全部追加到目标 block（module body / func body）。新增 $IR 规则只需「表加一行 + 实现
// 一个 handler」，generateIR / irDispatch 不再改动（$IR/macro_* 运行期注册语义仍留空）。
//
// - root 必须为 $IR/module（由 builtin/moduleRoot 经 SyntaxConvert 转换得到，
//   见 compile.hpp 注册的 moduleRoot 转换规则）：根节点形态固定为降级入口，
//   不做表项；其子节点生成的 MLIR 节点被添加到当前创建的 MLIR module 节点中
//   （mlir::ModuleOp::create + body 追加）。
// - $IR/func 生成 func.func（mlir::func::FuncOp::create）：函数签名符合 BIU_FN 要求
//   （biu_ptr(runtime_ctx*, biu_ptr, biu_ptr)，docs/runtime/runtime.h）——
//   function_type = (ptr, ptr, ptr) -> ptr；subId 0 = biu_module$init$<名>、
//   subId 1 = biu_module$macro$<名> 入口（docs/runtime/layout.md §6.2），
//   名 = 规范模块全名（含 package 首段）逐段 mangle（见 irMangleModuleName）。
// - 函数体（func.func 的 body region）：先按承载 block 的表达式峰值预扫描规划帧容量，
//   在 block 入口插入 biu_frame_current + biu_frame_enter（被调用方建帧 / 挂链 / 切换
//   ctx->callerFrame，docs/runtime/layout.md §2.1/§2.5），再按表降级语句，末尾插入
//   biu_frame_leave + func.return %callee（init 入口返回构造好的 module 对象）。
// - 使用 C++ API：调用方需在 MLIRContext 的 DialectRegistry 中注册 func / llvm 方言
//   （本函数内 getOrLoadDialect 确保已加载）；MLIR 上下文由调用方创建并持有
//   （函数只读使用，不创建、不销毁）。
// - 错误语义：root 非 $IR/module、$IR/module 直接子节点非 AST、未知 $IR 节点、
//   $IR/func 的 subId 非法、表达式求值未实现的节点 → 抛 error
//   （file:row:col: 消息，与 parser.hpp 一致）。
//
// header-only（inline）：biuc_core / compiler 目标不链接 MLIR，仅包含本头的目标
//（当前为 test/mlir_gen_test.cpp）需链接 libMLIR.so + 系统 libLLVM-20.so
//（C++ API 实现全部位于 libMLIR.so；libMLIRCAPIIR.a 等 C API 静态库仅冒烟测试使用，
// 见 CMakeLists.txt 与 docs/compile.md §1/§9）。

#ifndef BIUC_MLIR_GEN_HPP
#define BIUC_MLIR_GEN_HPP

#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"     // func::FuncOp / func::FuncDialect
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"  // LLVM::LLVMDialect
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h" // cf::BranchOp / cf::CondBranchOp
#include "mlir/Dialect/SCF/IR/SCF.h"                  // 表达式级 and/or 短路仍用 scf.if

#include "mlir_util.hpp" // IrGenState + 生成辅助（含 parser.hpp / transform.hpp）
#include "mlir_exp.hpp"  // 表达式求值 lowering（帧即求值栈）
#include "decorator.hpp" // $IR/decorated 形状（docs/grammar/decorator.md §2/§4）
#include "class.hpp"     // $IR/class 形状（docs/grammar/class.md §2/§4）

namespace biuc
{
    // 嵌套声明点（def / class / interface / enum）求值时临时关闭 Self 表达式上下文解析；
    // 退出后恢复外层函数体的解析状态，避免外层方法的 Self 泄漏到内层声明。
    struct IrSelfResolutionGuard
    {
        IrGenState &state;
        bool saved;

        explicit IrSelfResolutionGuard(IrGenState &s)
            : state(s), saved(s.resolveSelfExpr)
        {
            state.resolveSelfExpr = false;
        }
        ~IrSelfResolutionGuard() { state.resolveSelfExpr = saved; }

        IrSelfResolutionGuard(const IrSelfResolutionGuard &) = delete;
        IrSelfResolutionGuard &operator=(const IrSelfResolutionGuard &) = delete;
    };

    // 表驱动分派（定义见下：规则表就位后统一实现；$IR/func 的函数体降级需要它）
    inline void irDispatch(IrGenState &state, const AST &parent);
    // 按**节点自身**分派（与 irDispatch 相对——后者分派的是 parent 的子节点）。
    // 用于「显式生成某一条语句」的场合：类成员（$IR/var_def / $IR/def / …）要生成的是
    // 那个节点本身，而不是它的载荷（docs/grammar/class.md §5）。
    inline void irDispatchNode(IrGenState &state, const AST &node);

    // $IR/import_bind 的**绑定名**（写入模块变量环境的名字）：
    //   subId 2（末段模块成员变量）→ 第 2 个 token（绑定名）；subId 0/1 → 第 1 个 token。
    // 预扫描（编下标）与生成（biu_scope_define）必须用同一份取法，否则编译期下标与
    // 运行期追加顺序会错位（docs/grammar/exp.md §9.8 的核心不变量）。
    inline std::u8string irImportBoundName(const AST &bind)
    {
        return irTokenText(bind, bind.subId == 2 ? 1 : 0);
    }

    // $IR/import（docs/grammar/import.md §5）：[package 段 +] 逐段 biu_import 链 + scope 绑定
    inline void irGenerateImport(IrGenState &state, const AST &node)
    {
        mlir::MLIRContext &ctx = state.ctx;
        mlir::OpBuilder &builder = state.builder;
        mlir::Location loc = state.nodeLoc(node); // import 语句位置（docs/compile.md §11）
        state.loc = loc;
        mlir::Type ptr = irPtrType(ctx);

        const AST *pkg = nullptr;
        std::vector<const AST *> segs;
        std::vector<const AST *> binds;
        for (const AST *child : irAstChildren(node))
        {
            if (std::get<1>(child->rule) == u8"import_pkg")
            {
                if (pkg != nullptr)
                    throw error(*node.filename, node.position, "generateIR：$IR/import 只能有一个 import_pkg");
                pkg = child;
            }
            else if (std::get<1>(child->rule) == u8"import_seg")
                segs.push_back(child);
            else if (std::get<1>(child->rule) == u8"import_bind")
                binds.push_back(child);
            else
                throw error(*node.filename, node.position,
                            "generateIR：$IR/import 的子节点只能是 import_pkg / import_seg / import_bind");
        }
        if (binds.empty() || (segs.empty() && pkg == nullptr))
            throw error(*node.filename, node.position, "generateIR：$IR/import 缺少 import_pkg/import_seg 或 import_bind");

        // 语义高亮：import 路径段为 namespace；模块绑定也是 namespace，from-import
        // 绑定为 variable。builtin 目标（无 package 段的唯一 builtin 模块）额外带
        // defaultLibrary。路径/绑定 token 的源码位置由 importSyntaxConvert 保留。
        const bool builtinImport = pkg == nullptr && segs.size() == 1 &&
                                   irTokenText(*segs.front(), 0) == u8"builtin";
        if (pkg != nullptr)
            irRecordHighlight(state, pkg->position, irTokenText(*pkg, 0),
                              HighlightTokenKind::Namespace);
        for (const AST *seg : segs)
            irRecordHighlight(state, seg->position, irTokenText(*seg, 0),
                              HighlightTokenKind::Namespace,
                              builtinImport ? HIGHLIGHT_MOD_DEFAULT_LIBRARY : 0);
        for (const AST *bind : binds)
        {
            const bool isVar = bind->subId == 2;
            std::vector<const TokenStream::Token *> words;
            importCollectWords(*bind, words);
            if (words.empty())
                continue;
            const size_t boundIndex = words.size() - 1;
            for (size_t i = 0; i < words.size(); ++i)
                irRecordHighlight(state, words[i]->position, words[i]->data,
                                  isVar ? HighlightTokenKind::Variable : HighlightTokenKind::Namespace,
                                  HIGHLIGHT_MOD_READONLY |
                                      (i == boundIndex ? HIGHLIGHT_MOD_DECLARATION : 0u) |
                                      (builtinImport ? HIGHLIGHT_MOD_DEFAULT_LIBRARY : 0u));
        }

        // import 只出现在函数体（$IR/func 的承载 block）内：ctx / module 取自块参数
        if (!state.ctxArg || !state.calleeArg)
            throw error(*node.filename, node.position, "generateIR：$IR/import 必须位于 $IR/func 的函数体内");
        mlir::Value ctxValue = state.ctxArg;
        mlir::Value moduleValue = state.calleeArg;
        // LLVM 方言要求被引用符号在本 module 作用域内可见 → 先声明 runtime C 函数
        mlir::Block *moduleBody = irModuleBodyOf(state.block);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/import 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        // 链根：package 段。包根可有 <package name>.biu 实现，import_pkg 的第二个 token
        // 标记是否存在；存在时链根 biu_import 传入包根 init，无实现仍传 NULL。
        // modules[i] = 链上第 i 个模块实例；首段模块的下标由 import_pkg.subId 给出
        //（0 = package 段本身；1 = 包内第一段）。builtin 等全局模块无 import_pkg（链根 = NULL）。
        mlir::Value base; // 空 = 根模块（NULL base_mod）
        std::vector<mlir::Value> modules;
        std::u8string fullName;
        size_t firstIdx = 0;
        if (pkg != nullptr)
        {
            const std::u8string pkgName = irTokenText(*pkg, 0);
            if (pkgName.empty())
                throw error(*node.filename, node.position, "generateIR：$IR/import_pkg 缺少 package 名 token");
            if (pkg->subId > 1)
                throw error(*node.filename, node.position, "generateIR：$IR/import_pkg 的 subId 非法");
            firstIdx = pkg->subId;
            const bool packageHasSource = irTokenText(*pkg, 1) == u8"1";
            if (state.moduleName == pkgName)
            {
                // 当前 module 就是包根：链根直接复用当前 module，避免自导入/自初始化。
                base = state.calleeArg;
                modules.push_back(base);
            }
            else
            {
                mlir::Value pkgInitFn = irNull(builder);
                if (packageHasSource)
                {
                    std::u8string symbol = u8"biu_module$init$" + irMangleModuleName(pkgName);
                    llvm::StringRef symbolRef(reinterpret_cast<const char *>(symbol.data()), symbol.size());
                    irDeclareInitFn(moduleBody, symbolRef);
                    pkgInitFn = builder.create<mlir::LLVM::AddressOfOp>(
                        loc, ptr, mlir::FlatSymbolRefAttr::get(&ctx, symbolRef));
                }
                mlir::Value pkgBytes = irBytesLiteral(state, pkgName);
                base = irCall(state, "biu_import", /*hasResult=*/true,
                              mlir::ValueRange{ctxValue, irNull(builder), pkgBytes, pkgInitFn});
                base = irGuardValue(state, base);
                modules.push_back(base);
            }
            fullName = pkgName;
        }
        // 规范模块段逐段下行：完整名 = package 名 + "." + 段…（模块对象 body[0] 与入口符号
        // 的 mangle 输入即该完整名，与 compile_manager 的 moduleFullName 一致）
        for (const AST *seg : segs)
        {
            const std::u8string segment = irTokenText(*seg, 0);
            if (segment.empty())
                throw error(*node.filename, node.position, "generateIR：$IR/import_seg 缺少段名 token");
            if (!fullName.empty())
                fullName += u8'.';
            fullName += segment;
            mlir::Value nameBytes = irBytesLiteral(state, segment);
            // 第 4 实参 = 目标 init 入口（BIU_FN）；目录型 module（无源文件）传 NULL
            mlir::Value initFn;
            if (seg->subId != 0)
            {
                std::u8string symbol = u8"biu_module$init$" + irMangleModuleName(fullName);
                llvm::StringRef symbolRef(reinterpret_cast<const char *>(symbol.data()), symbol.size());
                irDeclareInitFn(moduleBody, symbolRef);
                initFn = builder.create<mlir::LLVM::AddressOfOp>(loc, ptr,
                                                                mlir::FlatSymbolRefAttr::get(&ctx, symbolRef));
            }
            else
            {
                initFn = irNull(builder);
            }
            mlir::Value baseArg = base ? base : irNull(builder); // 无 package 段的首个调用 → 根模块
            mlir::Value imported = irCall(state, "biu_import", /*hasResult=*/true,
                                          mlir::ValueRange{ctxValue, baseArg, nameBytes, initFn});
            imported = irGuardValue(state, imported);
            base = imported;
            modules.push_back(imported);
        }

        if (firstIdx >= modules.size())
            throw error(*node.filename, node.position,
                        "generateIR：$IR/import_pkg 的首段下标超出链长（缺 import_seg）");

        for (const AST *bind : binds)
        {
            const size_t kind = bind->subId; // 0 = 首段模块；1 = 末段模块；2 = 末段模块成员变量
            if (kind > 2)
                throw error(*node.filename, node.position, "generateIR：$IR/import_bind 的 subId 非法");
            mlir::Value value;
            const std::u8string bindName = irImportBoundName(*bind);
            if (kind == 2)
            {
                const std::u8string varName = irTokenText(*bind, 0);
                if (varName.empty() || bindName.empty())
                    throw error(*node.filename, node.position, "generateIR：$IR/import_bind 缺少变量名/绑定名 token");
                mlir::Value varBytes = irBytesLiteral(state, varName);
                value = irCall(state, "biu_get", /*hasResult=*/true,
                               mlir::ValueRange{ctxValue, modules.back(), varBytes});
                value = irGuardValue(state, value);
            }
            else
            {
                if (bindName.empty())
                    throw error(*node.filename, node.position, "generateIR：$IR/import_bind 缺少绑定名 token");
                // kind 0（首段模块）在链上的下标由 import_pkg.subId 给出（0 = package 段本身）
                value = kind == 0 ? modules[firstIdx] : modules.back();
            }
            mlir::Value bindBytes = irBytesLiteral(state, bindName);
            mlir::Value isConst = irBool(builder, true);
            irCall(state, "biu_scope_define", /*hasResult=*/false,
                   mlir::ValueRange{ctxValue, moduleValue, bindBytes, value, isConst});
            irGuardPending(state);
        }
    }

    // $IR/exp（表达式语句，docs/grammar/exp.md §9）：栈式求值 → 丢弃结果。
    // 表达式子树（builtin/expression-stmt，subId = CommonExpId）由 mlir_exp.hpp 降级：
    // 中间结果 push 进本帧临时槽、消费后 pop，峰值已在 irGenerateFunc 阶段规划进帧容量。
    inline void irGenerateExp(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/exp 必须位于 $IR/func 的函数体内");
        irLowerExpStatement(state, node);
    }

    // $IR/pass 与 $IR/macro_*：无生成代码（pass 为无操作；macro 的运行期注册语义留空，
    // docs/compile.md §6.2）。
    inline void irGenerateNoop(IrGenState &, const AST &) {}

    // ---- 类成员定向模式（docs/grammar/class.md §4）----
    // state.prefillInst / state.memberOwner 非空时，定义生成器**不做名字绑定**，改为把
    // 产出的对象写进成员槽：实例成员 → 成员预填充函数里的实例；类成员 → 类对象。
    inline bool irIsMemberMode(const IrGenState &state)
    {
        return state.prefillInst || state.memberOwner;
    }

    // 返回 true 表示已由成员模式处理，调用方应结束本语句的生成。
    //   bindSelf = true：该成员是**实例方法**（`def`）→ 写成员槽前先把 self 槽挂到当前
    //   实例（biu_func_obj_bind_self）。类方法（memberOwner 模式）与 `let f = someFunc`
    //   这类函数**值**成员不传 true，其 self 保持 NULL。
    inline bool irBindMemberDefinition(IrGenState &state, const std::u8string &name,
                                       mlir::Value value, bool isConst, bool bindSelf = false)
    {
        if (!irIsMemberMode(state))
            return false;
        const mlir::Value owner = state.prefillInst ? state.prefillInst : state.memberOwner;
        // 类成员（类方法 / 嵌套类型）定义即只读；实例成员按声明（let 可写 / 其余只读）。
        const bool constTag = state.memberOwner ? true : isConst;
        // 实例方法：只有**实例**预填充模式才绑定 self；类方法（memberOwner 模式）
        // 绑定的是 **Self 上下文槽**（body[1] = 所属 class），self 槽仍保持 NULL。
        if (bindSelf)
        {
            if (state.prefillInst)
                irCall(state, "biu_func_obj_bind_self", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg, value, state.prefillInst});
            else
                irCall(state, "biu_func_obj_bind_self_type", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg, value, owner});
        }
        irFramePush(state, state.memberScratch, irBytesLiteral(state, name));
        irCallTyped(state.builder, "biu_member_def", mlir::IntegerType::get(&state.ctx, 1),
                    mlir::ValueRange{state.ctxArg, owner, irFrameRead(state, state.memberScratch),
                                     value, irBool(state.builder, constTag)},
                    state.loc);
        return true;
    }

    // 类型参数相关代码生成辅助（docs/grammar/def.md §4 / class.md §5）。
    // 未特化声明点：创建命名 type_var 占位符（pin=true）并绑定为 TypeParam；调用方负责
    // 块作用域 push/pop 与最终 unpin（非延迟绑定立即 unpin；装饰链挂到 DeferredBind）。
    inline void irBindTypeParamPlaceholders(IrGenState &state, const AST &declNode,
                                            const std::vector<std::u8string> &names,
                                            std::vector<mlir::Value> &created)
    {
        for (const std::u8string &name : names)
        {
            mlir::Value nameBytes = irBytesLiteral(state, name);
            mlir::Value tv = irCall(state.builder, "biu_named_type_var", /*hasResult=*/true,
                                    mlir::ValueRange{state.ctxArg, nameBytes,
                                                     irBool(state.builder, true)},
                                    state.loc);
            created.push_back(tv);
            if (state.scope == nullptr)
                throw error(*declNode.filename, declNode.position,
                            "generateIR：类型参数声明缺少编译期作用域表");
            const size_t idx = state.typeParamValues.size();
            state.typeParamValues.push_back(tv);
            if (!state.scope->bindTypeParam(name, idx))
                throw error(*declNode.filename, declNode.position,
                            "generateIR：类型参数「" +
                                std::string(reinterpret_cast<const char *>(name.data()), name.size()) +
                                "」在当前词法作用域重复定义");
        }
    }

    inline mlir::Value irAnyTypeValue(IrGenState &state)
    {
        return irCall(state.builder, "biu_builtin_var_at", /*hasResult=*/true,
                      mlir::ValueRange{state.ctxArg,
                                       irI64(state.builder, static_cast<int64_t>(BIU_BUILTIN_ANY))},
                      state.loc);
    }

    // 实际类型参数值落帧变量（函数体 / 类预填充 / 默认值 thunk 共用）。变量约束为 Any，
    // 值是运行时取得的类型对象；名字绑定为 const。
    inline void irEmitFrameTypeParamVarDef(IrGenState &state, const AST &declNode,
                                           const std::u8string &name, mlir::Value value,
                                           size_t relativeSlot,
                                           HighlightTokenKind kind = HighlightTokenKind::Variable)
    {
        mlir::Type i1 = mlir::IntegerType::get(&state.ctx, 1);
        mlir::Value anyValue = irAnyTypeValue(state);
        irCallTyped(state.builder, "biu_var_def", i1,
                    mlir::ValueRange{state.ctxArg, state.frame,
                                     irI64(state.builder,
                                           static_cast<int64_t>(state.frameVarBase + relativeSlot)),
                                     irBytesLiteral(state, name), anyValue, value,
                                     irBool(state.builder, true)},
                    state.loc);
        if (state.scope != nullptr &&
            !state.scope->bindFrameVar(name, relativeSlot, true, kind))
            throw error(*declNode.filename, declNode.position,
                        "generateIR：类型参数「" +
                            std::string(reinterpret_cast<const char *>(name.data()), name.size()) +
                            "」在当前词法作用域重复定义");
    }

    inline void irEmitClosureTypeParamVarDef(IrGenState &state, const AST &declNode,
                                             const std::u8string &name, mlir::Value value,
                                             mlir::Value closure, size_t closureSlot,
                                             HighlightTokenKind kind = HighlightTokenKind::Variable)
    {
        mlir::Type i1 = mlir::IntegerType::get(&state.ctx, 1);
        mlir::Value anyValue = irAnyTypeValue(state);
        irCallTyped(state.builder, "biu_closure_var_def", i1,
                    mlir::ValueRange{state.ctxArg, closure,
                                     irI64(state.builder,
                                           static_cast<int64_t>(closureSlot)),
                                     irBytesLiteral(state, name), anyValue, value,
                                     irBool(state.builder, true)},
                    state.loc);
        if (state.scope != nullptr &&
            !state.scope->bindClosureVar(name, closureSlot, true, kind))
            throw error(*declNode.filename, declNode.position,
                        "generateIR：类型参数「" +
                            std::string(reinterpret_cast<const char *>(name.data()), name.size()) +
                            "」在当前 closure 中重复定义");
    }

    inline void irUnpinTypeParams(IrGenState &state, const std::vector<mlir::Value> &values)
    {
        for (mlir::Value value : values)
            (void)irCall(state.builder, "biu_gc_unpin", /*hasResult=*/true,
                         mlir::ValueRange{state.ctxArg, value}, state.loc);
    }

    // 记录「延迟绑定」（docs/grammar/decorator.md §4）：定义在 $IR/decorated 内生成时只产出
    // 对象，落点与值记在这里，等装饰链自下而上算完再由 irGenerateDecorated 写入运行期。
    //   place: 0 = 模块 closure（biu_scope_var_def）/ 1 = 函数 closure（biu_closure_var_def）
    //          / 2 = 栈帧（biu_var_def，index 为**绝对**帧槽 = frameVarBase + 序数）
    inline void irDeferBind(IrGenState &state, const std::u8string &name, int place,
                            size_t index, mlir::Value value, bool bindSelf = false)
    {
        state.deferred->active = true;
        state.deferred->name = name;
        state.deferred->place = place;
        state.deferred->index = index;
        state.deferred->value = value;
        state.deferred->bindSelf = bindSelf;
    }

    // $IR/var_def（变量定义与初始化，docs/grammar/var.md §5/§6）：let / const 语句。
    //
    // 公共前半段（两条路径共用）：
    //   ① 类型约束子表达式（有 $IR/var_type 时）降到求值栈槽 0
    //   ② 初始化子表达式（有 $IR/var_init 时）降到下一槽
    //   ③ name = biu_bytes_new(变量名)；type = ①的结果 或 biu_builtin_var_at(Any)；
    //      value = ②的结果 或 NULL（builtin.None）；读完弹出 ①② 的临时槽
    //
    // 存放位置按 `state.moduleScope` 二分（var.md §2）：
    //   * **模块作用域**（$IR/func subId 0 的承载 block 顶层）→ 模块 closure：
    //     biu_scope_var_def(ctx, callee, name, type, value, isConst)。callee 就是模块对象，
    //     与 irGenerateImport 取同一个 state.calleeArg。closure 槽号由 generateIR 的
    //     预扫描（irBindModuleScope）按源码顺序算好，此处只查不建。**不占帧槽。**
    //   * **函数作用域**（嵌套 block，如 `if` 分支体，docs/grammar/if.md §4.1）→ 本函数栈帧：
    //     biu_var_def(frame, frameVarBase + nextVarSlot, …)，并 bindFrameVar 记录函数级
    //     相对序数（后续语句的 Var 解析靠它）。
    //
    // **「无约束 = Any」是编译期义务**：源省略 `:` 时这里显式生成
    // biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)，绝不把 NULL 当 Any 传给运行时
    //（NULL 在 var_desc 类型槽里恒为 builtin.None，见 layout.h / var.md §5）。
    inline void irGenerateVarDef(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/var_def 必须位于 $IR/func 的函数体内");
        if (node.subId > 1)
            throw error(*node.filename, node.position, "generateIR：$IR/var_def 的 subId 必须为 0（let）或 1（const）");
        const AST *nameNode = irVarDefPayload(node, u8"var_name");
        if (nameNode == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/var_def 缺少 $IR/var_name 子节点");
        const std::u8string name = irTokenText(*nameNode, 0);
        if (name.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/var_def 缺少变量名 token");
        const bool isConst = node.subId == 1;
        irRecordHighlight(state, nameNode->position, name,
                          irIsMemberMode(state) ? HighlightTokenKind::Property
                                                : HighlightTokenKind::Variable,
                          HIGHLIGHT_MOD_DECLARATION |
                              (isConst ? HIGHLIGHT_MOD_READONLY : 0u));

        const mlir::Location saved = state.loc;
        const mlir::Location stmtLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(stmtLoc))
            state.loc = stmtLoc;

        IrExpStack stack;
        bool hasType = false;
        bool hasInit = false;
        if (const AST *typeExpr = irVarDefExpression(node, u8"var_type"))
        {
            irLowerExp(state, stack, *typeExpr); // 结果 → 槽 0
            hasType = true;
        }
        if (const AST *initExpr = irVarDefExpression(node, u8"var_init"))
        {
            irLowerExp(state, stack, *initExpr); // 结果 → 下一槽
            hasInit = true;
        }
        // 类型与初始化共占 hasType + hasInit 个槽（顺序求值、结果都留在栈上）
        const size_t typeSlot = 0;
        const size_t initSlot = hasType ? 1 : 0;

        mlir::Value typeValue;
        if (hasType)
        {
            typeValue = irFrameRead(state, typeSlot);
        }
        else
        {
            // 编译期义务：省略约束 → 显式取 builtin.Any 对象（不是 NULL）
            typeValue = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                               mlir::ValueRange{state.ctxArg,
                                                irI64(state.builder, static_cast<int64_t>(BIU_BUILTIN_ANY))});
        }
        mlir::Value valueValue = hasInit ? irFrameRead(state, initSlot) : irNull(state.builder);
        mlir::Value nameValue = irBytesLiteral(state, name);

        // 类成员模式（docs/grammar/class.md §4）：let / const 成员在成员预填充函数里
        // 求值后直接写进实例槽（类型约束由类的成员索引表在 biu_member_def 里校验）。
        if (irIsMemberMode(state))
        {
            // 类成员模式：不带装饰链 → 立即写成员槽；带装饰链 → 记 place 3，由装饰链
            // 末端（irBindDeferredValue）把最终值写进成员槽。两者都**不做名字绑定**。
            if (state.deferred == nullptr)
                irBindMemberDefinition(state, name, valueValue, isConst);
            else
                irDeferBind(state, name, /*place=*/3, /*index=*/0, valueValue);
            if (hasInit)
                irFramePop(state, initSlot);
            if (hasType)
                irFramePop(state, typeSlot);
            return;
        }

        // 弹出临时槽（先弹高槽），结果已由 var_desc 持有
        if (hasInit)
            irFramePop(state, initSlot);
        if (hasType)
            irFramePop(state, typeSlot);

        mlir::Type i1 = mlir::IntegerType::get(&state.ctx, 1);
        // 被内层函数捕获的变量落**本函数 closure**（docs/grammar/def.md §5）：帧随本函数
        // 返回即失效，内层函数只能经 closure 链读到它。帧槽因此不递增，改用 closure 槽序。
        const bool captured = irIsCapturedName(state.closurePlan, name);
        if (state.moduleScope)
        {
            // 模块级：落模块 closure（persistent，随 module 存活）。槽号由预扫描确定，
            // 这里只校验它在册（不在册 = 预扫描与生成顺序不一致 → 生成代码与规划不符）。
            if (state.scope != nullptr && !state.scope->closureVarIndexOf(name).has_value())
                throw error(*node.filename, node.position,
                            "generateIR：模块级变量「" + std::string(name.begin(), name.end()) +
                                "」未在预扫描（irBindModuleScope）中登记");
            // 声明的返回类型是 bool（i1），用带类型的调用并丢弃结果；失败经 ctx->exception 反映
            irCallTyped(state.builder, "biu_scope_var_def", i1,
                        mlir::ValueRange{state.ctxArg, state.calleeArg, nameValue, typeValue, valueValue,
                                         irBool(state.builder, isConst)},
                        state.loc);
        }
        else if (captured)
        {
            const size_t closureSlot = state.nextClosureSlot;
            irCallTyped(state.builder, "biu_closure_var_def", i1,
                        mlir::ValueRange{state.ctxArg,
                                         irCall(state.builder, "biu_frame_closure", /*hasResult=*/true,
                                                mlir::ValueRange{state.ctxArg, state.frame}, state.loc),
                                         irI64(state.builder, static_cast<int64_t>(closureSlot)), nameValue,
                                         typeValue, valueValue, irBool(state.builder, isConst)},
                        state.loc);
            // 绑定在本函数的 closure 层：本函数自己的引用按 depth 0 解析到它，
            // 内层函数按 depth ≥ 1 解析到它（scope.hpp 的层栈）。
            if (state.scope != nullptr &&
                !state.scope->bindClosureVar(name, closureSlot, isConst, HighlightTokenKind::Variable))
                throw error(*node.filename, node.position,
                            "generateIR：变量「" + std::string(name.begin(), name.end()) +
                                "」在本函数 closure 中重复定义（闭包分析结果不一致）");
            ++state.nextClosureSlot;
        }
        else
        {
            const size_t frameSlot = state.frameVarBase + state.nextVarSlot;
            irCallTyped(state.builder, "biu_var_def", i1,
                        mlir::ValueRange{state.ctxArg, state.frame,
                                         irI64(state.builder, static_cast<int64_t>(frameSlot)), nameValue,
                                         typeValue, valueValue, irBool(state.builder, isConst)},
                        state.loc);
            // 名字绑定：**定义之后**才可见（`let x = x` 的右侧仍解析到外层）。
            // 绑定的是**函数级相对序数**（nextVarSlot），不是已加 frameVarBase 的槽号——
            // VarBinding::index 的语义是「帧变量区下标」，irLowerVar 会在其上加 frameVarBase。
            if (state.scope != nullptr)
            {
                const bool bound =
                    state.scope->bindFrameVar(name, state.nextVarSlot, isConst,
                                              HighlightTokenKind::Variable);
                if (!bound)
                    throw error(*node.filename, node.position,
                                "generateIR：变量「" + std::string(name.begin(), name.end()) +
                                    "」在当前词法作用域重复定义（VarRegister 阶段应已报错）");
            }
            ++state.nextVarSlot;
        }
        state.loc = saved;
    }

    // $IR/assign（赋值语句，docs/grammar/assign.md §4）：`目标 = 值`。
    //
    // 三条通路（目标分类见 mlir_exp.hpp 的 irAssignClassify；**没有编译期拒绝档**）：
    //   Var    → 编译期解析出位置；const / builtin 导出 → **编译期报错**；否则按槽号写：
    //            Frame   → biu_frame_var_set(ctx, frame, frameVarBase+index, v)
    //            Closure → biu_closure_var_set(ctx, closure, index, v)
    //   Member → base 求值到槽 0、值求值到槽 1，再 biu_set(ctx, base, 名字 bytes, 值)
    //   Other  → 目标求值到槽 0（Ref / FuncCall 按 keep-ref）、值求值到槽 1，
    //            再 biu_ref_assign(ctx, 目标, 值)——目标不是 ref / setter 无效 → 运行期置错
    // 语句本身不产出值：两条临时槽用完即弹（与 $IR/exp 的收尾同款）。
    inline void irGenerateAssign(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/assign 必须位于 $IR/func 的函数体内");
        const std::vector<const AST *> parts = irAstChildren(node);
        if (parts.size() != 2)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/assign 必须恰有 2 个子表达式（目标 / 值）");
        const AST &targetNode = *parts[0];
        const AST &valueNode = *parts[1];

        const mlir::Location saved = state.loc;
        const mlir::Location stmtLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(stmtLoc))
            state.loc = stmtLoc;

        const AssignTargetKind kind = irAssignClassify(targetNode);
        IrExpStack stack;
        mlir::Type i1 = mlir::IntegerType::get(&state.ctx, 1);

        if (kind == AssignTargetKind::Var)
        {
            const AST &target = irStripParens(targetNode);
            const std::u8string name = irExpText(target, 0);
            if (state.scope == nullptr)
                throw error(*target.filename, target.position,
                            "generateIR：赋值目标缺少编译期作用域表（docs/grammar/assign.md §3.1）");
            const std::optional<VarBinding> binding = state.scope->resolve(name);
            if (!binding)
                irUndefinedVar(target, name);
            irRecordHighlight(state, target.position, name, binding->kind,
                              irHighlightBindingModifiers(*binding));
            const std::string shown(reinterpret_cast<const char *>(name.data()), name.size());
            if (binding->place == VarPlace::Builtin)
                throw error(*target.filename, target.position,
                            "不能给 builtin 导出变量赋值：" + shown +
                                "（docs/grammar/assign.md §3.1）");
            if (binding->isConst)
                throw error(*target.filename, target.position,
                            "不能给 const 变量赋值：" + shown + "（docs/grammar/assign.md §3.1）");

            const size_t valueSlot = irLowerExp(state, stack, valueNode); // 槽 0
            const mlir::Value value = irFrameRead(state, valueSlot);
            if (binding->place == VarPlace::Frame)
            {
                irCallTyped(state.builder, "biu_frame_var_set", i1,
                            mlir::ValueRange{state.ctxArg, state.frame,
                                             irI64(state.builder,
                                                   static_cast<int64_t>(state.frameVarBase + binding->index)),
                                             value},
                            state.loc);
            }
            else
            {
                // Closure：与读路径同一起点/跳转（不缓存 callee closure——import 会替换）
                const mlir::Value closure = irResolveClosure(state, *binding);
                irCallTyped(state.builder, "biu_closure_var_set", i1,
                            mlir::ValueRange{state.ctxArg, closure,
                                             irI64(state.builder, static_cast<int64_t>(binding->index)), value},
                            state.loc);
            }
            irFramePop(state, valueSlot);
            stack.depth = 0;
        }
        else if (kind == AssignTargetKind::Member)
        {
            const AST &target = irStripParens(targetNode);
            const size_t baseSlot = irLowerExp(state, stack, irExpChild(target, 0)); // 槽 0
            const AST &memberSuffix = irExpChild(target, 1);
            const std::u8string member = irLastToken(memberSuffix);                 // `.名` 的末 token
            if (const TokenStream::Token *memberToken = irLastTokenNode(memberSuffix))
                irRecordHighlight(state, memberToken->position, memberToken->data,
                                  HighlightTokenKind::Property);
            const size_t valueSlot = irLowerExp(state, stack, valueNode);           // 槽 1
            mlir::Value nameBytes = irBytesLiteral(state, member);
            irCall(state, "biu_set", /*hasResult=*/false,
                   mlir::ValueRange{state.ctxArg, irFrameRead(state, baseSlot), nameBytes,
                                    irFrameRead(state, valueSlot)});
            irFramePop(state, valueSlot);
            irFramePop(state, baseSlot);
            stack.depth = 0;
        }
        else
        {
            const size_t targetSlot = irLowerAssignTarget(state, stack, targetNode); // 槽 0
            const size_t valueSlot = irLowerExp(state, stack, valueNode);            // 槽 1
            irCallTyped(state.builder, "biu_ref_assign", i1,
                        mlir::ValueRange{state.ctxArg, irFrameRead(state, targetSlot),
                                         irFrameRead(state, valueSlot)},
                        state.loc);
            irFramePop(state, valueSlot);
            irFramePop(state, targetSlot);
            stack.depth = 0;
        }

        state.loc = saved;
    }

    // $IR/if（if-elif-else 链，docs/grammar/if.md §4）：**语句级 CFG**（cf.cond_br）。
    //
    // 子节点是源码顺序的 $IR/if_branch；每支 { $IR/if_cond{条件}, $IR/if_body{语句…} }，
    // else 支只有 $IR/if_body。生成形状（三分支为例；`cond_br` 的第一目标是「条件为真」）：
    //
    //   ^cur:  %c0 = biu_bool_test(ctx, <cond0>)
    //          cf.cond_br %c0, ^then0, ^else0
    //   ^then0: <body0>; cf.br ^join
    //   ^else0: %c1 = biu_bool_test(ctx, <cond1>)      ; 条件只在需要时求值
    //           cf.cond_br %c1, ^then1, ^else1
    //   ^then1: <body1>; cf.br ^join
    //   ^else1: <body2>; cf.br ^join
    //   ^join:
    //
    // 因此：条件只在需要时求值；命中一支后其余分支不可达 —— 即「执行完 block 内容后
    // 跳出当前 ifStmt 所在的 sub-block」。
    //
    // 为什么不用 scf.if（if.md §4）：scf.if 的 region 必须是**单块**，而循环体的
    // break / continue 要求在「循环内部的 if 分支体」里跳到循环之外的块。语句级控制流
    // 统一走 CFG 后，区域嵌套不再限制跳转。
    //
    // 运行期判据：biu_bool_test 严格真值化 —— 恰为 builtin.Bool.True/False 取真值，
    // 其它（含 NULL / 非符号量）**置 ctx->exception 并给 false**（即「条件不是 Bool 类型时
    // 运行时报错」，且不进入任何分支）。
    //
    // 帧与作用域：条件结果占槽 0、读完立即弹出（与 $IR/exp 同纪律）；分支体内
    // moduleScope = false（变量落本函数栈帧而非模块 closure）、压入一层块作用域，
    // 体内的 $IR/var_def 因而在块内可见、块外不可见（var.md §2）。帧容量已由
    // irExpPeakOfBlock / irVarFrameCountOfBlock 递归统计（mlir_exp.hpp）。
    inline void irGenerateIf(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/if 必须位于 $IR/func 的函数体内");
        const std::vector<const AST *> branches = irIfBranches(node);
        if (branches.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/if 至少需要 1 个分支");

        const mlir::Location savedLoc = state.loc;
        mlir::Location nodeLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(nodeLoc))
            state.loc = nodeLoc;

        // 链的入口 = 调用方当前的块（必须在建新块**之前**取：新建的块不一定紧邻它）
        mlir::Block *cur = state.block;
        // 汇合块：所有分支走完都跳到这里，后续语句在它里面继续生成
        mlir::Block *joinBlock = irNewBlock(state); // 新建后 state.block == joinBlock

        // 在某块的末尾生成条件（求值栈槽 0 → biu_bool_test → i1 → 立即弹槽）
        const auto emitCond = [&state](mlir::Block *block, const AST &cond) -> mlir::Value {
            irSetBlock(state, block);
            IrExpStack stack;
            const size_t slot = irLowerExp(state, stack, cond);
            mlir::Value value = irCallTyped(state, "biu_bool_test",
                                            mlir::IntegerType::get(&state.ctx, 1),
                                            mlir::ValueRange{state.ctxArg, irFrameRead(state, slot)});
            irFramePop(state, slot);
            // 非 Bool 条件会在 biu_bool_test 内置错；真值化失败后不得进入任何分支。
            value = irGuardValue(state, value);
            return value;
        };

        // 在 block 里生成某分支的语句体（块作用域 push/pop + moduleScope=false）。
        // 生成后仍未终结 → 补 cf.br ^join（条件控制流里没有别的落点）。
        const auto buildBody = [&state, joinBlock](const AST &bodyNode, mlir::Block *block) {
            irSetBlock(state, block);
            const bool savedModuleScope = state.moduleScope;
            state.moduleScope = false; // 分支体内的变量落本函数栈帧（var.md §2）
            if (state.scope != nullptr)
                irDebugPushBlockScope(state, bodyNode);
            irDispatch(state, bodyNode);
            if (state.scope != nullptr)
                irDebugPopBlockScope(state);
            state.moduleScope = savedModuleScope;
            // 语句体里可能嵌了 if / loop：控制流停在**它们的汇合块**（不是 block 本身），
            // 因此续接必须从当前块出发（插入点已在 state.block 末尾）。
            if (!irTerminated(state.block))
                state.builder.create<mlir::cf::BranchOp>(state.loc, joinBlock);
        };

        // 递归构建第 index 支：条件在 cur 里求值，else 块里继续下一支
        std::function<void(size_t, mlir::Block *)> buildBranch =
            [&](size_t index, mlir::Block *block) {
                if (index >= branches.size())
                {
                    // 末支缺席（没有 else）：直接落到汇合块
                    irSetBlock(state, block);
                    state.builder.create<mlir::cf::BranchOp>(state.loc, joinBlock);
                    return;
                }
                const AST &branch = *branches[index];
                const AST *cond = irIfCondOf(branch);
                if (cond == nullptr)
                {
                    // else 支：语句体直接落在本块里
                    buildBody(irIfBodyOf(branch), block);
                    return;
                }
                const mlir::Value condValue = emitCond(block, *cond);
                // emitCond 可能因条件表达式/真值化的异常 guard 追加继续块；分支
                // 必须从当前（成功路径）块出发，而不是最初的 block。
                mlir::Block *condEnd = state.block;
                mlir::Block *thenBlock = irNewBlock(state);
                mlir::Block *elseBlock = irNewBlock(state);
                irSetBlock(state, condEnd);
                state.builder.create<mlir::cf::CondBranchOp>(state.loc, condValue, thenBlock,
                                                             mlir::ValueRange{}, elseBlock,
                                                             mlir::ValueRange{});
                buildBody(irIfBodyOf(branch), thenBlock);
                buildBranch(index + 1, elseBlock);
            };

        buildBranch(0, cur);
        irSetBlock(state, joinBlock);
        state.loc = savedLoc;
    }

    // $IR/loop（while / for / block，docs/grammar/loop.md §4）：语句级 CFG。
    //
    //   subId 1 = while： ^cur: cf.br ^cond
    //                     ^cond: <条件> → biu_bool_test → cf.cond_br ^body, ^exit
    //                     ^body: <语句体>; cf.br ^cond
    //                     ^exit:
    //   subId 2 = for  ： ^cur: <迭代对象求值> → biu_iter_new → 隐藏帧槽; cf.br ^cond
    //                     ^cond: biu_iter_done(隐藏槽) → cf.cond_br ^exit, ^body
    //                     ^body: biu_iter_next(隐藏槽) → biu_var_def(迭代变量); <语句体>; cf.br ^cond
    //                     ^exit:
    //   subId 3 = block： ^cur: cf.br ^body
    //                     ^body: <语句体>; cf.br ^exit
    //                     ^exit:
    //
    // continue 的去处 = ^cond（while / for）或 ^exit（block，但 isLoop = false → 报错）；
    // break 的去处 = ^exit。循环栈（state.loops）在生成期间入栈、退出时弹栈。
    //
    // 帧与作用域：迭代变量是**本函数栈帧的局部变量**（moduleScope = false + 一层块作用域），
    // 因此只在体内可见（loop.md §5）；隐藏的迭代器槽与具名帧变量共用 nextVarSlot 计数器，
    // 由 irFrameVarCountOfBlock 递归计入帧容量（mlir_exp.hpp）。
    inline void irGenerateLoop(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/loop 必须位于 $IR/func 的函数体内");
        const size_t kind = irLoopKindOf(node);
        const bool isWhile = kind == static_cast<size_t>(LoopKind::While);
        const bool isFor = kind == static_cast<size_t>(LoopKind::For);
        const bool isBlock = kind == static_cast<size_t>(LoopKind::Block);
        if (!isWhile && !isFor && !isBlock)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/loop 的 subId 必须为 1（while）/ 2（for）/ 3（block）");

        const mlir::Location savedLoc = state.loc;
        mlir::Location nodeLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(nodeLoc))
            state.loc = nodeLoc;

        const AST &bodyNode = irLoopBodyOf(node);
        const std::u8string label = irLoopLabelNameOf(node);

        // ① 区域块：block 区域没有独立的条件块（体即区域入口）
        mlir::Block *entryBlock = state.block;
        mlir::Block *condBlock = nullptr; // while / for 的条件块；block 区域为 nullptr
        if (!isBlock)
            condBlock = irNewBlock(state);
        mlir::Block *bodyBlock = irNewBlock(state);
        mlir::Block *exitBlock = irNewBlock(state);
        irSetBlock(state, entryBlock);

        // ② for：先求值迭代对象并落**隐藏帧槽**（跨块存活；运行期帧本身就是存储）
        size_t iterSlot = 0;
        if (isFor)
        {
            const AST *iterable = irLoopIterableOf(node);
            if (iterable == nullptr)
                throw error(*node.filename, node.position,
                            "generateIR：$IR/loop（for）缺少 $IR/loop_iterable 子节点");
            IrExpStack stack;
            const size_t valueSlot = irLowerExp(state, stack, *iterable);
            mlir::Value iter = irCall(state, "biu_iter_new", /*hasResult=*/true,
                                      mlir::ValueRange{state.ctxArg, irFrameRead(state, valueSlot)});
            irFramePop(state, valueSlot);
            iterSlot = state.frameVarBase + state.nextVarSlot; // 隐藏槽：不绑名字、不可见
            ++state.nextVarSlot;
            irFramePush(state, iterSlot, iter);
            irGuardPending(state);
        }

        // ③ 入口 → 区域首块（block 区域直接进体；while / for 先进条件块）
        state.builder.create<mlir::cf::BranchOp>(state.loc, isBlock ? bodyBlock : condBlock);

        // ④ 条件块
        if (isWhile)
        {
            const AST *cond = irLoopCondOf(node);
            if (cond == nullptr)
                throw error(*node.filename, node.position,
                            "generateIR：$IR/loop（while）缺少 $IR/loop_cond 子节点");
            irSetBlock(state, condBlock);
            IrExpStack stack;
            const size_t slot = irLowerExp(state, stack, *cond);
            mlir::Value condValue = irCallTyped(state, "biu_bool_test",
                                                mlir::IntegerType::get(&state.ctx, 1),
                                                mlir::ValueRange{state.ctxArg, irFrameRead(state, slot)});
            irFramePop(state, slot);
            condValue = irGuardValue(state, condValue);
            state.builder.create<mlir::cf::CondBranchOp>(state.loc, condValue, bodyBlock,
                                                         mlir::ValueRange{}, exitBlock,
                                                         mlir::ValueRange{});
        }
        else if (isFor)
        {
            // done() 为 true = 迭代已结束 → 退出；否则进入体取下一个元素
            irSetBlock(state, condBlock);
            mlir::Value doneValue = irCallTyped(state, "biu_iter_done",
                                                mlir::IntegerType::get(&state.ctx, 1),
                                                mlir::ValueRange{state.ctxArg, irFrameRead(state, iterSlot)});
            doneValue = irGuardValue(state, doneValue);
            state.builder.create<mlir::cf::CondBranchOp>(state.loc, doneValue, exitBlock,
                                                         mlir::ValueRange{}, bodyBlock,
                                                         mlir::ValueRange{});
        }

        // ⑤ 语句体（含 for 的迭代变量定义）
        irSetBlock(state, bodyBlock);
        const bool savedModuleScope = state.moduleScope;
        state.moduleScope = false; // 循环体内的变量落本函数栈帧（loop.md §5）
        if (state.scope != nullptr)
            irDebugPushBlockScope(state, bodyNode);
        if (isFor)
        {
            // 迭代变量：每次迭代重新定义（写同一个函数级槽），体内可见、体外不可见
            const std::u8string varName = irLoopVarNameOf(node);
            if (varName.empty())
                throw error(*node.filename, node.position, "generateIR：$IR/loop（for）缺少迭代变量名");
            if (const AST *nameNode = irLoopPartOf(node, u8"loop_var"))
                irRecordHighlight(state, nameNode->position, varName,
                                  HighlightTokenKind::Variable, HIGHLIGHT_MOD_DECLARATION);
            mlir::Value element = irCall(state, "biu_iter_next", /*hasResult=*/true,
                                         mlir::ValueRange{state.ctxArg, irFrameRead(state, iterSlot)});
            element = irGuardValue(state, element);
            mlir::Value nameValue = irBytesLiteral(state, varName);
            // 无约束 = Any 是编译期义务（var.md §5）：显式取 builtin.Any 对象
            mlir::Value anyType = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                                         mlir::ValueRange{state.ctxArg,
                                                          irI64(state.builder, static_cast<int64_t>(BIU_BUILTIN_ANY))});
            // 被内层函数捕获的迭代变量落 closure（与 var_def 同一纪律，docs/grammar/def.md §5）
            if (irIsCapturedName(state.closurePlan, varName))
            {
                const size_t closureSlot = state.nextClosureSlot;
                irCallTyped(state, "biu_closure_var_def", mlir::IntegerType::get(&state.ctx, 1),
                            mlir::ValueRange{state.ctxArg,
                                             irCall(state, "biu_frame_closure", /*hasResult=*/true,
                                                    mlir::ValueRange{state.ctxArg, state.frame}),
                                             irI64(state.builder, static_cast<int64_t>(closureSlot)),
                                             nameValue, anyType, element, irBool(state.builder, false)});
                if (state.scope != nullptr &&
                    !state.scope->bindClosureVar(varName, closureSlot, false,
                                                 HighlightTokenKind::Variable))
                    throw error(*node.filename, node.position,
                                "generateIR：迭代变量「" + std::string(varName.begin(), varName.end()) +
                                    "」在本函数 closure 中重复定义（闭包分析结果不一致）");
                ++state.nextClosureSlot;
            }
            else
            {
                const size_t varSlot = state.frameVarBase + state.nextVarSlot;
                irCallTyped(state, "biu_var_def", mlir::IntegerType::get(&state.ctx, 1),
                            mlir::ValueRange{state.ctxArg, state.frame,
                                             irI64(state.builder, static_cast<int64_t>(varSlot)), nameValue,
                                             anyType, element, irBool(state.builder, false)});
                if (state.scope != nullptr &&
                    !state.scope->bindFrameVar(varName, state.nextVarSlot, false,
                                               HighlightTokenKind::Variable))
                    throw error(*node.filename, node.position,
                                "generateIR：迭代变量「" + std::string(varName.begin(), varName.end()) +
                                    "」在当前词法作用域重复定义（SemanticCheck 阶段应已报错）");
                ++state.nextVarSlot;
            }
            // 迭代变量写入（含类型约束）失败后，体内语句不得继续执行。
            irGuardPending(state);
        }
        state.loops.push_back(IrLoopContext{label, condBlock == nullptr ? exitBlock : condBlock,
                                            exitBlock, !isBlock, &node, state.cleanups.size()});
        irDispatch(state, bodyNode);
        state.loops.pop_back();
        if (state.scope != nullptr)
            irDebugPopBlockScope(state);
        state.moduleScope = savedModuleScope;
        // 回边从**当前块**出发：体内可能嵌了 if / loop，控制流停在它们的汇合块
        if (!irTerminated(state.block))
            state.builder.create<mlir::cf::BranchOp>(state.loc, isBlock ? exitBlock : condBlock);

        // ⑥ 退出块：后续语句在这里继续生成
        irSetBlock(state, exitBlock);
        state.loc = savedLoc;
    }

    // break / continue 的目标解析（docs/grammar/loop.md §5）：循环栈由内向外找——
    //   无名字 → 最内层区域；
    //   有名字 → 第一个同名区域（内层遮蔽外层）；
    //   栈空 / 名字不存在 → 编译错误；continue 指向 block 区域 → 编译错误。
    inline const IrLoopContext &irResolveBreakTarget(const IrGenState &state, const AST &node,
                                                     bool isContinue)
    {
        const std::u8string name = irLoopNameOf(node, isContinue ? u8"continue" : u8"break");
        const char *keyword = isContinue ? "continue" : "break";
        if (state.loops.empty())
            throw error(*node.filename, node.position,
                        std::string(keyword) + " 语句必须位于 while / for / block 区域内（docs/grammar/loop.md §5）");
        if (name.empty())
        {
            const IrLoopContext &inner = state.loops.back();
            if (isContinue && !inner.isLoop)
                throw error(*node.filename, node.position,
                            "continue 只能用于循环（block 区域不是循环，docs/grammar/loop.md §5）");
            return inner;
        }
        for (size_t i = state.loops.size(); i-- > 0;)
        {
            if (state.loops[i].label != name)
                continue;
            if (isContinue && !state.loops[i].isLoop)
                throw error(*node.filename, node.position,
                            "continue 只能用于循环（「" + std::string(name.begin(), name.end()) +
                                "」是 block 区域，docs/grammar/loop.md §5）");
            return state.loops[i];
        }
        throw error(*node.filename, node.position,
                    std::string(keyword) + " 的目标标签不存在：「" + std::string(name.begin(), name.end()) +
                        "」（只能跳转到本函数内的循环/块区域，docs/grammar/loop.md §5）");
    }

    inline void irEmitCleanups(IrGenState &state, size_t targetDepth,
                               const std::function<void()> &finish);

    inline void irGenerateBreak(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/break 必须位于 $IR/func 的函数体内");
        const IrLoopContext &target = irResolveBreakTarget(state, node, /*isContinue=*/false);
        const mlir::Location saved = state.loc;
        const mlir::Location stmtLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(stmtLoc))
            state.loc = stmtLoc;
        irEnsureOpenBlock(state);
        const mlir::Block *breakTarget = target.breakTarget;
        const size_t cleanupDepth = target.cleanupDepth;
        irEmitCleanups(state, cleanupDepth, [&]() {
            state.builder.create<mlir::cf::BranchOp>(state.loc, const_cast<mlir::Block *>(breakTarget));
        });
        state.loc = saved;
    }

    inline void irGenerateContinue(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/continue 必须位于 $IR/func 的函数体内");
        const IrLoopContext &target = irResolveBreakTarget(state, node, /*isContinue=*/true);
        const mlir::Location saved = state.loc;
        const mlir::Location stmtLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(stmtLoc))
            state.loc = stmtLoc;
        irEnsureOpenBlock(state);
        const mlir::Block *continueTarget = target.continueTarget;
        const size_t cleanupDepth = target.cleanupDepth;
        irEmitCleanups(state, cleanupDepth, [&]() {
            state.builder.create<mlir::cf::BranchOp>(state.loc, const_cast<mlir::Block *>(continueTarget));
        });
        state.loc = saved;
    }

    // $IR/return（返回语句，docs/grammar/return.md §4）：**就地**断链 + llvm.return。
    //
    // 生成形态（带返回值时）：
    //   <求值取值子表达式>                    // 结果落求值栈（栈在语句边界恒为空 → 槽 0）
    //   %v = biu_frame_read(ctx, frame, slot)
    //   biu_frame_leave(ctx, %caller)         // 断链 + 还原 ctx->callerFrame
    //   llvm.return %v
    // 裸 return（无子节点）→ %v = null（builtin.None）。
    //
    // 三个要点：
    //   ① **不弹求值槽**：帧随即被销毁，弹槽没有意义；保留值在槽里可保证它在
    //      frame_leave 之前始终经帧可达（frame_leave 只断链、不分配 → 其间无 GC 窗口）。
    //   ② 返回值的**类型约束校验不在生成代码里**：由调用协议在调用点完成
    //      （消解 → biu_obj_is_type 判定，docs/runtime/call.md §4 第 9 步）——
    //      所有调用路径（含宿主直调 / 运算符 / 方法）行为一致，生成代码也更短。
    //   ③ llvm.return 是终结符 → 其后的语句由 irDispatch 的 irEnsureOpenBlock 放进新建
    //      死块，函数收尾时按「无前驱」剪除（与 break / continue 之后同一机制，
    //      docs/grammar/loop.md §4）。
    //
    // 为什么不需要 CFG 出口块：%caller 在函数入口取得（块支配的 SSA 值），任何块都能
    // 直接用于 frame_leave，因此不需要把返回值经块参数汇合到统一出口。
    // 生成 finally cleanup 链：从当前块出发，依次内联 cleanups[targetDepth..] 的 finally 体，
    // 最后在终结块调用 finish()。cleanup 体内的 return/break/continue 会递归生成外层链，
    // 因此本函数在体内已终结时直接停止。
    inline void irEmitCleanups(IrGenState &state, size_t targetDepth,
                               const std::function<void()> &finish)
    {
        // cleanup 的 finally 体内联会临时截断 cleanups/tryDispatch，让其中的 return/raise/
        // break 继续沿外层链处理；但内联完成后必须恢复原来的编译期栈，否则同一 try 中
        // 后续的语句（或另一个 break/continue）会看不到本层 finally/异常 dispatch。
        const std::vector<IrGenState::IrCleanup> savedCleanups = state.cleanups;
        const std::vector<mlir::Block *> savedTryDispatch = state.tryDispatch;
        for (size_t i = state.cleanups.size(); i-- > targetDepth;)
        {
            const IrGenState::IrCleanup entry = state.cleanups[i];
            if (entry.body == nullptr)
                continue;
            mlir::Region *region = state.block->getParent();
            if (region == nullptr)
                throw std::runtime_error("generateIR：cleanup 需要 region");
            mlir::Block *cur = state.block;
            mlir::Block *cleanupBlock = state.builder.createBlock(region);
            state.builder.setInsertionPointToEnd(cur);
            state.builder.create<mlir::cf::BranchOp>(state.loc, cleanupBlock);
            irSetBlock(state, cleanupBlock);
            state.cleanups.resize(i);
            state.tryDispatch.resize(entry.tryDepth);
            irDispatch(state, *entry.body);
            if (irTerminated(state.block))
            {
                state.cleanups = savedCleanups;
                state.tryDispatch = savedTryDispatch;
                return; // finally 内的 return / raise / break 已接管
            }
        }
        finish();
        state.cleanups = savedCleanups;
        state.tryDispatch = savedTryDispatch;
    }

    inline void irGenerateReturn(IrGenState &state, const AST &node)
    {
        if (!state.inDefBody || !state.ctxArg || !state.frame || !state.callerFrame)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/return 必须位于 def 函数体内（docs/grammar/return.md §3）");
        const mlir::Location saved = state.loc;
        const mlir::Location stmtLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(stmtLoc))
            state.loc = stmtLoc;
        irEnsureOpenBlock(state);

        mlir::Value value;
        const std::vector<const AST *> children = irAstChildren(node);
        if (children.empty())
        {
            value = irNull(state.builder); // 裸 return → builtin.None
        }
        else
        {
            if (children.size() != 1)
                throw error(*node.filename, node.position,
                            "generateIR：$IR/return 至多一个取值表达式");
            IrExpStack stack; // 语句边界的空求值栈：结果落在槽 0
            const size_t slot = irLowerExp(state, stack, *children.front());
            value = irFrameRead(state, slot);
        }

        irEmitCleanups(state, 0, [&]() {
            irCall(state.builder, "biu_frame_leave", /*hasResult=*/false,
                   mlir::ValueRange{state.ctxArg, state.callerFrame}, state.loc);
            state.builder.create<mlir::LLVM::ReturnOp>(state.loc, mlir::ValueRange{value});
        });
        state.loc = saved;
    }

    // ---- 异常语句（docs/grammar/exception.md）----
    inline void irGenerateRaise(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/raise 必须位于 $IR/func 的函数体内");
        const std::vector<const AST *> kids = irAstChildren(node);
        if (kids.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/raise 缺少表达式");
        irEnsureOpenBlock(state);
        IrExpStack stack;
        const size_t slot = irLowerExp(state, stack, *kids.front());
        mlir::Value value = irFrameRead(state, slot);
        irFramePop(state, slot);
        std::u8string fileText;
        if (node.filename != nullptr)
            fileText.assign(reinterpret_cast<const char8_t *>(node.filename->data()), node.filename->size());
        mlir::Value file = irStringPtr(state.builder, state.block, fileText);
        irCall(state, "biu_exception_raise", /*hasResult=*/false,
               mlir::ValueRange{state.ctxArg, value, file,
                                irI64(state.builder, node.position.row),
                                irI64(state.builder, node.position.col)});
        mlir::Value pending = irCallTyped(state, "biu_exception_pending",
                                     mlir::IntegerType::get(&state.ctx, 1),
                                     mlir::ValueRange{state.ctxArg});
        mlir::Block *target = nullptr;
        if (!state.tryDispatch.empty())
            target = state.tryDispatch.back();
        else
            target = state.exceptionExit;
        if (target == nullptr)
            throw error(*node.filename, node.position, "generateIR：raise 没有异常处理目标");
        mlir::Block *cur = state.block;
        mlir::Block *cont = irNewBlock(state);
        state.builder.setInsertionPointToEnd(cur);
        state.builder.create<mlir::cf::CondBranchOp>(state.loc, pending, target,
                                                      mlir::ValueRange{}, cont, mlir::ValueRange{});
        irSetBlock(state, cont);
    }

    inline void irGenerateTry(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/try 必须位于 $IR/func 的函数体内");
        mlir::Region *region = state.block->getParent();
        if (region == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/try 需要 region");
        const AST *tryBody = irTryBodyOf(node);
        if (tryBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/try 缺少 try_body");
        const std::vector<const AST *> excepts = irTryExcepts(node);
        const AST *finallyNode = irTryFinally(node);
        const AST *finallyBody = nullptr;
        if (finallyNode != nullptr)
        {
            finallyBody = irFinallyBody(*finallyNode);
            if (finallyBody == nullptr)
                throw error(*node.filename, node.position, "generateIR：$IR/finally 缺少 try_body");
        }

        // finally 入口保存的异常句柄需要跨 finally 体存活（可被 GC 回收的句柄对象存
        // 在帧槽里才可达）。为本 try 预留一个隐藏帧变量槽，与 cleanup/try alias 槽
        // 一样由帧容量规划计入。
        const size_t finallySaveSlot =
            finallyBody != nullptr ? state.frameVarBase + state.nextVarSlot++ : 0;
        // except 类型表达式求值期间挂起原异常的句柄槽（有类型化 except 时一个 try 共用）。
        const size_t exceptTypeSaveSlot =
            irTryHasTypedExcept(node) ? state.frameVarBase + state.nextVarSlot++ : 0;

        auto newBlock = [&]() { return state.builder.createBlock(region); };
        auto switchBlock = [&](mlir::Block *b) { irSetBlock(state, b); };

        mlir::Block *dispatchBlock = newBlock();
        mlir::Block *afterBlock = newBlock();
        mlir::Block *finallyBlock = finallyBody != nullptr ? newBlock() : nullptr;
        mlir::Block *propagateBlock = newBlock();
        mlir::Block *outerTarget = nullptr;
        if (!state.tryDispatch.empty())
            outerTarget = state.tryDispatch.back();
        else
            outerTarget = state.exceptionExit;
        if (outerTarget == nullptr)
            throw error(*node.filename, node.position, "generateIR：try 没有外层异常目标");

        // 每个 except 一个匹配入口；最后一个的 next 为 noMatch。
        std::vector<mlir::Block *> handlerBlocks;
        std::vector<mlir::Block *> matchBlocks;
        for (size_t i = 0; i < excepts.size(); ++i)
        {
            handlerBlocks.push_back(newBlock());
            matchBlocks.push_back(newBlock());
        }
        mlir::Block *noMatch = finallyBody != nullptr ? newBlock() : propagateBlock;

        // 语句序列 + 每条语句后的异常检查。
        auto emitBody = [&](const AST &body, mlir::Block *dispatch, mlir::Block *end,
                            bool branchEnd = true) {
            switchBlock(state.block); // caller passes current via state.block
            for (const AST *child : irAstChildren(body))
            {
                irEnsureOpenBlock(state);
                irDispatchNode(state, *child);
                if (irTerminated(state.block))
                {
                    irNewBlock(state);
                    continue;
                }
                mlir::Block *cur = state.block;
                mlir::Value pending = irCallTyped(state, "biu_exception_pending",
                                             mlir::IntegerType::get(&state.ctx, 1),
                                             mlir::ValueRange{state.ctxArg});
                mlir::Block *next = newBlock();
                state.builder.setInsertionPointToEnd(cur);
                state.builder.create<mlir::cf::CondBranchOp>(state.loc, pending, dispatch,
                                                              mlir::ValueRange{}, next,
                                                              mlir::ValueRange{});
                switchBlock(next);
            }
            if (branchEnd && !irTerminated(state.block))
                state.builder.create<mlir::cf::BranchOp>(state.loc, end);
        };

        // try 体
        const size_t outerTryDepth = state.tryDispatch.size();
        const size_t outerCleanupDepth = state.cleanups.size();
        state.tryDispatch.push_back(dispatchBlock);
        if (finallyBody != nullptr)
            state.cleanups.push_back(IrGenState::IrCleanup{finallyBody, outerTryDepth});
        emitBody(*tryBody, dispatchBlock, finallyBlock != nullptr ? finallyBlock : afterBlock);
        state.cleanups.resize(outerCleanupDepth);
        state.tryDispatch.resize(outerTryDepth);

        // dispatch：第一个 handler 入口；无 except 直接 noMatch。
        switchBlock(dispatchBlock);
        state.builder.create<mlir::cf::BranchOp>(state.loc,
                                                 handlerBlocks.empty() ? noMatch : handlerBlocks[0]);

        // 每个 handler：取当前异常、求值类型、匹配，再进入 match 块。
        for (size_t i = 0; i < excepts.size(); ++i)
        {
            mlir::Block *nextHandler = i + 1 < handlerBlocks.size() ? handlerBlocks[i + 1] : noMatch;
            switchBlock(handlerBlocks[i]);
            mlir::Block *typeFailBlock = nullptr;
            mlir::Value ex;
            mlir::Value type;
            if (const AST *typeExpr = irExceptType(*excepts[i]))
            {
                // 类型表达式求值期间挂起原异常，让表达式内部的失败检查能观察到
                // “新错误”；成功恢复原异常后匹配，失败则由 guard 进入 typeFailBlock
                // 清掉新异常、恢复原异常并交给后续 except/finally。
                typeFailBlock = newBlock();
                // newBlock 只创建块并移动 builder 插入点；重新切回 handler 块再生成
                // suspend / 类型表达式，否则代码会写进 typeFailBlock（支配关系错误）。
                switchBlock(handlerBlocks[i]);
                mlir::Value savedException =
                    irCall(state, "biu_exception_suspend", /*hasResult=*/true,
                           mlir::ValueRange{state.ctxArg});
                irFramePush(state, exceptTypeSaveSlot, savedException);
                mlir::Block *savedTarget = state.exceptionTargetOverride;
                state.exceptionTargetOverride = typeFailBlock;
                IrExpStack stack;
                const size_t ts = irLowerExp(state, stack, *typeExpr);
                state.exceptionTargetOverride = savedTarget;
                mlir::Value savedHandle = irFrameRead(state, exceptTypeSaveSlot);
                irCall(state, "biu_exception_resume", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg, savedHandle});
                (void)irFramePop(state, exceptTypeSaveSlot);
                type = irFrameRead(state, ts);
                irFramePop(state, ts);
                ex = irCall(state, "biu_exception_current", /*hasResult=*/true,
                            mlir::ValueRange{state.ctxArg});
            }
            else
            {
                ex = irCall(state, "biu_exception_current", /*hasResult=*/true,
                            mlir::ValueRange{state.ctxArg});
                type = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                              mlir::ValueRange{state.ctxArg,
                                               irI64(state.builder, BIU_BUILTIN_ANY)});
            }
            mlir::Value match = irCallTyped(state, "biu_obj_is_type",
                                            mlir::IntegerType::get(&state.ctx, 1),
                                            mlir::ValueRange{state.ctxArg, ex, type});
            state.builder.create<mlir::cf::CondBranchOp>(state.loc, match, matchBlocks[i],
                                                          mlir::ValueRange{}, nextHandler,
                                                          mlir::ValueRange{});

            // 匹配分支：取走异常（清空），绑定别名，执行分支体。
            switchBlock(matchBlocks[i]);
            mlir::Value taken = irCall(state, "biu_exception_take", /*hasResult=*/true,
                                       mlir::ValueRange{state.ctxArg});
            const AST *nameNode = irExceptName(*excepts[i]);
            if (nameNode != nullptr)
            {
                const std::u8string name = irTokenText(*nameNode, 0);
                if (const TokenStream::Token *nameToken = irLastTokenNode(*nameNode))
                    irRecordHighlight(state, nameToken->position, nameToken->data,
                                      HighlightTokenKind::Variable, HIGHLIGHT_MOD_DECLARATION);
                const size_t aliasSlot = state.frameVarBase + state.nextVarSlot++;
                if (state.scope != nullptr)
                {
                    irDebugPushBlockScope(state, *excepts[i]);
                    state.scope->bindFrameVar(name, state.nextVarSlot - 1, false,
                                              HighlightTokenKind::Variable);
                }
                mlir::Value nameBytes = irBytesLiteral(state.builder, state.block, state.ctxArg, name,
                                                       state.loc);
                mlir::Value any = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                                         mlir::ValueRange{state.ctxArg,
                                                          irI64(state.builder, BIU_BUILTIN_ANY)});
                irCallTyped(state, "biu_var_def", mlir::IntegerType::get(&state.ctx, 1),
                       mlir::ValueRange{state.ctxArg, state.frame,
                                        irI64(state.builder, (int64_t)aliasSlot), nameBytes, any,
                                        taken, irBool(state.builder, false)});
            }
            const size_t bodyOuterTryDepth = state.tryDispatch.size();
            const size_t bodyOuterCleanupDepth = state.cleanups.size();
            state.tryDispatch.push_back(nextHandler);
            if (finallyBody != nullptr)
                state.cleanups.push_back(IrGenState::IrCleanup{finallyBody, bodyOuterTryDepth});
            emitBody(*irExceptBody(*excepts[i]), nextHandler,
                     finallyBlock != nullptr ? finallyBlock : afterBlock);
            state.cleanups.resize(bodyOuterCleanupDepth);
            state.tryDispatch.resize(bodyOuterTryDepth);
            if (state.scope != nullptr && nameNode != nullptr)
                irDebugPopBlockScope(state);

            if (typeFailBlock != nullptr)
            {
                // 类型表达式失败：丢弃它产生的新异常，恢复原异常，再尝试后续 handler。
                switchBlock(typeFailBlock);
                irCall(state, "biu_exception_clear", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg});
                mlir::Value savedHandle = irFrameRead(state, exceptTypeSaveSlot);
                irCall(state, "biu_exception_resume", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg, savedHandle});
                (void)irFramePop(state, exceptTypeSaveSlot);
                state.builder.create<mlir::cf::BranchOp>(state.loc, nextHandler);
            }
        }

        // 无匹配 / 分支体异常：若有 finally 先执行，再重抛。
        if (finallyBody != nullptr)
        {
            switchBlock(noMatch);
            state.builder.create<mlir::cf::BranchOp>(state.loc, finallyBlock);
        }

        // finally：无论正常/异常都执行；之后按 pending 决定重抛或继续。
        if (finallyBlock != nullptr)
        {
            switchBlock(finallyBlock);
            // 异常传播进入 finally 时，先把活动异常与 trace 保存到 GC 根（隐藏帧槽），
            // 再以空异常状态执行完整 finally 体；否则语句边界的 pending 检查会在第一条
            // 语句后把原异常重新抛出。finally 内新异常或 return/break/continue 覆盖
            // 原路径：它们在到达下面的 restore 之前已经生成终结/跳转。
            mlir::Value savedException =
                irCall(state, "biu_exception_suspend", /*hasResult=*/true,
                       mlir::ValueRange{state.ctxArg});
            irFramePush(state, finallySaveSlot, savedException);
            // finally 的 raise 应直接传到外层：当前 tryDispatch 在此时是外层栈。
            emitBody(*finallyBody, propagateBlock, afterBlock, /*branchEnd=*/false);
            if (!irTerminated(state.block))
            {
                // 正常完成：finally 内若没有新异常，则恢复进入时的原异常；已有新异常
                // 时 resume 为 no-op，随后 pending 检查把新异常继续向外传播。
                mlir::Value savedHandle = irFrameRead(state, finallySaveSlot);
                irCall(state, "biu_exception_resume", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg, savedHandle});
                (void)irFramePop(state, finallySaveSlot);
                mlir::Value pending = irCallTyped(state, "biu_exception_pending",
                                             mlir::IntegerType::get(&state.ctx, 1),
                                             mlir::ValueRange{state.ctxArg});
                mlir::Block *cur = state.block;
                mlir::Block *next = newBlock();
                state.builder.setInsertionPointToEnd(cur);
                state.builder.create<mlir::cf::CondBranchOp>(state.loc, pending, propagateBlock,
                                                              mlir::ValueRange{}, next,
                                                              mlir::ValueRange{});
                switchBlock(next);
                state.builder.create<mlir::cf::BranchOp>(state.loc, afterBlock);
            }
        }

        // 重抛：把异常重新置为 error，跳到外层 dispatch/异常出口。
        switchBlock(propagateBlock);
        irCall(state, "biu_exception_rethrow", /*hasResult=*/false,
               mlir::ValueRange{state.ctxArg});
        state.builder.create<mlir::cf::BranchOp>(state.loc, outerTarget);

        switchBlock(afterBlock);
    }

    // $IR/func → func.func：sym_name 按 subId 区分入口，function_type 符合 BIU_FN。
    // 函数体：3 个 !llvm.ptr 块参数（ctx / callee / args）；入口处建帧（容量按承载 block
    // 的表达式槽位峰值规划）、按表降级语句、出口断链并还原 ctx->callerFrame，末尾
    // func.return %callee（init 入口返回构造好的 module 对象，docs/runtime/layout.md §6.2）。
    // 函数体收尾（语句级 CFG 的两个收尾义务，docs/grammar/loop.md §4）：
    //   ① 剪掉**不可达块**：break / continue 之后继续生成的那部分语句落在新建的死块里
    //      （AST 结构因此不被跳段），而这些块没有任何前驱。必须在终结符兜底之前处理，
    //      因为「无前驱块」是 convert-to-llvm 的盲区——它的 CFG 转换跳过不可达块，
    //      残留的 cf.br 会让 JIT 翻译失败（missing LLVMTranslationDialectInterface）。
    //   ② 终结符兜底：每个仍存在的块都必须以终结符收尾（典型来源：`while True:` 的退出块
    //      ——条件恒真、无人跳入，但仍是 cond_br 的分支目标）。用 llvm.unreachable 而非
    //      cf.br，语义上明确「不可达」，也避免制造额外的假汇合。
    // $IR/func（module 入口）与 $IR/def（用户函数）共用本函数。
    inline void irFinishFunctionBody(mlir::Region *region, mlir::Block *entryBlock,
                                     mlir::OpBuilder &builder, mlir::Location loc)
    {
        // 迭代剪除不可达块：删掉一批无前驱块后，原先仅由这些块到达的后继也可能
        // 变成无前驱（异常/清理链会制造这种多层死块），必须继续剪到不动点。
        for (;;)
        {
            llvm::SmallVector<mlir::Block *, 8> deadBlocks;
            for (mlir::Block &block : *region)
            {
                if (&block == entryBlock)
                    continue; // 入口块：函数体从它开始执行，天然无前驱
                if (block.hasNoPredecessors())
                    deadBlocks.push_back(&block);
            }
            if (deadBlocks.empty())
                break;
            for (mlir::Block *block : deadBlocks)
                block->erase();
        }
        for (mlir::Block &block : *region)
        {
            if (irTerminated(&block))
                continue;
            builder.setInsertionPointToEnd(&block);
            builder.create<mlir::LLVM::UnreachableOp>(loc);
        }
    }

    inline void irGenerateFunc(IrGenState &state, const AST &node)
    {
        mlir::MLIRContext &ctx = state.ctx;
        if (node.subId != 0 && node.subId != 1)
            throw error(*node.filename, node.position, "generateIR：$IR/func 的 subId 必须为 0（init）或 1（macro）");

        std::u8string symName = (node.subId == 0 ? u8"biu_module$init$" : u8"biu_module$macro$") +
                                irMangleModuleName(state.moduleName);

        // function_type = (ptr, ptr, ptr) -> ptr（BIU_FN：biu_ptr(runtime_ctx*, biu_ptr, biu_ptr)）
        mlir::Type ptr = irPtrType(ctx);
        mlir::Type inputs[3] = {ptr, ptr, ptr};
        mlir::Type outputs[1] = {ptr};
        mlir::FunctionType fnType = mlir::FunctionType::get(&ctx, inputs, outputs);

        // sym_name / function_type 属性由 FuncOp::create 内建
        //（StringRef 构造自 u8string：经 irMangleModuleName 后必为纯 ASCII——
        // 原样 ASCII 段或 "b64$" + base64 段，裸标识符安全）
        //
        // 函数的 Location 承载 DWARF 的 `!DISubprogram`（docs/compile.md §11）：
        // `FusedLoc(FileLineColLoc, DISubprogramAttr)` —— MLIR 的 DebugTranslation 从这里
        // 取 scope，才把函数体内每个 FileLineColLoc 翻成 `!DILocation`（行表的前提）。
        const llvm::StringRef symRef(reinterpret_cast<const char *>(symName.data()), symName.size());
        const mlir::Location nodeLoc = state.nodeLoc(node);
        mlir::Location funcLoc = nodeLoc;
        if (state.debug != nullptr && state.debug->enabled)
        {
            // DWARF 里 line 0 表示「无行号」，会让 !DILocation 无效 → 至少 1
            const unsigned line = node.position.row > 0 ? static_cast<unsigned>(node.position.row) : 1u;
            const mlir::StringAttr nameAttr = mlir::StringAttr::get(&ctx, symRef);
            auto subType = mlir::LLVM::DISubroutineTypeAttr::get(&ctx, {});
            auto subprogram = mlir::LLVM::DISubprogramAttr::get(
                &ctx, mlir::DistinctAttr::create(mlir::UnitAttr::get(&ctx)),
                state.debug->compileUnit, /*scope=*/nullptr, nameAttr, nameAttr,
                state.debug->file, line, line,
                mlir::LLVM::DISubprogramFlags::Definition, subType, {}, {});
            funcLoc = mlir::FusedLoc::get(&ctx, {nodeLoc}, subprogram);
        }
        mlir::func::FuncOp funcOp = mlir::func::FuncOp::create(funcLoc, symRef, fnType);

        // 先挂到目标 block（module body）：函数体的降级需要经父链定位 module（全局字符串常量）
        state.block->push_back(funcOp.getOperation());

        // 函数体：1 个 region、1 个 block；addEntryBlock 按 function_type 自动补 3 个
        // 入口参数（!llvm.ptr × 3 = BIU_FN 的 ctx / callee / args）
        mlir::Block *body = funcOp.addEntryBlock();

        // 承载 block = subNodes[0]（builtin/commonBlock，语法转换后仍属 builtin 规则集）
        if (node.subNodes.empty() || !std::holds_alternative<AST>(node.subNodes[0]))
            throw error(*node.filename, node.position, "generateIR：$IR/func 缺少承载 block 子节点");
        const AST &carrier = std::get<AST>(node.subNodes[0]);

        // runtime C 函数声明（LLVM 方言的符号可见性要求 + 帧原语）
        mlir::Block *moduleBody = irModuleBodyOf(body);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/func 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        // ---- 入口：栈帧生命周期（docs/runtime/layout.md §2.1/§2.5）----
        // 帧容量 = BIU_FRAME_VAR_BASE（固定头槽）+ 表达式槽位峰值（= 帧变量区基址）
        // + 本函数的帧局部变量数（docs/grammar/exp.md §9.8：编译期规划，运行期不扩容）。
        // 先取调用方帧存下，再建本帧并切换 ctx->callerFrame。
        // 承载 block 的**模块作用域**判定：subId 0 = biu_module$init$ 入口——文件根 block
        // 的语句就是模块初始化语句，其中的 `let` / `const` 落**模块 closure**（var.md §2）；
        // 因此它们**不占帧槽**。嵌套 block（如 `if` 分支体）内的变量定义才计入帧。
        const bool moduleScope = (node.subId == 0);
        // 闭包捕获计划（docs/grammar/def.md §5）：本函数体里被内层 `def` 访问的变量。
        // 模块作用域顶层的 `let` / `const` 落**模块 closure**（它是整条 closure 链的根，
        // 内层函数按深度自然可达），故不作为「本函数被捕获变量」——把它们当作已在更外层
        // 声明传给分析器，避免重复落一份到本函数自己的 closure 里。
        std::vector<std::u8string> outerNames;
        if (moduleScope && state.scope != nullptr)
            for (const AST *child : irAstChildren(carrier))
            {
                if (irIsVarDef(*child))
                {
                    const AST *nameNode = irVarDefPayload(*child, u8"var_name");
                    if (nameNode != nullptr)
                        outerNames.push_back(irTokenText(*nameNode, 0));
                }
                else if (irIsDefNode(*child))
                {
                    outerNames.push_back(irDefNameOf(*child));
                }
                else if (child->rule == RuleKey{IR_RULE_SET, u8"import"})
                {
                    for (const AST *sub : irAstChildren(*child))
                        if (std::get<1>(sub->rule) == u8"import_bind")
                            outerNames.push_back(irImportBoundName(*sub));
                }
            }
        const IrClosurePlan plan = irClosurePlanOf(carrier, {}, outerNames, moduleScope);
        // 峰值与帧变量数都**递归**统计（含 $IR/if 各分支体，见 mlir_exp.hpp）：
        // 分支体（$IR/if）内的表达式与 let 同样占本函数的帧容量。
        const size_t peak = irExpPeakOfBlock(carrier);
        // 帧变量槽数：模块作用域顶层的 let/const 落 closure（不占帧槽），**分支体内**的
        // 才是函数局部变量（docs/grammar/if.md §4）——按 moduleScope 二分统计；
        // 被内层捕获的声明落本函数 closure，也不占帧槽（docs/grammar/def.md §5）。
        const size_t frameVars = irFrameVarCountOfBlock(carrier, moduleScope, &plan);
        const bool debugMetadata = state.debugMetadata != nullptr;
        const size_t debugClosureSlot = peak + frameVars;
        mlir::OpBuilder entryBuilder(&ctx);
        entryBuilder.setInsertionPointToStart(body);
        mlir::Value callerFrame = irCall(entryBuilder, "biu_frame_current", /*hasResult=*/true,
                                         mlir::ValueRange{body->getArgument(0)}, nodeLoc);
        mlir::Value frame = irCall(entryBuilder, "biu_frame_enter", /*hasResult=*/true,
                                   mlir::ValueRange{body->getArgument(0),
                                                    irI64(entryBuilder, static_cast<int64_t>(
                                                        peak + frameVars + (debugMetadata ? 1 : 0)))},
                                   nodeLoc);
        // 模块作用域稳定环境：在打开本函数 closure、执行任何顶层 def/class/let/import 之前，
        // 按预扫描槽位总数预分配 module.body[1]；后续绑定优先填空槽，不替换 closure 元组，
        // 使顶层定义点保存的模块 closure 引用持续有效。模块宏入口（subId 1）不预分配。
        if (moduleScope && state.scope != nullptr)
        {
            (void)irCallTyped(entryBuilder, "biu_scope_reserve",
                              mlir::IntegerType::get(&ctx, 1),
                              mlir::ValueRange{body->getArgument(0), body->getArgument(1),
                                               irI64(entryBuilder, static_cast<int64_t>(
                                                   state.scope->closureVarCount()))},
                              nodeLoc);
        }
        if (debugMetadata)
        {
            irEmitDebugFrameEnter(entryBuilder, moduleBody, body->getArgument(0),
                                  body->getArgument(1), frame, debugClosureSlot, nodeLoc);
            irDebugBeginFunction(state, symName, peak, debugClosureSlot);
        }
        // 模块入口同样记录调用方帧（return.md §4）：模块作用域内不允许 `return`，此处
        // 仅为让 IrGenState 的不变量「函数体状态必有 callerFrame」无例外成立。
        state.callerFrame = callerFrame;

        // ---- 按需创建本函数作用域的 closure（docs/grammar/exp.md §9.8、def.md §5）----
        // 编译期判定有变量被内层函数捕获时才建：value[0] = 上层作用域 closure
        // （callee.__closure），变量槽由变量定义语句经 biu_closure_var_def 填充。
        if (plan.ownsClosure())
        {
            // 注意：父必须在**使用点**取，不能在入口缓存——即使模块 init 入口已预分配稳定
            // 模块 closure，运行期无空槽的旧追加路径仍可能替换 body[1]；调用方不得跨更新缓存。
            (void)irCall(entryBuilder, "biu_frame_open_closure", /*hasResult=*/true,
                   mlir::ValueRange{body->getArgument(0), frame,
                                    irCall(entryBuilder, "biu_callee_closure", /*hasResult=*/true,
                                           mlir::ValueRange{body->getArgument(0), body->getArgument(1)},
                                           nodeLoc),
                                    irI64(entryBuilder, static_cast<int64_t>(plan.captured.size()))},
                   nodeLoc);
        }

        // ---- 函数体：语句直接生成在入口块里，控制流按需追加新块（docs/grammar/loop.md §4）----
        // 直筒代码因此仍是**单块**函数体（与引入 CFG 之前完全一致的形状）；只有出现
        // if / while / for / block 时才追加块，且语句生成始终跟着「当前块」走：
        // 控制流结束时 state.block 已切到它的汇合块，后续语句与函数出口都在那里。
        IrGenState bodyState(ctx, body, state.moduleName, state.debug, state.scope, state.highlightTokens,
                             state.debugMetadata);
        bodyState.frameVarBase = peak; // 帧局部变量从求值栈峰值之后开始
        bodyState.moduleScope = moduleScope;
        bodyState.hasOwnClosure = plan.ownsClosure();
        bodyState.closurePlan = &plan;
        bodyState.setFuncArgs(body->getArgument(0), body->getArgument(1), frame);
        bodyState.loops.clear(); // 循环栈每函数独立（break / continue 不可跨函数）

        // 异常出口块：raise 在无 try 时跳到这里；由入口最终报告/传播。
        mlir::Block *exceptionBlock = bodyState.builder.createBlock(body->getParent());
        bodyState.exceptionExit = exceptionBlock;
        bodyState.builder.setInsertionPointToEnd(body);

        // 函数级词法作用域下的第一个控制流级作用域 = 函数体块；变量定义在降级过程中按
        // 源码顺序绑定名字（docs/grammar/var.md §4）。
        irSetBlock(bodyState, body);
        if (bodyState.scope != nullptr)
        {
            bodyState.scope->pushFunctionBoundary();
            irDebugPushBlockScope(bodyState, node);
            // 本函数自己的 closure 层：**只在拥有被捕获变量时**压入（运行期对应上面那次
            // biu_frame_open_closure），使内层函数按名解析到的 depth 与运行期链逐层对齐。
            if (plan.ownsClosure())
                bodyState.scope->pushFunctionClosureScope();
        }
        irDispatch(bodyState, carrier);
        if (bodyState.scope != nullptr)
        {
            if (plan.ownsClosure())
                bodyState.scope->popFunctionClosureScope();
            irDebugPopBlockScope(bodyState);
            bodyState.scope->popFunctionBoundary();
        }

        // ---- 出口：断链 + 还原调用方帧，然后返回被构造的 module 对象（callee）----
        // 位置 = **当前块**（可能是某个控制流的汇合块）。若当前块已被 break / continue
        // 之类终结（函数末尾的不可达代码），另起一块承载出口。
        irEnsureOpenBlock(bodyState);
        mlir::OpBuilder &exitBuilder = bodyState.builder;
        if (node.subId == 0)
            irCall(exitBuilder, "biu_exception_entry_boundary", /*hasResult=*/false,
                   mlir::ValueRange{body->getArgument(0)});
        irCall(exitBuilder, "biu_frame_leave", /*hasResult=*/false,
               mlir::ValueRange{body->getArgument(0), callerFrame}, nodeLoc);
        exitBuilder.create<mlir::func::ReturnOp>(nodeLoc, mlir::ValueRange{body->getArgument(1)});
        // 异常出口：rethrow（保证 error 置位）→ 入口边界 → 断链 → 返回。
        // 导入的 module 由 biu_import 维护 entryDepth；depth > 0 时 boundary 只保留异常，
        // 由导入方继续处理；depth == 0 时报告并清空。
        irSetBlock(bodyState, exceptionBlock);
        irCall(bodyState.builder, "biu_exception_rethrow", /*hasResult=*/false,
               mlir::ValueRange{body->getArgument(0)});
        if (node.subId == 0)
            irCall(bodyState.builder, "biu_exception_entry_boundary", /*hasResult=*/false,
                   mlir::ValueRange{body->getArgument(0)});
        irCall(bodyState.builder, "biu_frame_leave", /*hasResult=*/false,
               mlir::ValueRange{body->getArgument(0), callerFrame}, nodeLoc);
        bodyState.builder.create<mlir::func::ReturnOp>(nodeLoc,
                                                      mlir::ValueRange{body->getArgument(1)});
        // ---- 终结符兜底 + 死块剪除（与 $IR/def 共用的收尾工具）----
        irFinishFunctionBody(body->getParent(), body, exitBuilder, nodeLoc);
        irDebugEndFunction(state);
    }

    // $IR/def（函数定义语句，docs/grammar/def.md §4）分两段：
    //
    // ① 函数体 → **module 级 llvm.func**（BIU_FN 签名 (ctx, callee, args) → ptr）。
    //    取 llvm.func 而非 func.func：定义点需要函数的**地址**填进 biu_native，而
    //    llvm.mlir.addressof 只引用 llvm.func / llvm.mlir.global。func.constant 亦可
    //    降级，但结果类型必须是函数类型、且会留下 builtin.unrealized_conversion_cast，
    //    需要给每个消费者（JIT / mlir-opt）额外加 reconcile-unrealized-casts —— 故选前者。
    //    体内照常使用 cf.br / scf.if / llvm.call：convert-cf-to-llvm 与 convert-scf-to-cf
    //    对 llvm.func 体同样生效（已实证）。
    // ② 定义点（外层函数当前块）：装配参数描述表 → biu_func_new → 定义 **const** 变量
    //    （模块作用域 → 模块 closure；被内层捕获 → 本函数 closure；否则 → 栈帧）。
    //
    // 函数体是**独立函数**：自己的栈帧、自己的 CFG、自己的循环栈（break / continue 不可
    // 跨越），用独立的 OpBuilder + 子 IrGenState 生成，外层 state 的块与插入点全程不动。
    inline void irGenerateDef(IrGenState &state, const AST &node)
    {
        mlir::MLIRContext &ctx = state.ctx;
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/def 必须位于 $IR/func 的函数体内（定义变量需要栈帧）");
        IrSelfResolutionGuard suppressSelf(state);

        const std::u8string name = irDefNameOf(node);
        if (name.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/def 缺少函数名");
        const AST &bodyNode = irDefBodyOf(node);

        const AST *specNode = irDefPartOf(node, u8"def_spec");
        const std::vector<const AST *> specParams =
            specNode == nullptr ? std::vector<const AST *>{} : irDefParamsOf(*specNode, 0);
        const std::vector<const AST *> params = irDefParamsOf(node, 1);
        std::vector<std::u8string> typeParamNames;
        typeParamNames.reserve(specParams.size());
        for (const AST *param : specParams)
            typeParamNames.push_back(irDefParamNameOf(*param));
        std::vector<std::u8string> paramNames;
        paramNames.reserve(params.size());
        for (const AST *param : params)
            paramNames.push_back(irDefParamNameOf(*param));
        // 直接类成员（方法 / __init__ / @op）所属类的类型参数：函数体入口物化；嵌套函数
        // 不继承该列表（它们捕获外层方法已物化的类型参数值）。
        std::vector<std::u8string> classTypeParamNames =
            irIsMemberMode(state) ? state.enclosingClassTypeParams : std::vector<std::u8string>{};
        // 方法自身类型参数遮蔽同名类类型参数（查找顺序：自身 → 所属类 → 更外层）。
        if (!typeParamNames.empty())
        {
            std::vector<std::u8string> filtered;
            for (const std::u8string &cn : classTypeParamNames)
            {
                bool shadowed = false;
                for (const std::u8string &tn : typeParamNames)
                    if (cn == tn)
                    {
                        shadowed = true;
                        break;
                    }
                if (!shadowed)
                    filtered.push_back(cn);
            }
            classTypeParamNames = std::move(filtered);
        }
        // 值参数名与类型参数名不得重名（否则函数体里类型参数会遮蔽值参数 / 帧与 closure
        // 绑定顺序不确定）。类型参数之间允许“方法内同名类型参数遮蔽类类型参数”。
        for (const std::u8string &pn : paramNames)
        {
            for (const std::u8string &tn : typeParamNames)
                if (pn == tn)
                    throw error(*node.filename, node.position,
                                "generateIR：值参数「" +
                                    std::string(reinterpret_cast<const char *>(pn.data()), pn.size()) +
                                    "」与类型参数重名");
            for (const std::u8string &cn : classTypeParamNames)
                if (pn == cn)
                    throw error(*node.filename, node.position,
                                "generateIR：值参数「" +
                                    std::string(reinterpret_cast<const char *>(pn.data()), pn.size()) +
                                    "」与类类型参数重名");
        }

        if (const AST *nameNode = irDefPartOf(node, u8"def_name"))
            irRecordHighlight(state, nameNode->position, name,
                              irIsMemberMode(state) ? HighlightTokenKind::Method
                                                    : HighlightTokenKind::Function,
                              HIGHLIGHT_MOD_DECLARATION);
        for (const AST *param : specParams)
            irRecordHighlight(state, param->position, irDefParamNameOf(*param),
                              HighlightTokenKind::Parameter,
                              HIGHLIGHT_MOD_DECLARATION | HIGHLIGHT_MOD_READONLY);
        for (const AST *param : params)
            irRecordHighlight(state, param->position, irDefParamNameOf(*param),
                              HighlightTokenKind::Parameter, HIGHLIGHT_MOD_DECLARATION);

        const mlir::Location savedLoc = state.loc;
        const mlir::Location nodeLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(nodeLoc))
            state.loc = nodeLoc;

        mlir::Block *moduleBody = irModuleBodyOf(state.block);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/def 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        mlir::Type ptr = irPtrType(ctx);
        mlir::Type i1 = mlir::IntegerType::get(&ctx, 1);
        mlir::Type fnInputs[3] = {ptr, ptr, ptr};
        mlir::LLVM::LLVMFunctionType rawFnType = mlir::LLVM::LLVMFunctionType::get(ptr, fnInputs);

        // 符号名：biu_def$<模块全名>$<函数名>$<序号>（序号按生成顺序递增，确定性、模块内唯一）
        const size_t defIndex = state.defSeq++;
        const std::string defIndexText = std::to_string(defIndex);
        const std::u8string symName = u8"biu_def$" + irMangleModuleName(state.moduleName) + u8"$" +
                                      irMangleModuleName(name) + u8"$" +
                                      std::u8string(defIndexText.begin(), defIndexText.end());
        auto symRef = [](const std::u8string &text) {
            return llvm::StringRef(reinterpret_cast<const char *>(text.data()), text.size());
        };

        // ==================== ① 函数体 ====================
        // 函数体根作用域的局部声明 = 所属类类型参数 + 自身类型参数 + 值参数。类型参数在
        // 函数体入口物化为 const 变量：未被内层函数捕获 → 帧槽；被捕获 → closure 槽。
        std::vector<std::u8string> bodyLocalNames;
        bodyLocalNames.reserve(classTypeParamNames.size() + typeParamNames.size() + paramNames.size());
        bodyLocalNames.insert(bodyLocalNames.end(), classTypeParamNames.begin(), classTypeParamNames.end());
        bodyLocalNames.insert(bodyLocalNames.end(), typeParamNames.begin(), typeParamNames.end());
        bodyLocalNames.insert(bodyLocalNames.end(), paramNames.begin(), paramNames.end());
        const IrClosurePlan plan = irClosurePlanOf(bodyNode, bodyLocalNames);
        const size_t peak = irExpPeakOfBlock(bodyNode);
        size_t frameVars = irFrameVarCountOfBlock(bodyNode, false, &plan);
        for (const std::u8string &pn : bodyLocalNames)
            if (!plan.isCaptured(pn))
                ++frameVars; // 未被捕获的类型参数 / 值参数占一个帧槽

        mlir::OpBuilder moduleBuilder(moduleBody, moduleBody->end());
        auto defFn = moduleBuilder.create<mlir::LLVM::LLVMFuncOp>(nodeLoc, symRef(symName), rawFnType);
        mlir::Block *body = defFn.addEntryBlock(moduleBuilder);

        IrGenState bodyState(ctx, body, state.moduleName, state.debug, state.scope, state.highlightTokens,
                             state.debugMetadata);
        bodyState.frameVarBase = peak; // 帧局部变量从求值栈峰值之后开始
        bodyState.moduleScope = false;
        bodyState.hasOwnClosure = plan.ownsClosure();
        bodyState.closurePlan = &plan;
        bodyState.loops.clear(); // 循环栈每函数独立（break / continue 不可跨函数）
        const bool debugMetadata = state.debugMetadata != nullptr;
        const size_t debugClosureSlot = peak + frameVars;

        mlir::OpBuilder &bb = bodyState.builder;
        mlir::Value callerFrame = irCall(bb, "biu_frame_current", /*hasResult=*/true,
                                         mlir::ValueRange{body->getArgument(0)}, nodeLoc);
        mlir::Value frame = irCall(bb, "biu_frame_enter", /*hasResult=*/true,
                                   mlir::ValueRange{body->getArgument(0),
                                                    irI64(bb, static_cast<int64_t>(
                                                        peak + frameVars + (debugMetadata ? 1 : 0)))},
                                   nodeLoc);
        if (debugMetadata)
        {
            irEmitDebugFrameEnter(bb, moduleBody, body->getArgument(0),
                                  body->getArgument(1), frame, debugClosureSlot, nodeLoc);
            irDebugBeginFunction(state, symName, peak, debugClosureSlot);
        }
        bodyState.setFuncArgs(body->getArgument(0), body->getArgument(1), frame);
        // `return` 语句的两个前提（docs/grammar/return.md §4）：调用方帧（就地断链用）
        // 与「本函数体属于用户函数」标记。默认值 thunk 不设 inDefBody——thunk 体是
        // 表达式，语法上不含语句，`return` 不可能出现在其中。
        bodyState.callerFrame = callerFrame;
        bodyState.inDefBody = true;
        bodyState.resolveSelfExpr = true;
        mlir::Block *exceptionBlock = bodyState.builder.createBlock(body->getParent());
        bodyState.exceptionExit = exceptionBlock;
        bodyState.builder.setInsertionPointToEnd(body);

        // 按需创建本函数自己的 closure（有被内层函数捕获的变量时）
        mlir::Value ownClosure;
        if (plan.ownsClosure())
        {
            (void)irCall(bb, "biu_frame_open_closure", /*hasResult=*/true,
                   mlir::ValueRange{body->getArgument(0), frame,
                                    irCall(bb, "biu_callee_closure", /*hasResult=*/true,
                                           mlir::ValueRange{body->getArgument(0), body->getArgument(1)},
                                           nodeLoc),
                                    irI64(bb, static_cast<int64_t>(plan.captured.size()))},
                   nodeLoc);
            ownClosure = irCall(bb, "biu_frame_closure", /*hasResult=*/true,
                                mlir::ValueRange{body->getArgument(0), frame}, nodeLoc);
        }

        if (state.scope != nullptr)
        {
            state.scope->pushFunctionBoundary();
            irDebugPushBlockScope(state, node);
            if (plan.ownsClosure())
                state.scope->pushFunctionClosureScope();
        }

        // 类型参数物化：类类型参数从当前 self / Self 上下文取，函数自身类型参数从函数
        // type_spec 取。两者都绑定为 const 局部变量；被内层函数捕获的落 closure 槽。
        if (!classTypeParamNames.empty())
        {
            mlir::Value classContext = irCall(bb, "biu_callee_self_context", /*hasResult=*/true,
                                              mlir::ValueRange{body->getArgument(0), body->getArgument(1)},
                                              nodeLoc);
            for (size_t i = 0; i < classTypeParamNames.size(); ++i)
            {
                const std::u8string &pn = classTypeParamNames[i];
                mlir::Value value = irCall(bb, "biu_class_type_arg", /*hasResult=*/true,
                                           mlir::ValueRange{body->getArgument(0), classContext,
                                                            irI64(bb, static_cast<int64_t>(i))},
                                           nodeLoc);
                if (plan.isCaptured(pn))
                {
                    const size_t closureSlot = bodyState.nextClosureSlot;
                    irEmitClosureTypeParamVarDef(bodyState, node, pn, value, ownClosure, closureSlot);
                    ++bodyState.nextClosureSlot;
                }
                else
                {
                    irEmitFrameTypeParamVarDef(bodyState, node, pn, value, bodyState.nextVarSlot);
                    ++bodyState.nextVarSlot;
                }
            }
        }
        for (size_t i = 0; i < typeParamNames.size(); ++i)
        {
            const std::u8string &pn = typeParamNames[i];
            mlir::Value value = irCall(bb, "biu_func_type_arg", /*hasResult=*/true,
                                       mlir::ValueRange{body->getArgument(0), body->getArgument(1),
                                                        irI64(bb, static_cast<int64_t>(i))},
                                       nodeLoc);
            if (plan.isCaptured(pn))
            {
                const size_t closureSlot = bodyState.nextClosureSlot;
                irEmitClosureTypeParamVarDef(bodyState, node, pn, value, ownClosure, closureSlot);
                ++bodyState.nextClosureSlot;
            }
            else
            {
                irEmitFrameTypeParamVarDef(bodyState, node, pn, value, bodyState.nextVarSlot);
                ++bodyState.nextVarSlot;
            }
        }

        // 参数绑定：值 = 位置实参；约束 = callee 参数表里定义点存下的声明约束
        for (size_t i = 0; i < paramNames.size(); ++i)
        {
            const std::u8string &pn = paramNames[i];
            mlir::Value value = irCall(bb, "biu_arg_at", /*hasResult=*/true,
                                       mlir::ValueRange{body->getArgument(0), body->getArgument(2),
                                                        irI64(bb, static_cast<int64_t>(i))},
                                       nodeLoc);
            mlir::Value constraint = irCall(bb, "biu_func_param", /*hasResult=*/true,
                                            mlir::ValueRange{body->getArgument(0), body->getArgument(1),
                                                             irI64(bb, static_cast<int64_t>(i))},
                                            nodeLoc);
            mlir::Value nameBytes = irBytesLiteral(bodyState, pn);
            if (plan.isCaptured(pn))
            {
                const size_t closureSlot = bodyState.nextClosureSlot;
                irCallTyped(bb, "biu_closure_var_def", i1,
                            mlir::ValueRange{body->getArgument(0), ownClosure,
                                             irI64(bb, static_cast<int64_t>(closureSlot)),
                                             nameBytes, constraint, value, irBool(bb, false)},
                            nodeLoc);
                if (state.scope != nullptr &&
                    !state.scope->bindClosureVar(pn, closureSlot, false,
                                                 HighlightTokenKind::Parameter))
                    throw error(*node.filename, node.position,
                                "generateIR：参数「" + std::string(pn.begin(), pn.end()) +
                                    "」在本函数 closure 中重复定义（闭包分析结果不一致）");
                ++bodyState.nextClosureSlot;
            }
            else
            {
                const size_t frameSlot = bodyState.frameVarBase + bodyState.nextVarSlot;
                irCallTyped(bb, "biu_var_def", i1,
                            mlir::ValueRange{body->getArgument(0), frame,
                                             irI64(bb, static_cast<int64_t>(frameSlot)),
                                             nameBytes, constraint, value, irBool(bb, false)},
                            nodeLoc);
                if (state.scope != nullptr &&
                    !state.scope->bindFrameVar(pn, bodyState.nextVarSlot, false,
                                               HighlightTokenKind::Parameter))
                    throw error(*node.filename, node.position,
                                "generateIR：参数「" + std::string(pn.begin(), pn.end()) +
                                    "」重复定义（SemanticCheck 阶段应已报错）");
                ++bodyState.nextVarSlot;
            }
        }

        irDispatch(bodyState, bodyNode);

        // 出口：断链 + 返回 builtin.None（本轮没有 return 语句，docs/grammar/def.md §6）
        irEnsureOpenBlock(bodyState);
        if (state.cleanups.empty())
            irEmitCleanups(bodyState, 0, [&]() {
                irCall(bodyState.builder, "biu_frame_leave", /*hasResult=*/false,
                       mlir::ValueRange{body->getArgument(0), callerFrame}, nodeLoc);
                bodyState.builder.create<mlir::LLVM::ReturnOp>(nodeLoc,
                                                              mlir::ValueRange{irNull(bodyState.builder)});
            });
        else
            irEmitCleanups(bodyState, 0, [&]() {
                irCall(bodyState.builder, "biu_frame_leave", /*hasResult=*/false,
                       mlir::ValueRange{body->getArgument(0), callerFrame}, nodeLoc);
                bodyState.builder.create<mlir::LLVM::ReturnOp>(nodeLoc,
                                                              mlir::ValueRange{irNull(bodyState.builder)});
            });
        irSetBlock(bodyState, exceptionBlock);
        irCall(bodyState.builder, "biu_exception_rethrow", /*hasResult=*/false,
               mlir::ValueRange{body->getArgument(0)});
        irCall(bodyState.builder, "biu_frame_leave", /*hasResult=*/false,
               mlir::ValueRange{body->getArgument(0), callerFrame}, nodeLoc);
        bodyState.builder.create<mlir::LLVM::ReturnOp>(nodeLoc,
                                                      mlir::ValueRange{irNull(bodyState.builder)});
        irFinishFunctionBody(&defFn.getBody(), body, bodyState.builder, nodeLoc);

        if (state.scope != nullptr)
        {
            if (plan.ownsClosure())
                state.scope->popFunctionClosureScope();
            irDebugPopBlockScope(state);
            state.scope->popFunctionBoundary();
        }
        irDebugEndFunction(state);

        // ==================== ② 定义点装配 ====================
        // 槽：0 名字 / 1 类型参数表 / 2 参数表 / 3 返回值约束 / 4 函数指针 native；
        // 各表达式从槽 5 起逐个复用（irDefPeak 按此规划帧容量）。
        constexpr size_t kName = 0, kSpec = 1, kArgs = 2, kRet = 3, kNative = 4, kScratch = 5;
        // 参数描述对象的布局（= type_sys.h 的 BIU_PARAM_STRIDE / BIU_PARAM_*_OFF：
        // 每组 3 槽 = 名 / 类型约束 / 默认值工厂）。本头不引入 C 运行时头，故在此以
        // 常量表达并注明契约来源；改运行时布局必须同步这里。
        constexpr size_t kParamStride = 3;
        constexpr size_t kParamTypeOff = 1;
        constexpr size_t kParamDefaultOff = 2;
        IrExpStack stack;
        stack.depth = kScratch;
        auto evalExpr = [&state, &stack](const AST &expr) -> mlir::Value {
            stack.depth = kScratch;
            irLowerExp(state, stack, expr);
            mlir::Value value = irFrameRead(state, kScratch);
            irPopRange(state, kScratch, stack.depth);
            stack.depth = kScratch;
            return value;
        };
        // 无约束 = Any 是编译期义务（docs/grammar/var.md §5）：显式取 builtin.Any 对象
        auto anyType = [&state]() {
            return irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                          mlir::ValueRange{state.ctxArg,
                                           irI64(state.builder, static_cast<int64_t>(BIU_BUILTIN_ANY))});
        };
        auto setSlotValue = [&state](mlir::Value tuple, size_t index, mlir::Value value) {
            irCall(state, "biu_tuple_set", /*hasResult=*/false,
                   mlir::ValueRange{state.ctxArg, tuple,
                                    irI64(state.builder, static_cast<int64_t>(index)), value});
        };

        // 默认值 thunk（docs/grammar/def.md §4）：一个无参数的 BIU_FN，返回默认值表达式。
        // biu_call 以 (ctx, callee, emptyTuple) 调用它（call.c 步骤 7），callee 即本函数的
        // 函数对象 —— 故 thunk 能经 biu_callee_closure 拿到**定义处 closure**，
        // 与函数体一样可以捕获外层变量。
        auto makeDefaultThunk = [&](const AST &expr, size_t thunkIndex,
                                    bool materializeOwnTypeParams) -> mlir::Value {
            const std::string thunkIndexText = std::to_string(thunkIndex);
            const std::u8string thunkName = symName + u8"$dflt$" +
                                            std::u8string(thunkIndexText.begin(), thunkIndexText.end());
            mlir::OpBuilder tb(moduleBody, moduleBody->end());
            auto thunkFn = tb.create<mlir::LLVM::LLVMFuncOp>(nodeLoc, symRef(thunkName), rawFnType);
            mlir::Block *thunkBlock = thunkFn.addEntryBlock(tb);
            mlir::Block *thunkException = tb.createBlock(&thunkFn.getBody());
            tb.setInsertionPointToEnd(thunkBlock);

            const size_t tpeak = std::max<size_t>(1, irExpPeak(expr));
            // 默认值表达式在调用时读取实际类型参数：类类型参数（方法）与自身类型参数
            // （值参数默认值）各自占用帧变量槽；类型参数默认值只物化类环境。未物化的
            // 自身类型参数在外层仍是声明点占位符，引用会得到明确的“上下文不可用”错误。
            const size_t thunkTypeParamCount =
                (materializeOwnTypeParams ? typeParamNames.size() : 0) + classTypeParamNames.size();
            const bool debugMetadata = state.debugMetadata != nullptr;
            IrGenState thunkState(ctx, thunkBlock, state.moduleName, state.debug, state.scope,
                                  state.highlightTokens, state.debugMetadata);
            thunkState.frameVarBase = tpeak;
            thunkState.moduleScope = false;
            thunkState.hasOwnClosure = false; // thunk 不拥有自己的 closure：起点就是定义处 closure
            thunkState.loops.clear();
            thunkState.exceptionExit = thunkException;
            mlir::OpBuilder &t = thunkState.builder;
            mlir::Value tCaller = irCall(t, "biu_frame_current", /*hasResult=*/true,
                                         mlir::ValueRange{thunkBlock->getArgument(0)}, nodeLoc);
            mlir::Value tFrame = irCall(t, "biu_frame_enter", /*hasResult=*/true,
                                        mlir::ValueRange{thunkBlock->getArgument(0),
                                                         irI64(t, static_cast<int64_t>(
                                                             tpeak + thunkTypeParamCount +
                                                             (debugMetadata ? 1 : 0)))},
                                        nodeLoc);
            if (debugMetadata)
            {
                irEmitDebugFrameEnter(t, moduleBody, thunkBlock->getArgument(0),
                                      thunkBlock->getArgument(1), tFrame, tpeak, nodeLoc);
                irDebugBeginFunction(thunkState, thunkName, tpeak, tpeak + thunkTypeParamCount);
            }
            thunkState.setFuncArgs(thunkBlock->getArgument(0), thunkBlock->getArgument(1), tFrame);
            if (state.scope != nullptr)
            {
                state.scope->pushFunctionBoundary();
                state.scope->pushBlockScope();
            }
            if (state.scope != nullptr && !classTypeParamNames.empty())
            {
                mlir::Value classContext =
                    irCall(t, "biu_callee_self_context", /*hasResult=*/true,
                           mlir::ValueRange{thunkBlock->getArgument(0), thunkBlock->getArgument(1)},
                           nodeLoc);
                for (size_t i = 0; i < classTypeParamNames.size(); ++i)
                {
                    const std::u8string &pn = classTypeParamNames[i];
                    mlir::Value value =
                        irCall(t, "biu_class_type_arg", /*hasResult=*/true,
                               mlir::ValueRange{thunkBlock->getArgument(0), classContext,
                                                irI64(t, static_cast<int64_t>(i))},
                               nodeLoc);
                    irEmitFrameTypeParamVarDef(thunkState, node, pn, value, thunkState.nextVarSlot);
                    ++thunkState.nextVarSlot;
                }
            }
            if (state.scope != nullptr && materializeOwnTypeParams)
            {
                for (size_t i = 0; i < typeParamNames.size(); ++i)
                {
                    const std::u8string &pn = typeParamNames[i];
                    mlir::Value value =
                        irCall(t, "biu_func_type_arg", /*hasResult=*/true,
                               mlir::ValueRange{thunkBlock->getArgument(0), thunkBlock->getArgument(1),
                                                irI64(t, static_cast<int64_t>(i))},
                               nodeLoc);
                    irEmitFrameTypeParamVarDef(thunkState, node, pn, value, thunkState.nextVarSlot);
                    ++thunkState.nextVarSlot;
                }
            }
            IrExpStack tstack;
            const size_t resultSlot = irLowerExp(thunkState, tstack, expr);
            mlir::Value result = irFrameRead(thunkState, resultSlot);
            if (state.scope != nullptr)
            {
                state.scope->popBlockScope();
                state.scope->popFunctionBoundary();
            }
            irCall(t, "biu_frame_leave", /*hasResult=*/false,
                   mlir::ValueRange{thunkBlock->getArgument(0), tCaller}, nodeLoc);
            t.create<mlir::LLVM::ReturnOp>(nodeLoc, mlir::ValueRange{result});
            // 默认值表达式失败：exceptionExit 保留待处理异常，断链后返回 NULL。
            irSetBlock(thunkState, thunkException);
            irCall(t, "biu_frame_leave", /*hasResult=*/false,
                   mlir::ValueRange{thunkBlock->getArgument(0), tCaller}, nodeLoc);
            t.create<mlir::LLVM::ReturnOp>(nodeLoc, mlir::ValueRange{irNull(t)});
            irFinishFunctionBody(&thunkFn.getBody(), thunkBlock, t, nodeLoc);
            if (debugMetadata)
                irDebugEndFunction(thunkState);

            auto thunkAddr = state.builder.create<mlir::LLVM::AddressOfOp>(
                nodeLoc, ptr, mlir::FlatSymbolRefAttr::get(&ctx, symRef(thunkName)));
            // biu_native_new(ctx, fn_ptr)：ctx 不可漏（漏了会把函数地址当 ctx 用）
            return irCall(state.builder, "biu_native_new", /*hasResult=*/true,
                          mlir::ValueRange{state.ctxArg, thunkAddr.getResult()}, nodeLoc);
        };

        irFramePush(state, kName, irBytesLiteral(state, name));

        // 类型特化参数表（无该组 → NULL）
        mlir::Value specTable = irNull(state.builder);
        if (!specParams.empty())
        {
            specTable = irTupleNewAt(state, kSpec, specParams.size() * kParamStride);
            for (size_t i = 0; i < specParams.size(); ++i)
            {
                const AST &param = *specParams[i];
                setSlotValue(specTable, i * kParamStride,
                             irBytesLiteral(state, irDefParamNameOf(param)));
                const AST *constraint = irDefExprOf(param, u8"def_param_type");
                setSlotValue(specTable, i * kParamStride + kParamTypeOff,
                             constraint != nullptr ? evalExpr(*constraint) : anyType());
                const AST *defaultExpr = irDefExprOf(param, u8"def_param_default");
                setSlotValue(specTable, i * kParamStride + kParamDefaultOff,
                             defaultExpr != nullptr ? makeDefaultThunk(*defaultExpr, i,
                                                                        /*materializeOwnTypeParams=*/false)
                                                    : irNull(state.builder));
            }
        }

        // 函数自身类型参数在定义点绑定为命名占位符：值参数约束 / 返回约束里保存它们，
        // 特化调用时由 biu_call 按函数 type_spec 消解。函数体 / 默认值 thunk 已在各自
        // 入口物化实际值，不读取这些占位符。
        bool pushedDeclTypeParamScope = false;
        std::vector<mlir::Value> declTypeParamPlaceholders;
        if (!typeParamNames.empty())
        {
            if (state.scope != nullptr)
            {
                state.scope->pushBlockScope();
                pushedDeclTypeParamScope = true;
            }
            irBindTypeParamPlaceholders(state, node, typeParamNames, declTypeParamPlaceholders);
        }
        auto popDeclTypeParamScope = [&]() {
            if (pushedDeclTypeParamScope)
                state.scope->popBlockScope();
        };
        auto finishDeclTypeParamPlaceholders = [&]() {
            if (!declTypeParamPlaceholders.empty())
            {
                if (state.deferred != nullptr)
                    state.deferred->pinnedTypeParams.insert(state.deferred->pinnedTypeParams.end(),
                                                            declTypeParamPlaceholders.begin(),
                                                            declTypeParamPlaceholders.end());
                else
                    irUnpinTypeParams(state, declTypeParamPlaceholders);
            }
        };

        // 一般参数表（顺序 = 位置实参顺序）
        mlir::Value argTable = irNull(state.builder);
        if (!params.empty())
        {
            argTable = irTupleNewAt(state, kArgs, params.size() * kParamStride);
            for (size_t i = 0; i < params.size(); ++i)
            {
                const AST &param = *params[i];
                setSlotValue(argTable, i * kParamStride,
                             irBytesLiteral(state, irDefParamNameOf(param)));
                const AST *constraint = irDefExprOf(param, u8"def_param_type");
                setSlotValue(argTable, i * kParamStride + kParamTypeOff,
                             constraint != nullptr ? evalExpr(*constraint) : anyType());
                const AST *defaultExpr = irDefExprOf(param, u8"def_param_default");
                setSlotValue(argTable, i * kParamStride + kParamDefaultOff,
                             defaultExpr != nullptr ? makeDefaultThunk(*defaultExpr,
                                                                        specParams.size() + i,
                                                                        /*materializeOwnTypeParams=*/true)
                                                    : irNull(state.builder));
            }
        }

        // 返回值约束（语法上必有）
        mlir::Value retValue = irNull(state.builder);
        if (const AST *retExpr = irDefExprOf(node, u8"def_ret"))
            retValue = evalExpr(*retExpr);

        // 函数指针 → biu_native
        auto fnAddr = state.builder.create<mlir::LLVM::AddressOfOp>(
            nodeLoc, ptr, mlir::FlatSymbolRefAttr::get(&ctx, symRef(symName)));
        mlir::Value native = irCall(state.builder, "biu_native_new", /*hasResult=*/true,
                                    mlir::ValueRange{state.ctxArg, fnAddr.getResult()}, nodeLoc);

        // 定义处 closure：本函数拥有自己的 closure → 帧里的那层；否则 → callee.__closure
        //（**跳过没有 closure 的函数层**，与 scope.hpp 的层栈一一对应，docs/grammar/def.md §5）
        mlir::Value defClosure =
            state.hasOwnClosure
                ? irCall(state.builder, "biu_frame_closure", /*hasResult=*/true,
                         mlir::ValueRange{state.ctxArg, state.frame}, nodeLoc)
                : irCall(state.builder, "biu_callee_closure", /*hasResult=*/true,
                         mlir::ValueRange{state.ctxArg, state.calleeArg}, nodeLoc);

        mlir::Value fnObj = irCall(state.builder, "biu_func_new", /*hasResult=*/true,
                                   mlir::ValueRange{state.ctxArg, irFrameRead(state, kName), specTable,
                                                    argTable, native, retValue, defClosure},
                                   nodeLoc);
        // 函数对象已经接收了约束里的占位符引用；先退出声明点占位符块，再在**外层**
        // 作用域绑定函数名 / 类成员落点（否则内层函数名会随占位符块一起被弹掉）。
        // 占位符本身仍保持 pin，直到绑定完成后再解除（或交给外层装饰链）。
        popDeclTypeParamScope();

        // 定义 **const** 变量（docs/grammar/def.md §3）：三种落点与 let/const 一致，
        // 只是 isConst 恒 true。
        // 类成员模式（docs/grammar/class.md §4）：实例方法 / 类方法在此直接写进成员槽，
        // 不做名字绑定（成员名不是外层作用域的变量）。
        if (irIsMemberMode(state))
        {
            // 实例方法 → bindSelf = true（类方法走 memberOwner 模式，irBindMemberDefinition
            // 内部只在 prefillInst 非空时发射绑定，故类方法自然不绑定）。
            if (state.deferred == nullptr)
                irBindMemberDefinition(state, name, fnObj, /*isConst=*/true, /*bindSelf=*/true);
            else
                irDeferBind(state, name, /*place=*/3, /*index=*/0, fnObj, /*bindSelf=*/true);
            finishDeclTypeParamPlaceholders();
            irPopRange(state, 0, kScratch); // 语句边界：求值栈清空
            state.loc = savedLoc;
            return;
        }
        mlir::Value anyValue = anyType();
        const bool captured = irIsCapturedName(state.closurePlan, name);
        if (state.moduleScope)
        {
            if (state.scope != nullptr && !state.scope->closureVarIndexOf(name).has_value())
                throw error(*node.filename, node.position,
                            "generateIR：模块级函数名「" + std::string(name.begin(), name.end()) +
                                "」未在预扫描（irBindModuleScope）中登记");
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/0, /*index=*/0, fnObj);
            else
                irCallTyped(state.builder, "biu_scope_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.calleeArg, irFrameRead(state, kName),
                                             anyValue, fnObj, irBool(state.builder, true)},
                            state.loc);
        }
        else if (captured)
        {
            const size_t closureSlot = state.nextClosureSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/1, closureSlot, fnObj);
            else
                irCallTyped(state.builder, "biu_closure_var_def", i1,
                            mlir::ValueRange{state.ctxArg,
                                             irCall(state.builder, "biu_frame_closure", /*hasResult=*/true,
                                                    mlir::ValueRange{state.ctxArg, state.frame}, state.loc),
                                             irI64(state.builder, static_cast<int64_t>(closureSlot)),
                                             irFrameRead(state, kName), anyValue, fnObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr && !state.scope->bindClosureVar(
                    name, closureSlot, true, HighlightTokenKind::Function))
                throw error(*node.filename, node.position,
                            "generateIR：函数名「" + std::string(name.begin(), name.end()) +
                                "」在本函数 closure 中重复定义（闭包分析结果不一致）");
            ++state.nextClosureSlot;
        }
        else
        {
            const size_t frameSlot = state.frameVarBase + state.nextVarSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/2, frameSlot, fnObj);
            else
                irCallTyped(state.builder, "biu_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.frame,
                                             irI64(state.builder, static_cast<int64_t>(frameSlot)),
                                             irFrameRead(state, kName), anyValue, fnObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr && !state.scope->bindFrameVar(
                    name, state.nextVarSlot, true, HighlightTokenKind::Function))
                throw error(*node.filename, node.position,
                            "generateIR：函数名「" + std::string(name.begin(), name.end()) +
                                "」在当前词法作用域重复定义（VarRegister 阶段应已报错）");
            ++state.nextVarSlot;
        }

        finishDeclTypeParamPlaceholders();
        irPopRange(state, 0, kScratch); // 语句边界：求值栈清空
        state.loc = savedLoc;
    }

    // $IR/enum（docs/grammar/enum.md §4）：在**定义点**构造 enum 类型对象与符号表，并把它
    // 绑定成一个 **const** 变量（三种落点与 let / const / def 完全一致）。
    //
    // 求值栈规划（峰值见 irEnumPeak = 3）：
    //   槽 0  枚举名（biu_bytes）
    //   槽 1  符号名表（biu_tuple，长度 = 枚举项数；空枚举同样建 0 长度元组，不传 NULL）
    //   槽 2  复用的枚举项名（逐个 biu_bytes_new 后立刻写进符号表；biu_frame_push 是
    //        无条件覆写，故同一槽反复使用是安全的）
    //
    // 对象形状与 builtin.Bool 完全同构（ops.h §14 / builtin.c）：`type → builtin.Enum`、
    // `extendType = BIU_ENUM_EXTEND_TYPE`、body[0] = 名、body[1] = 符号表；每项一个符号
    // 对象（`type → builtin.Symbol`、body[0] = "E.A"、body[1] = 该 enum）。因此
    // 「用户 enum 是 builtin.Enum 的实例」与「符号量属于其枚举」两条**既有**类型规则直接
    // 生效（enum.md §5），生成代码不做任何类型判定。
    inline void irGenerateEnum(IrGenState &state, const AST &node)
    {
        mlir::MLIRContext &ctx = state.ctx;
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/enum 必须位于 $IR/func 的函数体内（定义变量需要栈帧）");
        IrSelfResolutionGuard suppressSelf(state);

        const std::u8string name = irEnumNameOf(node);
        if (name.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/enum 缺少 enum 名");
        const std::vector<std::u8string> items = irEnumItemsOf(node);
        if (const AST *nameNode = irEnumPartOf(node, u8"enum_name"))
            irRecordHighlight(state, nameNode->position, name, HighlightTokenKind::Enum,
                              HIGHLIGHT_MOD_DECLARATION);
        for (const AST *sub : irAstChildren(node))
            if (std::get<1>(sub->rule) == u8"enum_item")
                irRecordHighlight(state, sub->position, irEnumPayloadNameOf(*sub),
                                  HighlightTokenKind::EnumMember, HIGHLIGHT_MOD_DECLARATION);

        const mlir::Location savedLoc = state.loc;
        const mlir::Location nodeLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(nodeLoc))
            state.loc = nodeLoc;

        mlir::Block *moduleBody = irModuleBodyOf(state.block);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/enum 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        mlir::Type ptr = irPtrType(ctx);
        mlir::Type i1 = mlir::IntegerType::get(&ctx, 1);
        constexpr size_t kName = 0, kSymbols = 1, kItem = 2, kScratch = 3;

        irFramePush(state, kName, irBytesLiteral(state, name));
        mlir::Value symbols = irTupleNewAt(state, kSymbols, items.size());
        for (size_t i = 0; i < items.size(); ++i)
        {
            // 符号全名 = "<enum>.<item>"（与 builtin.Bool 的 builtin.Bool.False 同形；
            // 运行期只用于诊断 / 内省，类型判定走 body[1] 的指针比较）
            irFramePush(state, kItem, irBytesLiteral(state, name + u8"." + items[i]));
            irTupleSetFromSlot(state, symbols, i, kItem);
        }
        mlir::Value enumObj = irCall(state, "biu_enum_new", /*hasResult=*/true,
                                     mlir::ValueRange{state.ctxArg, irFrameRead(state, kName), symbols});

        // 定义 **const** 变量（enum.md §3）：三种落点与 let / const / def 一致，
        // 只是 isConst 恒 true（state.loc 已收窄到本语句的源码位置）。
        mlir::Value anyValue = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                                      mlir::ValueRange{state.ctxArg,
                                                       irI64(state.builder,
                                                             static_cast<int64_t>(BIU_BUILTIN_ANY))});
        // 类成员模式（docs/grammar/class.md §4）：嵌套 enum 直接写进类成员槽
        if (irIsMemberMode(state))
        {
            if (state.deferred == nullptr)
                irBindMemberDefinition(state, name, enumObj, /*isConst=*/true);
            else
                irDeferBind(state, name, /*place=*/3, /*index=*/0, enumObj);
            irPopRange(state, 0, kScratch);
            state.loc = savedLoc;
            return;
        }

        const bool captured = irIsCapturedName(state.closurePlan, name);
        if (state.moduleScope)
        {
            if (state.scope != nullptr && !state.scope->closureVarIndexOf(name).has_value())
                throw error(*node.filename, node.position,
                            "generateIR：模块级 enum 名「" + std::string(name.begin(), name.end()) +
                                "」未在预扫描（irBindModuleScope）中登记");
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/0, /*index=*/0, enumObj);
            else
                irCallTyped(state.builder, "biu_scope_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.calleeArg, irFrameRead(state, kName),
                                             anyValue, enumObj, irBool(state.builder, true)},
                            state.loc);
        }
        else if (captured)
        {
            const size_t closureSlot = state.nextClosureSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/1, closureSlot, enumObj);
            else
                irCallTyped(state.builder, "biu_closure_var_def", i1,
                            mlir::ValueRange{state.ctxArg,
                                             irCall(state.builder, "biu_frame_closure", /*hasResult=*/true,
                                                    mlir::ValueRange{state.ctxArg, state.frame}, nodeLoc),
                                             irI64(state.builder, static_cast<int64_t>(closureSlot)),
                                             irFrameRead(state, kName), anyValue, enumObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr &&
                !state.scope->bindClosureVar(name, closureSlot, true, HighlightTokenKind::Enum))
                throw error(*node.filename, node.position,
                            "generateIR：enum 名「" + std::string(name.begin(), name.end()) +
                                "」在本函数 closure 中重复定义（闭包分析结果不一致）");
            ++state.nextClosureSlot;
        }
        else
        {
            const size_t frameSlot = state.frameVarBase + state.nextVarSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/2, frameSlot, enumObj);
            else
                irCallTyped(state.builder, "biu_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.frame,
                                             irI64(state.builder, static_cast<int64_t>(frameSlot)),
                                             irFrameRead(state, kName), anyValue, enumObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr && !state.scope->bindFrameVar(
                    name, state.nextVarSlot, true, HighlightTokenKind::Enum))
                throw error(*node.filename, node.position,
                            "generateIR：enum 名「" + std::string(name.begin(), name.end()) +
                                "」在当前词法作用域重复定义（VarRegister 阶段应已报错）");
            ++state.nextVarSlot;
        }

        irPopRange(state, 0, kScratch); // 语句边界：求值栈清空
        state.loc = savedLoc;
    }

    // $IR/interface（docs/grammar/interface.md §4）：定义点构造接口类型对象并绑定 const 变量。
    //
    // 求值栈规划（峰值见 irInterfacePeak = 5 + 成员/参数约束表达式的峰值；空接口为 3）：
    //   槽 0  接口名（biu_bytes）
    //   槽 1  描述表（biu_tuple，长度 = 2 × 成员数；空接口同样建 0 长度元组，不传 NULL）
    //   槽 2  方法参数签名表（biu_tuple，长度 = 成员数；属性项 NULL）
    //   槽 3  方法参数表临时槽（逐个方法创建后写入签名表）
    //   槽 4  复用的成员名 / 参数名（逐个 biu_bytes_new 后立刻写入）
    //   槽 5… 类型 / 返回 / 参数约束表达式在此起点逐个求值
    //
    // 对象形状与 builtin 的接口对象完全同构（ops.h §15 / builtin.c 的 mkInterface +
    // mkIfaceDesc）：`type → builtin.Interface`、`extendType = BIU_INTERFACE_EXTEND_TYPE`、
    // body[0] = 名、body[1] = 描述表、body[2] = 方法参数签名表；描述表的成员槽由
    // biu_interface_new 按 constMask 打上可读写性 tag。方法参数约束在这里求值并装入
    // body[2]，运行时实例判定据此比较完整签名；接口属性仍按描述表约束判定。
    inline void irGenerateInterface(IrGenState &state, const AST &node)
    {
        mlir::MLIRContext &ctx = state.ctx;
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/interface 必须位于 $IR/func 的函数体内（定义变量需要栈帧）");
        IrSelfResolutionGuard suppressSelf(state);

        const std::u8string name = irInterfaceNameOf(node);
        if (name.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/interface 缺少接口名");
        const std::vector<const AST *> members = irInterfaceMembersOf(node);
        if (const AST *nameNode = irInterfacePartOf(node, u8"interface_name"))
            irRecordHighlight(state, nameNode->position, name, HighlightTokenKind::Interface,
                              HIGHLIGHT_MOD_DECLARATION);
        for (const AST *member : members)
        {
            const bool isFunc = irInterfaceMemberIsFunc(*member);
            if (const AST *memberNameNode = irInterfacePartOf(*member, u8"interface_member_name"))
                irRecordHighlight(state, memberNameNode->position,
                                  irInterfaceMemberNameOf(*member),
                                  isFunc ? HighlightTokenKind::Method
                                         : HighlightTokenKind::Property,
                                  HIGHLIGHT_MOD_DECLARATION |
                                      (!isFunc && irInterfaceMemberIsConst(*member)
                                           ? HIGHLIGHT_MOD_READONLY
                                           : 0u));
            if (isFunc)
                for (const AST *sub : irAstChildren(*member))
                    if (std::get<1>(sub->rule) == u8"def_param")
                        irRecordHighlight(state, sub->position, irDefParamNameOf(*sub),
                                          HighlightTokenKind::Parameter, HIGHLIGHT_MOD_DECLARATION);
        }

        const mlir::Location savedLoc = state.loc;
        const mlir::Location nodeLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(nodeLoc))
            state.loc = nodeLoc;

        mlir::Block *moduleBody = irModuleBodyOf(state.block);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/interface 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        mlir::Type ptr = irPtrType(ctx);
        mlir::Type i1 = mlir::IntegerType::get(&ctx, 1);
        constexpr size_t kName = 0, kDesc = 1, kSigs = 2, kParamTable = 3, kTempName = 4,
                         kConstraint = 5;
        // 参数描述对象布局（= type_sys.h 的 BIU_PARAM_STRIDE / BIU_PARAM_*_OFF；本头
        // 不引入 C 运行时头，与 irGenerateDef 保持同一份本地常量契约）。
        constexpr size_t kParamStride = 3;
        constexpr size_t kParamNameOff = 0;
        constexpr size_t kParamTypeOff = 1;
        constexpr size_t kParamDefaultOff = 2;

        irFramePush(state, kName, irBytesLiteral(state, name));
        mlir::Value desc = irTupleNewAt(state, kDesc, members.size() * 2);
        mlir::Value sigs = irTupleNewAt(state, kSigs, members.size());

        // 成员约束表达式：从槽 5 起求值，读回后写进描述表 / 参数表（槽位随峰值复用）
        auto evalConstraint = [&state](const AST &expr) -> mlir::Value {
            IrExpStack stack;
            stack.depth = kConstraint;
            irLowerExp(state, stack, expr);
            mlir::Value value = irFrameRead(state, kConstraint);
            irPopRange(state, kConstraint, stack.depth);
            return value;
        };
        auto setSlotValue = [&state](mlir::Value tuple, size_t index, mlir::Value value) {
            irCall(state, "biu_tuple_set", /*hasResult=*/false,
                   mlir::ValueRange{state.ctxArg, tuple,
                                    irI64(state.builder, static_cast<int64_t>(index)), value});
        };

        uint64_t constMask = 0;
        for (size_t i = 0; i < members.size(); ++i)
        {
            const AST &member = *members[i];
            const bool isFunc = irInterfaceMemberIsFunc(member);
            const std::u8string memberName = irInterfaceMemberNameOf(member);
            if (memberName.empty())
                throw error(*member.filename, member.position,
                            "generateIR：$IR/interface_member 缺少成员名");
            irFramePush(state, kTempName, irBytesLiteral(state, memberName));
            setSlotValue(desc, i * 2, irFrameRead(state, kTempName));
            irFramePop(state, kTempName);
            const AST *constraint = irInterfaceMemberConstraintOf(member);
            if (constraint == nullptr)
                throw error(*member.filename, member.position,
                            isFunc
                                ? "generateIR：$IR/interface_member 缺少 $IR/interface_member_ret"
                                : "generateIR：$IR/interface_member 缺少 $IR/interface_member_type");
            setSlotValue(desc, i * 2 + 1, evalConstraint(*constraint));

            // 方法成员：把源码参数表求值成 BIU_PARAM_STRIDE 布局的参数描述表，写入
            // 按成员索引对齐的方法签名表；属性成员对应槽保持 NULL。
            if (isFunc)
            {
                const std::vector<const AST *> params = irDefParamsOf(member, /*subId=*/1);
                mlir::Value paramTable =
                    irTupleNewAt(state, kParamTable, params.size() * kParamStride);
                for (size_t j = 0; j < params.size(); ++j)
                {
                    const AST &param = *params[j];
                    const std::u8string paramName = irDefParamNameOf(param);
                    if (paramName.empty())
                        throw error(*param.filename, param.position,
                                    "generateIR：接口方法参数缺少名字");
                    irFramePush(state, kTempName, irBytesLiteral(state, paramName));
                    setSlotValue(paramTable, j * kParamStride + kParamNameOff,
                                 irFrameRead(state, kTempName));
                    irFramePop(state, kTempName);
                    const AST *paramType = irDefExprOf(param, u8"def_param_type");
                    if (paramType == nullptr)
                        throw error(*param.filename, param.position,
                                    "generateIR：接口方法参数缺少类型约束");
                    setSlotValue(paramTable, j * kParamStride + kParamTypeOff,
                                 evalConstraint(*paramType));
                    setSlotValue(paramTable, j * kParamStride + kParamDefaultOff,
                                 irNull(state.builder)); // 接口方法参数恒无默认值
                }
                setSlotValue(sigs, i, irFrameRead(state, kParamTable));
                irFramePop(state, kParamTable);
            }
            else
            {
                setSlotValue(sigs, i, irNull(state.builder));
            }
            // 可读写性：iVar 的 let/const 取自 $IR/interface_member_tag，iFunc 恒只读
            if (irInterfaceMemberIsConst(member))
                constMask |= (uint64_t)1 << i;
        }

        mlir::Value interfaceObj = irCall(
            state, "biu_interface_new", /*hasResult=*/true,
            mlir::ValueRange{state.ctxArg, irFrameRead(state, kName), desc, sigs,
                             irI64(state.builder, static_cast<int64_t>(constMask))});

        // 类成员模式（docs/grammar/class.md §4）：嵌套 interface 直接写进类成员槽
        if (irIsMemberMode(state))
        {
            if (state.deferred == nullptr)
                irBindMemberDefinition(state, name, interfaceObj, /*isConst=*/true);
            else
                irDeferBind(state, name, /*place=*/3, /*index=*/0, interfaceObj);
            irPopRange(state, 0, kSigs + 1); // 名字 / 描述表 / 方法签名表出栈
            state.loc = savedLoc;
            return;
        }

        // 定义 **const** 变量（interface.md §3）：三种落点与 let / const / def / enum 一致，
        // 只是 isConst 恒 true（state.loc 已收窄到本语句的源码位置）。
        mlir::Value anyValue = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                                      mlir::ValueRange{state.ctxArg,
                                                       irI64(state.builder,
                                                             static_cast<int64_t>(BIU_BUILTIN_ANY))});
        const bool captured = irIsCapturedName(state.closurePlan, name);
        if (state.moduleScope)
        {
            if (state.scope != nullptr && !state.scope->closureVarIndexOf(name).has_value())
                throw error(*node.filename, node.position,
                            "generateIR：模块级 interface 名「" + std::string(name.begin(), name.end()) +
                                "」未在预扫描（irBindModuleScope）中登记");
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/0, /*index=*/0, interfaceObj);
            else
                irCallTyped(state.builder, "biu_scope_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.calleeArg, irFrameRead(state, kName),
                                             anyValue, interfaceObj, irBool(state.builder, true)},
                            state.loc);
        }
        else if (captured)
        {
            const size_t closureSlot = state.nextClosureSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/1, closureSlot, interfaceObj);
            else
                irCallTyped(state.builder, "biu_closure_var_def", i1,
                            mlir::ValueRange{state.ctxArg,
                                             irCall(state.builder, "biu_frame_closure", /*hasResult=*/true,
                                                    mlir::ValueRange{state.ctxArg, state.frame}, nodeLoc),
                                             irI64(state.builder, static_cast<int64_t>(closureSlot)),
                                             irFrameRead(state, kName), anyValue, interfaceObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr &&
                !state.scope->bindClosureVar(name, closureSlot, true, HighlightTokenKind::Interface))
                throw error(*node.filename, node.position,
                            "generateIR：interface 名「" + std::string(name.begin(), name.end()) +
                                "」在本函数 closure 中重复定义（闭包分析结果不一致）");
            ++state.nextClosureSlot;
        }
        else
        {
            const size_t frameSlot = state.frameVarBase + state.nextVarSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/2, frameSlot, interfaceObj);
            else
                irCallTyped(state.builder, "biu_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.frame,
                                             irI64(state.builder, static_cast<int64_t>(frameSlot)),
                                             irFrameRead(state, kName), anyValue, interfaceObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr && !state.scope->bindFrameVar(
                    name, state.nextVarSlot, true, HighlightTokenKind::Interface))
                throw error(*node.filename, node.position,
                            "generateIR：interface 名「" + std::string(name.begin(), name.end()) +
                                "」在当前词法作用域重复定义（VarRegister 阶段应已报错）");
            ++state.nextVarSlot;
        }

        irPopRange(state, 0, kSigs + 1); // 语句边界：名字 / 描述表 / 方法签名表出栈（成员槽已逐个弹出）
        state.loc = savedLoc;
    }
    // 把装饰后的最终值按 DeferredBind 记录的落点写成 **const** 变量（三种落点与
    // def / enum / interface 完全同款，docs/grammar/decorator.md §4）。
    inline void irBindDeferredValue(IrGenState &state, const DeferredBind &binding,
                                    mlir::Value value, mlir::Location nodeLoc)
    {
        mlir::Type i1 = mlir::IntegerType::get(&state.ctx, 1);
        // place 3 = 类成员槽（docs/grammar/class.md §5）：带装饰链的类成员，装饰链求值完
        // 之后把最终值写进成员槽 —— 既不绑名字，也不触碰任何作用域。
        if (binding.place == 3)
        {
            irBindMemberDefinition(state, binding.name, value, /*isConst=*/true, binding.bindSelf);
            return;
        }
        mlir::Value anyValue = irCall(state.builder, "biu_builtin_var_at", /*hasResult=*/true,
                                      mlir::ValueRange{state.ctxArg,
                                                       irI64(state.builder,
                                                             static_cast<int64_t>(BIU_BUILTIN_ANY))},
                                      nodeLoc);
        mlir::Value nameBytes = irBytesLiteral(state, binding.name);
        if (binding.place == 0)
            irCallTyped(state.builder, "biu_scope_var_def", i1,
                        mlir::ValueRange{state.ctxArg, state.calleeArg, nameBytes, anyValue,
                                         value, irBool(state.builder, true)},
                        nodeLoc);
        else if (binding.place == 1)
            irCallTyped(state.builder, "biu_closure_var_def", i1,
                        mlir::ValueRange{state.ctxArg,
                                         irCall(state.builder, "biu_frame_closure", /*hasResult=*/true,
                                                mlir::ValueRange{state.ctxArg, state.frame}, nodeLoc),
                                         irI64(state.builder, static_cast<int64_t>(binding.index)),
                                         nameBytes, anyValue, value,
                                         irBool(state.builder, true)},
                        nodeLoc);
        else
            irCallTyped(state.builder, "biu_var_def", i1,
                        mlir::ValueRange{state.ctxArg, state.frame,
                                         irI64(state.builder, static_cast<int64_t>(binding.index)),
                                         nameBytes, anyValue, value,
                                         irBool(state.builder, true)},
                        nodeLoc);
    }

    // $IR/decorated（docs/grammar/decorator.md §4）：装饰器链。
    //
    // 形状：[N × $IR/decorator, 1 × 定义]，装饰器按**源码顺序**（外 → 内）排列。
    // 生成分四步，前两步的顺序与 Python 一致：
    //   ① 按源码顺序（外 → 内）逐个求值装饰器表达式，结果写进**帧临时槽**
    //      （frameVarBase + nextVarSlot 起的 N 个槽）：定义生成器会把求值栈清回 0，
    //      栈上放不住，故必须另占帧槽（容量由 irDirectVarDefCountOfBlock 计入）；
    //   ② 生成被装饰的定义对象 —— state.deferred 生效时**只产出对象、不写值**
    //      （编译期的名字登记照旧发生，后续语句仍能解析该名字）；
    //   ③ **自下而上**（内 → 外）应用：cur = dec(ctx, (cur,), NULL)；
    //   ④ 把最终值按 deferred 记录的落点写成 **const**（与 def / enum / interface 同款）。
    inline void irGenerateDecorated(IrGenState &state, const AST &node)
    {
        if (state.deferred != nullptr)
            throw error(*node.filename, node.position,
                        "generateIR：装饰器链不能嵌套在另一个装饰器链内");

        const std::vector<const AST *> decorators = irRuntimeDecoratorsOf(node);
        // `@op(Operator.<名>)`（docs/grammar/class.md §6.3）：槽位在分组出口已定位，
        // 生成期只做「必须是类成员」的落点校验 + __op_table 登记；它**不进运行期链**。
        const std::optional<int> opIndex = irOpIndexOfDecorated(node);
        const AST *definition = irDecoratedDefinitionOf(node);
        if (definition == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/decorated 缺少被装饰的定义");
        // subId >= 1 表示分组里出现过内置标记 `@classmethod`（docs/grammar/class.md §6）：
        // 标记不参与运行期装饰链，故「只有 @classmethod」时装饰器列表为空是合法的 ——
        // 此时直接产出定义对象并按落点绑定（下面的应用循环 count == 0 自然跳过）。
        if (decorators.empty() && node.subId == 0 && !opIndex.has_value())
            throw error(*node.filename, node.position, "generateIR：$IR/decorated 缺少装饰器");

        mlir::Block *moduleBody = irModuleBodyOf(state.block);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/decorated 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        const mlir::Location nodeLoc = state.nodeLoc(node);

        // ① 求值装饰器（源码顺序：外 → 内），逐个写进帧临时槽
        const size_t count = decorators.size();
        const size_t tempBase = state.frameVarBase + state.nextVarSlot;
        state.nextVarSlot += count;
        for (size_t i = 0; i < count; ++i)
        {
            const AST *expr = irDecoratorExpressionOf(*decorators[i]);
            if (expr == nullptr)
                throw error(*decorators[i]->filename, decorators[i]->position,
                            "generateIR：$IR/decorator 缺少装饰器表达式");
            IrExpStack stack;
            irLowerExp(state, stack, *expr);         // 结果落在槽 0
            mlir::Value value = irFrameRead(state, 0);
            irFramePush(state, tempBase + i, value); // 先存后弹：不留 GC 空窗
            irPopRange(state, 0, stack.depth);
        }

        // ② 生成定义对象（deferred 生效 → 只产出对象、不写值）：
        //    装饰器子节点在此会被 irDispatch 按 no-op 跳过，定义节点自行生成。
        DeferredBind binding;
        DeferredBind *saved = state.deferred;
        state.deferred = &binding;
        irDispatch(state, node);
        state.deferred = saved;
        if (!binding.active)
            throw error(*definition->filename, definition->position,
                        "generateIR：$IR/decorated 的定义未产出可绑定的对象");

        // ③ 自下而上应用：内层装饰器先作用，外层后作用（@outer / @inner → outer(inner(obj))）
        mlir::Value current = binding.value;
        for (size_t i = count; i-- > 0;)
        {
            mlir::Value decorator = irFrameRead(state, tempBase + i);
            mlir::Value args = irCall(state.builder, "biu_tuple_new", /*hasResult=*/true,
                                      mlir::ValueRange{state.ctxArg, irI64(state.builder, 1)}, nodeLoc);
            irCall(state, "biu_tuple_set", /*hasResult=*/false,
                   mlir::ValueRange{state.ctxArg, args, irI64(state.builder, 0), current});
            current = irCall(state.builder, "biu_invoke", /*hasResult=*/true,
                             mlir::ValueRange{state.ctxArg, decorator, args,
                                              irNull(state.builder)},
                             nodeLoc);
        }

        // ④ 写入最终值：类成员模式 → 直接写成员槽（docs/grammar/class.md §4）；
        //    否则按 deferred 记录的落点写 **const** 变量。
        //    （此时 state.deferred 已恢复为 saved —— 成员模式下恒为 nullptr。）
        if (state.deferred == nullptr &&
            irBindMemberDefinition(state, binding.name, current, /*isConst=*/true,
                                   binding.bindSelf))
        {
            // ⑤ `@op`：登记到类对象的 __op_table（docs/grammar/class.md §6.3）。
            //    `@op` 只允许用于类体中的 def（类方法）—— 成员模式由 state.memberOwner 判定；
            //    实现对象取**装饰链最终值**（`@op @dec def` 登记的是装饰后的对象），非函数对象
            //    由运行期原语拒绝。函数对象的参数约束此时已可经其描述对象读取，无需重复求值。
            if (opIndex.has_value())
            {
                if (state.memberOwner == nullptr)
                    throw error(*node.filename, node.position,
                                "@op 只允许用于类体中的 def（类方法，docs/grammar/class.md §6.3）");
                irCall(state, "biu_op_impl_add", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg, state.memberOwner,
                                        irI64(state.builder, static_cast<int64_t>(*opIndex)),
                                        current});
            }
            irUnpinTypeParams(state, binding.pinnedTypeParams);
            return;
        }
        if (opIndex.has_value())
            throw error(*node.filename, node.position,
                        "@op 只允许用于类体中的 def（类方法，docs/grammar/class.md §6.3）");
        irBindDeferredValue(state, binding, current, nodeLoc);
        irUnpinTypeParams(state, binding.pinnedTypeParams);
    }

    // $IR/class（docs/grammar/class.md §4/§5）：在定义点构造 class 类型对象，并把类名
    // 绑定为 **const** 变量（三种落点与 def / enum / interface 一致）。
    //
    // 帧槽（语句局部，绝对槽号）：
    //   0  类名 biu_bytes
    //   1  实例成员索引表
    //   2  类成员索引表（无类成员 → NULL）
    //   3  mixins 元组（无 mixin → NULL）
    //   4  类对象
    //   5  成员约束表达式的求值基址
    // 成员名暂存槽另取 frameVarBase + nextVarSlot（state.memberScratch）。
    //
    // 成员落点是**纯编译期**判定（`classmethod` 是编译器识别的 builtin 标记对象）：
    //   实例成员 = $IR/var_def / $IR/def / $IR/decorated(subId = 0) 包着的 def
    //   类成员   = $IR/decorated(subId >= 1)（类方法）/ 嵌套 enum / interface / class
    // 实例成员在**合成的成员预填充函数**里生成并写入实例槽（每实例一次）；
    // 类成员在定义点写入类对象（只一次）。
    inline void irGenerateClass(IrGenState &state, const AST &node)
    {
        mlir::MLIRContext &ctx = state.ctx;
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/class 必须位于 $IR/func 的函数体内（定义变量需要栈帧）");
        IrSelfResolutionGuard suppressSelf(state);

        const std::u8string name = irClassNameOf(node);
        if (name.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/class 缺少类名");
        const std::vector<const AST *> members = irClassMembersOf(node);
        const std::vector<const AST *> mixinArgs = irClassMixinArgsOf(node);
        const std::vector<const AST *> specParams = irClassSpecParamsOf(node);
        std::vector<std::u8string> classTypeParamNames;
        classTypeParamNames.reserve(specParams.size());
        for (const AST *param : specParams)
            classTypeParamNames.push_back(irDefParamNameOf(*param));
        if (const AST *nameNode = irClassPartOf(node, u8"class_name"))
            irRecordHighlight(state, nameNode->position, name, HighlightTokenKind::Class,
                              HIGHLIGHT_MOD_DECLARATION);
        for (const AST *param : specParams)
            irRecordHighlight(state, param->position, irDefParamNameOf(*param),
                              HighlightTokenKind::Parameter,
                              HIGHLIGHT_MOD_DECLARATION | HIGHLIGHT_MOD_READONLY);

        const mlir::Location savedLoc = state.loc;
        const mlir::Location nodeLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(nodeLoc))
            state.loc = nodeLoc;

        mlir::Block *moduleBody = irModuleBodyOf(state.block);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/class 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        mlir::Type ptr = irPtrType(ctx);
        mlir::Type i1 = mlir::IntegerType::get(&ctx, 1);
        constexpr size_t kName = 0, kInstIdx = 1, kClassIdx = 2, kMixins = 3, kClassObj = 4,
                         kSpec = 5, kBase = 6;

        auto anyType = [&state]() {
            return irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                          mlir::ValueRange{state.ctxArg,
                                           irI64(state.builder,
                                                 static_cast<int64_t>(BIU_BUILTIN_ANY))});
        };
        auto setSlotValue = [&state](mlir::Value tuple, size_t index, mlir::Value value) {
            irCall(state, "biu_tuple_set", /*hasResult=*/false,
                   mlir::ValueRange{state.ctxArg, tuple,
                                    irI64(state.builder, static_cast<int64_t>(index)), value});
        };
        auto evalExpr = [&state](const AST &expr) -> mlir::Value {
            IrExpStack stack;
            stack.depth = kBase;
            irLowerExp(state, stack, expr);
            mlir::Value value = irFrameRead(state, kBase);
            irPopRange(state, kBase, stack.depth);
            return value;
        };

        // ---- 成员分类 + 名字（纯编译期）----
        auto innerOf = [](const AST &m) -> const AST * {
            if (defIsRule(m, IR_RULE_SET, u8"decorated"))
                return irDecoratedDefinitionOf(m);
            return &m;
        };
        auto memberNameOf = [&innerOf](const AST &m) -> std::u8string {
            const AST *inner = innerOf(m);
            if (inner == nullptr)
                return {};
            if (irIsDefNode(*inner))
                return irDefNameOf(*inner);
            if (irIsEnumNode(*inner))
                return irEnumNameOf(*inner);
            if (irIsInterfaceNode(*inner))
                return irInterfaceNameOf(*inner);
            if (irIsClassNode(*inner))
                return irClassNameOf(*inner);
            if (irIsVarDef(*inner))
            {
                const AST *payload = irVarDefPayload(*inner, u8"var_name");
                if (payload != nullptr)
                    return irTokenText(*payload, 0);
            }
            return {};
        };
        auto isClassMember = [&innerOf](const AST &m) -> bool {
            if (irIsClassmethodMarked(m))
                return true; // @classmethod
            if (irIsOpMarked(m))
                return true; // @op(Operator.<名>)：运算符实现（docs/grammar/class.md §6.3）
            const AST *inner = innerOf(m);
            if (inner == nullptr)
                return false;
            // 嵌套类型对象一律是类成员
            return irIsEnumNode(*inner) || irIsInterfaceNode(*inner) || irIsClassNode(*inner);
        };

        std::vector<const AST *> instanceMembers; // 源码顺序（不含 __init__）
        std::vector<const AST *> classMembers;    // 源码顺序
        const AST *initMember = nullptr;
        for (const AST *m : members)
        {
            if (isClassMember(*m))
            {
                classMembers.push_back(m);
                continue;
            }
            if (memberNameOf(*m) == u8"__init__")
                initMember = m;
            else
                instanceMembers.push_back(m);
        }

        // `__init__` 同时也是**类成员**（docs/grammar/class.md §7）：类定义处生成**唯一**的
        // 函数体与函数对象（原型，self = NULL / Self 上下文 = 本类），预填充再从原型派生
        // per-instance 副本。追加在末尾 ⇒ 既有类成员的序数不变。
        if (initMember != nullptr)
            classMembers.push_back(initMember);

        // ---- 类名 ----
        irFramePush(state, kName, irBytesLiteral(state, name));

        // ---- 类型特化参数表（无该组 → NULL）----
        // 与 def 的 spec_desc 同形：名 / 约束 / 默认值工厂。默认 thunk 在特化时求值，
        // 经 biu_callee_closure(class) 读取本类的定义处 closure。
        auto makeClassDefaultThunk = [&](const AST &expr) -> mlir::Value {
            const std::string seqText = std::to_string(state.defSeq++);
            const std::u8string thunkName = u8"biu_class_dflt$" +
                                            irMangleModuleName(state.moduleName) + u8"$" +
                                            irMangleModuleName(name) + u8"$" +
                                            std::u8string(seqText.begin(), seqText.end());
            mlir::Type fnInputs[3] = {ptr, ptr, ptr};
            mlir::LLVM::LLVMFunctionType rawFnType = mlir::LLVM::LLVMFunctionType::get(ptr, fnInputs);
            mlir::OpBuilder tb(moduleBody, moduleBody->end());
            auto thunkFn = tb.create<mlir::LLVM::LLVMFuncOp>(nodeLoc, mlir::StringAttr::get(&ctx, mlir::StringRef(reinterpret_cast<const char *>(thunkName.data()), thunkName.size())), rawFnType);
            mlir::Block *thunkBlock = thunkFn.addEntryBlock(tb);
            mlir::Block *thunkException = tb.createBlock(&thunkFn.getBody());
            tb.setInsertionPointToEnd(thunkBlock);
            const size_t tpeak = std::max<size_t>(1, irExpPeak(expr));
            const bool debugMetadata = state.debugMetadata != nullptr;
            IrGenState thunkState(ctx, thunkBlock, state.moduleName, state.debug, state.scope,
                                  state.highlightTokens, state.debugMetadata);
            thunkState.frameVarBase = tpeak;
            thunkState.moduleScope = false;
            thunkState.hasOwnClosure = false;
            thunkState.loops.clear();
            thunkState.exceptionExit = thunkException;
            mlir::OpBuilder &t = thunkState.builder;
            mlir::Value tCaller = irCall(t, "biu_frame_current", /*hasResult=*/true,
                                         mlir::ValueRange{thunkBlock->getArgument(0)}, nodeLoc);
            mlir::Value tFrame = irCall(t, "biu_frame_enter", /*hasResult=*/true,
                                        mlir::ValueRange{thunkBlock->getArgument(0),
                                                         irI64(t, static_cast<int64_t>(
                                                             tpeak + (debugMetadata ? 1 : 0)))},
                                        nodeLoc);
            if (debugMetadata)
            {
                irEmitDebugFrameEnter(t, moduleBody, thunkBlock->getArgument(0),
                                      thunkBlock->getArgument(1), tFrame, tpeak, nodeLoc);
                irDebugBeginFunction(thunkState, thunkName, tpeak, tpeak);
            }
            thunkState.setFuncArgs(thunkBlock->getArgument(0), thunkBlock->getArgument(1), tFrame);
            if (state.scope != nullptr)
            {
                state.scope->pushFunctionBoundary();
                state.scope->pushBlockScope();
            }
            IrExpStack tstack;
            const size_t resultSlot = irLowerExp(thunkState, tstack, expr);
            mlir::Value result = irFrameRead(thunkState, resultSlot);
            if (state.scope != nullptr)
            {
                state.scope->popBlockScope();
                state.scope->popFunctionBoundary();
            }
            irCall(t, "biu_frame_leave", /*hasResult=*/false,
                   mlir::ValueRange{thunkBlock->getArgument(0), tCaller}, nodeLoc);
            t.create<mlir::LLVM::ReturnOp>(nodeLoc, mlir::ValueRange{result});
            // 默认值表达式失败：exceptionExit 保留待处理异常，断链后返回 NULL。
            irSetBlock(thunkState, thunkException);
            irCall(t, "biu_frame_leave", /*hasResult=*/false,
                   mlir::ValueRange{thunkBlock->getArgument(0), tCaller}, nodeLoc);
            t.create<mlir::LLVM::ReturnOp>(nodeLoc, mlir::ValueRange{irNull(t)});
            irFinishFunctionBody(&thunkFn.getBody(), thunkBlock, t, nodeLoc);
            if (debugMetadata)
                irDebugEndFunction(thunkState);
            auto thunkAddr = state.builder.create<mlir::LLVM::AddressOfOp>(
                nodeLoc, ptr, mlir::FlatSymbolRefAttr::get(&ctx, mlir::StringRef(reinterpret_cast<const char *>(thunkName.data()), thunkName.size())));
            return irCall(state.builder, "biu_native_new", /*hasResult=*/true,
                          mlir::ValueRange{state.ctxArg, thunkAddr.getResult()}, nodeLoc);
        };

        mlir::Value specTable = irNull(state.builder);
        if (!specParams.empty())
        {
            specTable = irTupleNewAt(state, kSpec, specParams.size() * 3);
            for (size_t i = 0; i < specParams.size(); ++i)
            {
                const AST &param = *specParams[i];
                setSlotValue(specTable, i * 3, irBytesLiteral(state, irDefParamNameOf(param)));
                const AST *constraint = irDefExprOf(param, u8"def_param_type");
                setSlotValue(specTable, i * 3 + 1,
                             constraint != nullptr ? evalExpr(*constraint) : anyType());
                const AST *defaultExpr = irDefExprOf(param, u8"def_param_default");
                setSlotValue(specTable, i * 3 + 2,
                             defaultExpr != nullptr ? makeClassDefaultThunk(*defaultExpr)
                                                    : irNull(state.builder));
            }
        }

        // 类类型参数在定义点绑定为命名占位符：成员索引表约束 / 类成员（方法）声明 /
        // 嵌套类型约束保存占位符。类预填充函数与各方法体入口各自物化实际类型值。
        bool pushedClassTypeParamScope = false;
        std::vector<mlir::Value> classTypeParamPlaceholders;
        if (!classTypeParamNames.empty())
        {
            if (state.scope != nullptr)
            {
                state.scope->pushBlockScope();
                pushedClassTypeParamScope = true;
            }
            irBindTypeParamPlaceholders(state, node, classTypeParamNames, classTypeParamPlaceholders);
        }
        auto popClassTypeParamScope = [&]() {
            if (pushedClassTypeParamScope)
                state.scope->popBlockScope();
        };
        auto finishClassTypeParamPlaceholders = [&]() {
            if (!classTypeParamPlaceholders.empty())
            {
                if (state.deferred != nullptr)
                    state.deferred->pinnedTypeParams.insert(state.deferred->pinnedTypeParams.end(),
                                                            classTypeParamPlaceholders.begin(),
                                                            classTypeParamPlaceholders.end());
                else
                    irUnpinTypeParams(state, classTypeParamPlaceholders);
            }
        };

        // ---- mixins 元组（逐实参求值；无 mixin → NULL）----
        mlir::Value mixinsValue = irNull(state.builder);
        if (!mixinArgs.empty())
        {
            mlir::Value tuple = irTupleNewAt(state, kMixins, mixinArgs.size());
            for (size_t i = 0; i < mixinArgs.size(); ++i)
                setSlotValue(tuple, i, evalExpr(*mixinArgs[i]));
            mixinsValue = irFrameRead(state, kMixins);
        }

        // ---- 实例成员索引表：第 0 项恒为 __init__（§5.3）----
        // 约束槽：let/const 求值其类型表达式；方法写 NULL（无约束，与 builtin.c 的
        // mkMemberIndex 一致 —— biu_member_def 对 NULL 约束跳过校验）。
        // 用户未写 __init__ 时该槽留空（实例化时 biu_new 读到 NULL 即跳过，等价于空函数）。
        const size_t instCount = instanceMembers.size() + 1;
        mlir::Value instIndex = irTupleNewAt(state, kInstIdx, instCount * 2);
        {
            irFramePush(state, kBase, irBytesLiteral(state, u8"__init__"));
            setSlotValue(instIndex, 0, irFrameRead(state, kBase));
            setSlotValue(instIndex, 1, irNull(state.builder));
            irPopRange(state, kBase, 1);
        }
        for (size_t i = 0; i < instanceMembers.size(); ++i)
        {
            const AST &m = *instanceMembers[i];
            const std::u8string mName = memberNameOf(m);
            if (mName.empty())
                throw error(*m.filename, m.position, "generateIR：类成员缺少名字");
            irFramePush(state, kBase, irBytesLiteral(state, mName));
            setSlotValue(instIndex, (i + 1) * 2, irFrameRead(state, kBase));
            mlir::Value constraint = irNull(state.builder);
            const AST *inner = innerOf(m);
            if (inner != nullptr && irIsVarDef(*inner))
                if (const AST *typeExpr = irVarDefExpression(*inner, u8"var_type"))
                    constraint = evalExpr(*typeExpr);
            setSlotValue(instIndex, (i + 1) * 2 + 1, constraint);
            irPopRange(state, kBase, 1);
        }

        // ---- 类成员索引表（无类成员 → NULL）----
        mlir::Value classIndex = irNull(state.builder);
        if (!classMembers.empty())
        {
            classIndex = irTupleNewAt(state, kClassIdx, classMembers.size() * 2);
            for (size_t i = 0; i < classMembers.size(); ++i)
            {
                const std::u8string mName = memberNameOf(*classMembers[i]);
                if (mName.empty())
                    throw error(*classMembers[i]->filename, classMembers[i]->position,
                                "generateIR：类成员缺少名字");
                irFramePush(state, kBase, irBytesLiteral(state, mName));
                setSlotValue(classIndex, i * 2, irFrameRead(state, kBase));
                setSlotValue(classIndex, i * 2 + 1, irNull(state.builder));
                irPopRange(state, kBase, 1);
            }
        }

        // ---- 成员预填充函数：BIU_FN (ctx, callee, args) ----
        // args[0] = 待填充实例；实例成员在这里求值并 biu_member_def 写进实例槽。
        const size_t seq = state.defSeq++;
        const std::string seqText = std::to_string(seq);
        const std::u8string prefillSym = u8"biu_class_prefill$" +
                                         irMangleModuleName(state.moduleName) + u8"$" +
                                         irMangleModuleName(name) + u8"$" +
                                         std::u8string(seqText.begin(), seqText.end());
        auto symRef = [](const std::u8string &text) {
            return llvm::StringRef(reinterpret_cast<const char *>(text.data()), text.size());
        };
        mlir::Type fnInputs[3] = {ptr, ptr, ptr};
        mlir::LLVM::LLVMFunctionType rawFnType = mlir::LLVM::LLVMFunctionType::get(ptr, fnInputs);

        // 预填充体的求值栈峰值：逐个成员取上界（保守：方法体固定 8 槽；
        // 另计入实例成员定义/装饰器表达式的峰值）。
        size_t prefillPeak = 8;
        for (const AST *m : instanceMembers)
        {
            const AST *inner = innerOf(*m);
            if (inner == nullptr)
                continue;
            if (irIsVarDef(*inner))
            {
                if (const AST *t = irVarDefExpression(*inner, u8"var_type"))
                    prefillPeak = std::max(prefillPeak, irExpPeak(*t));
                if (const AST *v = irVarDefExpression(*inner, u8"var_init"))
                    prefillPeak = std::max(prefillPeak, irExpPeak(*v));
            }
            else if (irIsDecoratedNode(*m))
                prefillPeak = std::max(prefillPeak, irDecoratedPeak(*m));
            else if (irIsDefNode(*inner))
                prefillPeak = std::max(prefillPeak, irDefPeak(*inner));
        }
        // 实例成员装饰链在预填充帧中逐个分配临时槽；成员名暂存槽可以复用第一个
        // 临时槽（使用时临时槽已不再需要），但至少要留一个槽。
        const size_t prefillDecoratorTemps = irInstanceMemberDecoratorTempCount(node);
        const size_t prefillDecorArea = std::max<size_t>(1, prefillDecoratorTemps);
        // 额外帧区 = 装饰器临时槽区（含成员名暂存）+ 类类型参数实际值槽。
        const size_t prefillExtra = prefillDecorArea + classTypeParamNames.size();

        mlir::OpBuilder mb(moduleBody, moduleBody->end());
        auto prefillFn = mb.create<mlir::LLVM::LLVMFuncOp>(nodeLoc, symRef(prefillSym), rawFnType);
        mlir::Block *pb = prefillFn.addEntryBlock(mb);
        mlir::Block *pException = mb.createBlock(&prefillFn.getBody());
        mb.setInsertionPointToEnd(pb);

        IrGenState ps(ctx, pb, state.moduleName, state.debug, state.scope, state.highlightTokens,
                      state.debugMetadata);
        ps.frameVarBase = prefillPeak;
        ps.enclosingClassTypeParams = classTypeParamNames;
        ps.moduleScope = false;
        ps.hasOwnClosure = false; // 预填充体不拥有自己的 closure
        ps.loops.clear();
        ps.exceptionExit = pException;
        mlir::OpBuilder &pbld = ps.builder;
        mlir::Value pCtx = pb->getArgument(0);
        mlir::Value pCaller = irCall(pbld, "biu_frame_current", /*hasResult=*/true,
                                     mlir::ValueRange{pCtx}, nodeLoc);
        const bool debugMetadata = state.debugMetadata != nullptr;
        mlir::Value pFrame = irCall(pbld, "biu_frame_enter", /*hasResult=*/true,
                                    mlir::ValueRange{pCtx,
                                                     irI64(pbld, static_cast<int64_t>(
                                                         prefillPeak + prefillExtra +
                                                         (debugMetadata ? 1 : 0)))},
                                    nodeLoc);
        if (debugMetadata)
        {
            irEmitDebugFrameEnter(pbld, moduleBody, pCtx, pb->getArgument(1), pFrame,
                                  prefillPeak + prefillExtra, nodeLoc);
            irDebugBeginFunction(ps, prefillSym, prefillPeak, prefillPeak + prefillExtra);
        }
        ps.setFuncArgs(pCtx, pb->getArgument(1), pFrame);
        // 预填充体是独立函数边界：类定义点的块模板 / 类型参数占位符不可直接看见；
        // 外层函数局部必须经定义处 closure 访问，本类类型参数由下面物化的实际值提供。
        if (ps.scope != nullptr)
            ps.scope->pushFunctionBoundary();
        // 实例句柄 + 成员名暂存槽（都在表达式槽位之上，互不干扰）
        ps.prefillInst = irCall(ps, "biu_arg_at", /*hasResult=*/true,
                                mlir::ValueRange{pCtx, pb->getArgument(2), irI64(pbld, 0)});
        ps.memberScratch = prefillPeak;

        // 类类型参数实际值（实例成员初始化表达式可见）：从实例的 type_spec 读取。
        // 固定放在装饰器临时槽区之后；实例方法声明点另用占位符作用域（见下）。
        bool prefillTypeParamScopePushed = false;
        if (!classTypeParamNames.empty())
        {
            if (ps.scope != nullptr)
            {
                ps.scope->pushBlockScope();
                prefillTypeParamScopePushed = true;
            }
            for (size_t i = 0; i < classTypeParamNames.size(); ++i)
            {
                mlir::Value value = irCall(pbld, "biu_class_type_arg", /*hasResult=*/true,
                                           mlir::ValueRange{pCtx, ps.prefillInst,
                                                            irI64(pbld, static_cast<int64_t>(i))},
                                           nodeLoc);
                irEmitFrameTypeParamVarDef(ps, node, classTypeParamNames[i], value,
                                           prefillDecorArea + i);
            }
        }

        // 逐实例成员生成并写槽。
        // `__init__` 特殊：函数体只在类定义处生成一份（类成员原型），这里**只派生**
        // 带 self 的副本 —— 原型不改写，函数体 / 描述对象都不重复（docs/grammar/class.md §7）。
        if (initMember != nullptr)
        {
            // 成员名先落成员暂存槽（biu_bytes 是 GC 对象，跨后续分配需可达）
            irFramePush(ps, ps.memberScratch, irBytesLiteral(ps, u8"__init__"));
            mlir::Value initName = irFrameRead(ps, ps.memberScratch);
            mlir::Value clsArg = irCall(ps, "biu_arg_at", /*hasResult=*/true,
                                        mlir::ValueRange{pCtx, pb->getArgument(2),
                                                         irI64(pbld, 2)});
            mlir::Value proto = irCall(ps, "biu_get", /*hasResult=*/true,
                                       mlir::ValueRange{pCtx, clsArg, initName});
            mlir::Value initFn = irCall(ps, "biu_func_obj_derive", /*hasResult=*/true,
                                        mlir::ValueRange{pCtx, proto, ps.prefillInst,
                                                         irBool(pbld, false)});
            // **非 const**：后根序下基类先写、派生类后写（class.md §7「最后写者胜」）——
            // `__init__` 是唯一会被同一实例写两次的成员（每个类都有自己的副本），
            // 写 const 会让派生类的副本被 `biu_member_def` 的 CONST 保护拒掉。
            irCallTyped(pbld, "biu_member_def", mlir::IntegerType::get(&ps.ctx, 1),
                        mlir::ValueRange{pCtx, ps.prefillInst, initName, initFn,
                                         irBool(pbld, false)},
                        ps.loc);
        }
        // 注意用 irDispatchNode：要生成的是成员节点**本身**，而非它的载荷（那是 no-op）。
        // 实例方法声明点（值参数 / 返回约束、装饰器表达式）使用类类型参数的**命名占位符**
        // （未特化定义形态），而不是上面为字段初始化物化的实际值；方法体 / 默认值 thunk
        // 会再从自身 Self 上下文物化实际值。字段初始化则直接使用实际值作用域。
        for (const AST *m : instanceMembers)
        {
            const AST *inner = innerOf(*m);
            const bool methodDef = inner != nullptr && irIsDefNode(*inner);
            std::vector<mlir::Value> methodClassPlaceholders;
            const bool usePlaceholderScope = methodDef && !classTypeParamNames.empty();
            if (usePlaceholderScope)
            {
                if (ps.scope != nullptr)
                    ps.scope->pushBlockScope();
                irBindTypeParamPlaceholders(ps, *m, classTypeParamNames, methodClassPlaceholders);
            }
            irDispatchNode(ps, *m);
            if (usePlaceholderScope)
            {
                if (ps.scope != nullptr)
                    ps.scope->popBlockScope();
                irUnpinTypeParams(ps, methodClassPlaceholders);
            }
        }
        if (prefillTypeParamScopePushed)
            ps.scope->popBlockScope();
        if (ps.scope != nullptr)
            ps.scope->popFunctionBoundary();

        irCall(pbld, "biu_frame_leave", /*hasResult=*/false,
               mlir::ValueRange{pCtx, pCaller}, nodeLoc);
        pbld.create<mlir::LLVM::ReturnOp>(nodeLoc, mlir::ValueRange{irNull(pbld)});
        // 实例成员初始化表达式失败：exceptionExit 保留待处理异常，断链后返回 NULL。
        irSetBlock(ps, pException);
        irCall(pbld, "biu_frame_leave", /*hasResult=*/false,
               mlir::ValueRange{pCtx, pCaller}, nodeLoc);
        pbld.create<mlir::LLVM::ReturnOp>(nodeLoc, mlir::ValueRange{irNull(pbld)});
        irFinishFunctionBody(&prefillFn.getBody(), pb, pbld, nodeLoc);
        if (debugMetadata)
            irDebugEndFunction(ps);

        mlir::Value prefillAddr = state.builder.create<mlir::LLVM::AddressOfOp>(
            nodeLoc, ptr, mlir::FlatSymbolRefAttr::get(&ctx, symRef(prefillSym)));
        mlir::Value prefillNative = irCall(state, "biu_native_new", /*hasResult=*/true,
                                           mlir::ValueRange{state.ctxArg, prefillAddr});
        irFramePush(state, kClassObj, irBytesLiteral(state, name + u8".__ast"));
        // 定义处 closure（与嵌套 def 完全同款，见 irGenerateDef）：预填充体自身不拥有
        // closure，它按「上一跳」的语义经 biu_callee_closure(自己) 取定义处 closure ——
        // 因此这里**必须**给出真值，否则类体内的初始化 / 装饰表达式读外层名字会拿到 NULL
        //（biu_callee_closure 不会回退到模块 closure，ops.c §6）。
        mlir::Value classClosure =
            state.hasOwnClosure
                ? irCall(state, "biu_frame_closure", /*hasResult=*/true,
                         mlir::ValueRange{state.ctxArg, state.frame})
                : irCall(state, "biu_callee_closure", /*hasResult=*/true,
                         mlir::ValueRange{state.ctxArg, state.calleeArg});
        mlir::Value prefillObj = irCall(
            state, "biu_func_new", /*hasResult=*/true,
            mlir::ValueRange{state.ctxArg, irFrameRead(state, kClassObj), irNull(state.builder),
                             irNull(state.builder), prefillNative, irNull(state.builder),
                             classClosure});

        // ---- 类对象 ----
        // body[6] __op_table 与 body[2] __spec_desc 本轮留空（class.md §9 非目标）。
        // body[1] __closure 与预填充函数用同一个定义处 closure（一致性；当前无读取方）。
        mlir::Value classObj = irCall(
            state, "biu_class_new", /*hasResult=*/true,
            mlir::ValueRange{state.ctxArg, irFrameRead(state, kName), classClosure,
                             specTable, irFrameRead(state, kInstIdx), mixinsValue,
                             prefillObj, irNull(state.builder), classIndex});
        irFramePush(state, kClassObj, classObj);

        // ---- 类成员：在定义点写入类对象（只一次，恒 const）----
        // 成员名暂存槽：写类成员前先落一个成员名 biu_bytes（GC 保护）。
        // **复用 kBase 槽**（约束 / mixin 实参的求值基址）—— 它在索引表组装完成后即空闲，
        // 且 kBase < kClassObj + 1 必在本帧容量内。早期实现另取
        // `frameVarBase + nextVarSlot`，在模块级会落到帧容量之外（实测容量 7、槽 7），
        // 导致 biu_frame_push/read 失败、biu_member_def 收到 NULL 名字而静默丢写。
        // 嵌套类复用外层已分配的那个（成员模式下不再改写）。
        {
            const size_t savedScratch = state.memberScratch;
            if (!irIsMemberMode(state))
                state.memberScratch = kBase;
            if (!classMembers.empty())
            {
                mlir::Value savedOwner = state.memberOwner;
                state.memberOwner = irFrameRead(state, kClassObj);
                // 外层 class 自己正在被装饰时，state.deferred 指向外层 class 名的延迟
                // 绑定（docs/grammar/decorator.md §4）。类成员必须在定义点立即写入本
                // class 的成员槽，不能让它们误用那个外层绑定，否则普通类成员会被静默
                // 丢弃，带装饰的类成员也会被误判为嵌套装饰链。保存后清零，块结束恢复；
                // class 名本身仍由外层包装器在成员生成完毕后延迟绑定。
                DeferredBind *savedDeferred = state.deferred;
                state.deferred = nullptr;
                const std::vector<std::u8string> savedEnclosingClassTypeParams =
                    state.enclosingClassTypeParams;
                state.enclosingClassTypeParams = classTypeParamNames;
                for (const AST *m : classMembers)
                    irDispatchNode(state, *m);
                state.enclosingClassTypeParams = savedEnclosingClassTypeParams;
                state.deferred = savedDeferred;
                state.memberOwner = savedOwner;
            }
            state.memberScratch = savedScratch;
        }

        // 类成员（类方法 / 嵌套 enum / interface / class）是在**同一个栈帧**里生成的，
        // 它们各自从槽 0 起使用表达式临时槽 —— 因此会覆盖本类自己的 kName（槽 0）等槽位。
        // 绑定前把类名重新落一次，确保用的是**本类**的名字（否则类名会被成员名顶替，
        // 例如 `@classmethod def m` 会把类绑成 "m"）。
        irFramePush(state, kName, irBytesLiteral(state, name));
        // 类对象与全部类成员已经完成；退出类类型参数占位符块，回到外层作用域绑定类名 /
        // 类成员落点（否则函数作用域内的类名会随占位符块一起被弹掉）。占位符仍 pin 到绑定后。
        popClassTypeParamScope();

        // ---- 类成员模式：嵌套类写进外层类的类成员槽（docs/grammar/class.md §4）----
        // 与 def / enum / interface / var_def 同款：嵌套类名不是外层作用域的变量。
        if (irIsMemberMode(state))
        {
            // 类成员代码生成会覆盖 kClassObj 所在的表达栈槽；这里必须用生成开始时
            // 得到的 classObj SSA 值，不能回读已经被成员代码覆盖的帧槽。
            if (state.deferred == nullptr)
                irBindMemberDefinition(state, name, classObj, /*isConst=*/true);
            else
                irDeferBind(state, name, /*place=*/3, /*index=*/0, classObj);
            finishClassTypeParamPlaceholders();
            irPopRange(state, 0, kClassObj + 1);
            state.loc = savedLoc;
            return;
        }

        // ---- 类名绑定（const，三种落点与 def / enum / interface 一致）----
        mlir::Value anyValue = anyType();
        const bool captured = irIsCapturedName(state.closurePlan, name);
        if (state.moduleScope)
        {
            if (state.scope != nullptr && !state.scope->closureVarIndexOf(name).has_value())
                throw error(*node.filename, node.position,
                            "generateIR：模块级 class 名「" + std::string(name.begin(), name.end()) +
                                "」未在预扫描（irBindModuleScope）中登记");
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/0, /*index=*/0, classObj);
            else
                irCallTyped(state.builder, "biu_scope_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.calleeArg,
                                             irFrameRead(state, kName), anyValue, classObj,
                                             irBool(state.builder, true)},
                            state.loc);
        }
        else if (captured)
        {
            const size_t closureSlot = state.nextClosureSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/1, closureSlot, classObj);
            else
                irCallTyped(state.builder, "biu_closure_var_def", i1,
                            mlir::ValueRange{state.ctxArg,
                                             irCall(state.builder, "biu_frame_closure",
                                                    /*hasResult=*/true,
                                                    mlir::ValueRange{state.ctxArg, state.frame},
                                                    nodeLoc),
                                             irI64(state.builder, static_cast<int64_t>(closureSlot)),
                                             irFrameRead(state, kName), anyValue, classObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr &&
                !state.scope->bindClosureVar(name, closureSlot, true, HighlightTokenKind::Class))
                throw error(*node.filename, node.position,
                            "generateIR：class 名「" + std::string(name.begin(), name.end()) +
                                "」在本函数 closure 中重复定义（闭包分析结果不一致）");
            ++state.nextClosureSlot;
        }
        else
        {
            const size_t frameSlot = state.frameVarBase + state.nextVarSlot;
            if (state.deferred != nullptr)
                irDeferBind(state, name, /*place=*/2, frameSlot, classObj);
            else
                irCallTyped(state.builder, "biu_var_def", i1,
                            mlir::ValueRange{state.ctxArg, state.frame,
                                             irI64(state.builder, static_cast<int64_t>(frameSlot)),
                                             irFrameRead(state, kName), anyValue, classObj,
                                             irBool(state.builder, true)},
                            state.loc);
            if (state.scope != nullptr && !state.scope->bindFrameVar(
                    name, state.nextVarSlot, true, HighlightTokenKind::Class))
                throw error(*node.filename, node.position,
                            "generateIR：class 名「" + std::string(name.begin(), name.end()) +
                                "」在当前词法作用域重复定义（VarRegister 阶段应已报错）");
            ++state.nextVarSlot;
        }

        finishClassTypeParamPlaceholders();
        irPopRange(state, 0, kClassObj + 1); // 语句边界：帧临时值全部出栈
        state.loc = savedLoc;
    }

    using IrGenHandler = void (*)(IrGenState &state, const AST &node);

    // 一条 $IR 规则的表项：RuleKey → handler（风格同 transform.hpp TransformRule）。
    struct IrRuleEntry
    {
        RuleKey key;
        IrGenHandler handler;
    };

    // $IR 规则表：新增规则 = 表加一行 + 实现 handler，generateIR / irDispatch 不再改动
    //（$IR/import 及其 import_pkg/import_seg/import_bind 载荷由 docs/grammar/import.md §5
    // 定义；$IR/exp 由 docs/grammar/exp.md §9 定义；$IR/pass 与 $IR/macro_* 无生成代码）。
    // 规则少故线性查找；后续规则增多可换 std::unordered_map<RuleKey, IrGenHandler>
    //（C++20 提供 std::hash<tuple<u8string, u8string>>）。
    inline const std::array<IrRuleEntry, 59> irGenTable = {{
        {RuleKey{IR_RULE_SET, u8"func"}, &irGenerateFunc},
        {RuleKey{IR_RULE_SET, u8"import"}, &irGenerateImport},
        {RuleKey{IR_RULE_SET, u8"import_pkg"}, &irGenerateNoop},   // 仅作 $IR/import 的载荷
        {RuleKey{IR_RULE_SET, u8"import_seg"}, &irGenerateNoop},   // 同上
        {RuleKey{IR_RULE_SET, u8"import_bind"}, &irGenerateNoop},  // 同上
        {RuleKey{IR_RULE_SET, u8"var_def"}, &irGenerateVarDef},    // 变量定义语句（let / const）
        {RuleKey{IR_RULE_SET, u8"assign"}, &irGenerateAssign},     // 赋值语句（docs/grammar/assign.md）
        {RuleKey{IR_RULE_SET, u8"if"}, &irGenerateIf},             // if-elif-else 链（docs/grammar/if.md）
        {RuleKey{IR_RULE_SET, u8"if_branch"}, &irGenerateNoop},    // 仅作 $IR/if 的载荷
        {RuleKey{IR_RULE_SET, u8"if_cond"}, &irGenerateNoop},      // 同上（分支条件表达式）
        {RuleKey{IR_RULE_SET, u8"if_body"}, &irGenerateNoop},      // 同上（语句体，由 irGenerateIf 展开）
        {RuleKey{IR_RULE_SET, u8"loop"}, &irGenerateLoop},         // while / for / block（docs/grammar/loop.md）
        {RuleKey{IR_RULE_SET, u8"loop_label"}, &irGenerateNoop},   // 仅作 $IR/loop 的载荷
        {RuleKey{IR_RULE_SET, u8"loop_cond"}, &irGenerateNoop},    // 同上（while 条件）
        {RuleKey{IR_RULE_SET, u8"loop_iterable"}, &irGenerateNoop},// 同上（for 迭代对象表达式）
        {RuleKey{IR_RULE_SET, u8"loop_var"}, &irGenerateNoop},     // 同上（for 迭代变量名）
        {RuleKey{IR_RULE_SET, u8"loop_body"}, &irGenerateNoop},    // 同上（语句体，由 irGenerateLoop 展开）
        {RuleKey{IR_RULE_SET, u8"break"}, &irGenerateBreak},       // break（docs/grammar/loop.md §5）
        {RuleKey{IR_RULE_SET, u8"continue"}, &irGenerateContinue}, // continue（同上）
        {RuleKey{IR_RULE_SET, u8"return"}, &irGenerateReturn},     // 返回语句（docs/grammar/return.md §4）
        {RuleKey{IR_RULE_SET, u8"raise"}, &irGenerateRaise},       // raise（docs/grammar/exception.md）
        {RuleKey{IR_RULE_SET, u8"try"}, &irGenerateTry},           // try/except/finally（同上）
        {RuleKey{IR_RULE_SET, u8"try_body"}, &irGenerateNoop},     // 仅作 $IR/try 的载荷
        {RuleKey{IR_RULE_SET, u8"except"}, &irGenerateNoop},       // 同上
        {RuleKey{IR_RULE_SET, u8"except_type"}, &irGenerateNoop},  // 同上
        {RuleKey{IR_RULE_SET, u8"except_name"}, &irGenerateNoop},  // 同上
        {RuleKey{IR_RULE_SET, u8"finally"}, &irGenerateNoop},      // 同上
        {RuleKey{IR_RULE_SET, u8"var_name"}, &irGenerateNoop},     // 仅作 $IR/var_def 的载荷
        {RuleKey{IR_RULE_SET, u8"var_type"}, &irGenerateNoop},     // 同上
        {RuleKey{IR_RULE_SET, u8"var_init"}, &irGenerateNoop},     // 同上
        {RuleKey{IR_RULE_SET, u8"exp"}, &irGenerateExp},
        {RuleKey{IR_RULE_SET, u8"pass"}, &irGenerateNoop},
        {RuleKey{IR_RULE_SET, u8"macro_block"}, &irGenerateNoop},     // $IR/macro_* 运行期注册留空
        {RuleKey{IR_RULE_SET, u8"macro_block_add"}, &irGenerateNoop}, // 同上
        {RuleKey{IR_RULE_SET, u8"macro_stmt"}, &irGenerateNoop},      // 同上
        // `def`（docs/grammar/def.md §4）：函数体生成 module 级 llvm.func + 定义点装配函数对象
        {RuleKey{IR_RULE_SET, u8"def"}, &irGenerateDef},
        {RuleKey{IR_RULE_SET, u8"def_name"}, &irGenerateNoop},          // 仅作 $IR/def 的载荷
        {RuleKey{IR_RULE_SET, u8"def_spec"}, &irGenerateNoop},          // 同上（类型特化参数表）
        {RuleKey{IR_RULE_SET, u8"def_param"}, &irGenerateNoop},         // 同上（单个参数描述）
        {RuleKey{IR_RULE_SET, u8"def_param_type"}, &irGenerateNoop},    // 同上（参数约束表达式）
        {RuleKey{IR_RULE_SET, u8"def_param_default"}, &irGenerateNoop}, // 同上（参数默认值表达式）
        {RuleKey{IR_RULE_SET, u8"def_ret"}, &irGenerateNoop},           // 同上（返回值约束表达式）
        {RuleKey{IR_RULE_SET, u8"def_body"}, &irGenerateNoop},          // 同上（函数体，由 irGenerateDef 展开）
        // `enum`（docs/grammar/enum.md §4）：定义点构造 enum 类型对象 + 符号表，绑定 const 变量
        {RuleKey{IR_RULE_SET, u8"enum"}, &irGenerateEnum},
        {RuleKey{IR_RULE_SET, u8"enum_name"}, &irGenerateNoop},         // 仅作 $IR/enum 的载荷
        {RuleKey{IR_RULE_SET, u8"enum_item"}, &irGenerateNoop},         // 同上（单个枚举项名）
        // `interface`（docs/grammar/interface.md §4）：定义点构造接口对象 + 描述表，
        // 绑定 const 变量
        {RuleKey{IR_RULE_SET, u8"interface"}, &irGenerateInterface},
        {RuleKey{IR_RULE_SET, u8"interface_name"}, &irGenerateNoop},        // 仅作 $IR/interface 的载荷
        {RuleKey{IR_RULE_SET, u8"interface_member"}, &irGenerateNoop},      // 同上（单个成员）
        {RuleKey{IR_RULE_SET, u8"interface_member_name"}, &irGenerateNoop}, // 同上（成员名）
        {RuleKey{IR_RULE_SET, u8"interface_member_tag"}, &irGenerateNoop},  // 同上（let / const）
        {RuleKey{IR_RULE_SET, u8"interface_member_type"}, &irGenerateNoop}, // 同上（属性类型约束）
        {RuleKey{IR_RULE_SET, u8"interface_member_ret"}, &irGenerateNoop},  // 同上（方法返回约束）
        // 装饰器（docs/grammar/decorator.md §4）：`$IR/decorated` 求值并应用装饰链，
        // `$IR/decorator` 只是它的载荷（表达式由 irGenerateDecorated 自行求值）
        {RuleKey{IR_RULE_SET, u8"decorated"}, &irGenerateDecorated},
        {RuleKey{IR_RULE_SET, u8"decorator"}, &irGenerateNoop},             // 仅作 $IR/decorated 的载荷
        // 类定义（docs/grammar/class.md §2/§4）
        {RuleKey{IR_RULE_SET, u8"class"}, &irGenerateClass},
        {RuleKey{IR_RULE_SET, u8"class_name"}, &irGenerateNoop},            // 仅作 $IR/class 的载荷
        {RuleKey{IR_RULE_SET, u8"class_spec"}, &irGenerateNoop},            // 同上（类型特化参数表）
        {RuleKey{IR_RULE_SET, u8"class_mixin"}, &irGenerateNoop},           // 同上（基类列表表达式）
    }};

    // 通用分派：parent 的直接 AST 子节点按 irGenTable 查回调生成 MLIR 节点并追加到
    // state.block；未注册的 $IR 规则 / 非 AST 子节点 → 抛 error（消息见头部注释错误语义）。
    inline void irDispatch(IrGenState &state, const AST &parent)
    {
        for (const auto &sub : parent.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                throw error(*parent.filename, parent.position, "generateIR：" + irRuleName(parent.rule) + " 的子节点必须为 AST 节点");
            const AST &child = std::get<AST>(sub);
            const auto it = std::find_if(irGenTable.begin(), irGenTable.end(),
                                         [&](const IrRuleEntry &entry) { return entry.key == child.rule; });
            if (it == irGenTable.end())
                throw error(*child.filename, child.position,
                            "generateIR：未实现的 $IR 节点（" + irRuleName(child.rule) + "）");
            // 前一语句可能已用 break / continue 终结当前块（死代码）：追加一个死块继续
            // 生成，AST 结构不跳段（语义等价，终结符由 irGenerateFunc 兜底）。
            irEnsureOpenBlock(state);
            it->handler(state, child);
        }
    }

    inline void irDispatchNode(IrGenState &state, const AST &node)
    {
        const auto it = std::find_if(irGenTable.begin(), irGenTable.end(),
                                     [&](const IrRuleEntry &entry) { return entry.key == node.rule; });
        if (it == irGenTable.end())
            throw error(*node.filename, node.position,
                        "generateIR：未实现的 $IR 节点（" + irRuleName(node.rule) + "）");
        irEnsureOpenBlock(state);
        it->handler(state, node);
    }

    // 预扫描 $IR 树，把**模块作用域**的名字按**生成顺序**绑定到最内层 closure。
    //
    // 两条来源共用同一个模块 closure（docs/grammar/var.md §2）——顺序即源码顺序：
    //   $IR/import  → 逐个 import_bind 的绑定名（irGenerateImport 调 biu_scope_define）
    //   $IR/var_def → $IR/var_name 的名字（irGenerateVarDef 调 biu_scope_var_def）
    // `biu_scope_define` / `biu_scope_var_def` 都是「追加到 closure 末尾」，故只要本函数
    // 的绑定顺序与生成顺序逐项一致，「编译期槽号 == 运行期槽号」即成立。
    //
    // 遍历顺序 = 模块子节点顺序（init 入口在前、macro 入口在后）→ 承载 block 的子语句顺序，
    // 与 irGenerateFunc / irDispatch 完全一致。
    inline void irBindModuleScope(LexicalScope &scope, const AST &root)
    {
        // 模块作用域的编译期绑定元数据：名字 / 只读 / semantic-token category /
        // 是否 builtin。只读性供赋值语句的左值检查用（assign.md §3.1）；其余字段仅给
        // semantic highlighting 用。import 绑定恒只读（import.md §4）；`$IR/var_def`
        // 取 subId（0 = let / 1 = const）。
        struct ModuleBinding
        {
            std::u8string name;
            bool isConst = true;
            HighlightTokenKind kind = HighlightTokenKind::Variable;
            bool defaultLibrary = false;
        };
        std::vector<ModuleBinding> bound;
        for (const AST *func : irAstChildren(root))
        {
            if (func->rule != RuleKey{IR_RULE_SET, u8"func"})
                continue;
            // 语句挂在 $IR/func 的承载 block（subNodes[0]，builtin/commonBlock）下
            if (func->subNodes.empty() || !std::holds_alternative<AST>(func->subNodes[0]))
                continue;
            for (const AST *stmt : irAstChildren(std::get<AST>(func->subNodes[0])))
            {
                if (stmt->rule == RuleKey{IR_RULE_SET, u8"import"})
                {
                    const AST *pkg = nullptr;
                    std::vector<const AST *> segs;
                    for (const AST *sub : irAstChildren(*stmt))
                    {
                        if (std::get<1>(sub->rule) == u8"import_pkg")
                            pkg = sub;
                        else if (std::get<1>(sub->rule) == u8"import_seg")
                            segs.push_back(sub);
                    }
                    const bool builtinImport = pkg == nullptr && segs.size() == 1 &&
                                               irTokenText(*segs.front(), 0) == u8"builtin";
                    for (const AST *sub : irAstChildren(*stmt))
                        if (std::get<1>(sub->rule) == u8"import_bind")
                            bound.push_back(ModuleBinding{
                                irImportBoundName(*sub), /*isConst=*/true,
                                sub->subId == 2 ? HighlightTokenKind::Variable
                                                : HighlightTokenKind::Namespace,
                                builtinImport});
                }
                else if (irIsVarDef(*stmt))
                {
                    const AST *nameNode = irVarDefPayload(*stmt, u8"var_name");
                    if (nameNode == nullptr)
                        throw error(*stmt->filename, stmt->position,
                                    "generateIR：$IR/var_def 缺少 $IR/var_name 子节点");
                    const std::u8string name = irTokenText(*nameNode, 0);
                    if (name.empty())
                        throw error(*stmt->filename, stmt->position,
                                    "generateIR：$IR/var_def 缺少变量名 token");
                    bound.push_back(ModuleBinding{name, /*isConst=*/stmt->subId == 1,
                                                  HighlightTokenKind::Variable});
                }
                else if (irIsDefNode(*stmt))
                {
                    // `def` 的函数名也是模块级 const 变量（docs/grammar/def.md §3）
                    const std::u8string name = irDefNameOf(*stmt);
                    if (name.empty())
                        throw error(*stmt->filename, stmt->position,
                                    "generateIR：$IR/def 缺少函数名");
                    bound.push_back(ModuleBinding{name, /*isConst=*/true,
                                                  HighlightTokenKind::Function});
                }
                else if (irIsEnumNode(*stmt))
                {
                    // `enum` 的枚举名同样是模块级 const 变量（docs/grammar/enum.md §3）
                    const std::u8string name = irEnumNameOf(*stmt);
                    if (name.empty())
                        throw error(*stmt->filename, stmt->position,
                                    "generateIR：$IR/enum 缺少 enum 名");
                    bound.push_back(ModuleBinding{name, /*isConst=*/true,
                                                  HighlightTokenKind::Enum});
                }
                else if (irIsInterfaceNode(*stmt))
                {
                    // `interface` 的接口名同样是模块级 const 变量
                    //（docs/grammar/interface.md §3）
                    const std::u8string name = irInterfaceNameOf(*stmt);
                    if (name.empty())
                        throw error(*stmt->filename, stmt->position,
                                    "generateIR：$IR/interface 缺少接口名");
                    bound.push_back(ModuleBinding{name, /*isConst=*/true,
                                                  HighlightTokenKind::Interface});
                }
                else if (irIsClassNode(*stmt))
                {
                    // `class` 的类名同样是模块级 const 变量（docs/grammar/class.md §3）
                    const std::u8string name = irClassNameOf(*stmt);
                    if (name.empty())
                        throw error(*stmt->filename, stmt->position,
                                    "generateIR：$IR/class 缺少类名");
                    bound.push_back(ModuleBinding{name, /*isConst=*/true,
                                                  HighlightTokenKind::Class});
                }
                else if (irIsDecoratedNode(*stmt))
                {
                    // 被装饰的定义仍以**定义名**绑定为模块级 const 变量
                    //（docs/grammar/decorator.md §4）：装饰器自身不引入名字。
                    const AST *definition = irDecoratedDefinitionOf(*stmt);
                    if (definition == nullptr)
                        throw error(*stmt->filename, stmt->position,
                                    "generateIR：$IR/decorated 缺少被装饰的定义");
                    std::u8string name;
                    HighlightTokenKind kind = HighlightTokenKind::Variable;
                    if (irIsDefNode(*definition))
                    {
                        name = irDefNameOf(*definition);
                        kind = HighlightTokenKind::Function;
                    }
                    else if (irIsEnumNode(*definition))
                    {
                        name = irEnumNameOf(*definition);
                        kind = HighlightTokenKind::Enum;
                    }
                    else if (irIsInterfaceNode(*definition))
                    {
                        name = irInterfaceNameOf(*definition);
                        kind = HighlightTokenKind::Interface;
                    }
                    else if (irIsClassNode(*definition))
                    {
                        name = irClassNameOf(*definition);
                        kind = HighlightTokenKind::Class;
                    }
                    if (name.empty())
                        throw error(*definition->filename, definition->position,
                                    "generateIR：$IR/decorated 的被装饰定义缺少名字");
                    bound.push_back(ModuleBinding{name, /*isConst=*/true, kind});
                }
            }
        }
        for (const auto &entry : bound)
        {
            const std::u8string &name = entry.name;
            // 重名：模块 closure 一个名字只能有一条 var_desc（运行期 biu_scope_var_def /
            // biu_scope_define 同样拒绝）。VarRegister 已按 rootScope 双向查重，这里是
            // 生成期的兜底（例如嵌入宿主绕过 transform 直接喂 $IR 树）。
            if (!scope.bindClosureVar(name, scope.closureVarCount(), entry.isConst, entry.kind,
                                      entry.defaultLibrary))
                throw error(*root.filename, root.position,
                            "generateIR：模块作用域变量名重复（" + std::string(name.begin(), name.end()) + "）");
        }
    }

    // 纯 $IR 规则集 AST → MLIR（docs/compile.md §1 流程⑤ / §3）：
    // 输入一个新的 MLIR 上下文（调用方创建并持有，函数只读使用），返回 ModuleOp。
    // root 固定为 $IR/module（降级入口，不做表项）；子节点经 irDispatch 按表分派，
    // 生成的 MLIR 节点全部追加到当前创建的 MLIR module 节点中。
    //
    // emitDebugInfo（docs/compile.md §11）：默认开启——为每条指令生成源码位置、为每个
    // 函数挂 `!DISubprogram`，使 MLIR 能翻译出带行号的 DWARF；传 false 则全部退化为
    // UnknownLoc 且不产生任何 DI 元数据（等价于旧行为，便于对比与最小产物）。
    //
    // ambientVars（docs/grammar/exp.md §9.8）：**宿主预置的模块作用域变量**——按次序
    // 占据模块 closure 的槽 0..n-1（此后由 `$IR/import` 的绑定续接）。真实编译路径
    // （CompileManager）不传；测试 / 嵌入宿主用它表达「这些名字已在模块作用域里」。
    inline mlir::OwningOpRef<mlir::ModuleOp> generateIR(mlir::MLIRContext &ctx, const AST &root,
                                                       std::u8string_view moduleName,
                                                       bool emitDebugInfo = true,
                                                       std::span<const std::u8string> ambientVars = {},
                                                       HighlightTokenCollector *highlightTokens = nullptr,
                                                       DebugMetadataCollector *debugMetadata = nullptr)
    {
        if (root.rule != RuleKey{IR_RULE_SET, u8"module"})
            throw error(*root.filename, root.position, "generateIR：根节点必须为 $IR/module");

        // 加载 func / llvm 方言（func.func 与 llvm.ptr 需要；注册于调用方上下文的
        // DialectRegistry，此处经 getOrLoadDialect 确保已加载）
        ctx.getOrLoadDialect<mlir::func::FuncDialect>();
        ctx.getOrLoadDialect<mlir::LLVM::LLVMDialect>();
        // 语句级控制流是 CFG（cf.br / cf.cond_br）；表达式级 and / or 短路仍是 scf.if
        ctx.getOrLoadDialect<mlir::cf::ControlFlowDialect>();
        ctx.getOrLoadDialect<mlir::scf::SCFDialect>();

        // 创建 module op 并取 body block（「返回一个 ModuleOp 节点」；
        // ModuleOp::create 已建 region + 1 个空 block）。根位置来自 $IR/module 节点
        //（fillMissingPositions 已保证可用），`mlir-opt` 打印时 module 头即文件:行:列。
        mlir::ModuleOp moduleOp = mlir::ModuleOp::create(mlir::UnknownLoc::get(&ctx));
        mlir::Block *body = &moduleOp.getBodyRegion().front();

        // 调试信息（docs/compile.md §11）：每 module 一份 DIFile + DICompileUnit，供各
        // 函数的 DISubprogramAttr 引用。只用 LineTablesOnly——本编译器的承诺是「行表」，
        // 变量 / 类型 DIE 属非目标（语言还没有变量定义语句）。
        IrDebugInfo debugInfo;
        if (emitDebugInfo)
        {
            debugInfo.file = irDIFileOf(ctx, root.filename.get());
            if (static_cast<bool>(debugInfo.file))
            {
                debugInfo.compileUnit = mlir::LLVM::DICompileUnitAttr::get(
                    mlir::DistinctAttr::create(mlir::UnitAttr::get(&ctx)),
                    llvm::dwarf::DW_LANG_C_plus_plus, // 语言码：调试器据此选表达式解析器
                    debugInfo.file, mlir::StringAttr::get(&ctx, "cbiuc"),
                    /*isOptimized=*/false, mlir::LLVM::DIEmissionKind::LineTablesOnly,
                    mlir::LLVM::DINameTableKind::Default);
                debugInfo.enabled = true;
                // module 头也带真实文件名（`mlir-opt -mlir-print-debuginfo` 首行可见）
                moduleOp->setLoc(irNodeLoc(ctx, root));
            }
        }

        // 编译期词法作用域（docs/grammar/exp.md §9.8）：模块作用域 = 最内层（也是唯一）
        // closure 作用域。绑定顺序必须与运行期 `biu_scope_define` 的追加顺序逐项一致：
        //   1. 宿主预置的 ambientVars（槽 0..n-1）
        //   2. 依生成顺序扫描 $IR/import 的每个 import_bind（槽 n..）
        LexicalScope scope;
        scope.pushClosureScope();
        for (size_t i = 0; i < ambientVars.size(); ++i)
            scope.bindClosureVar(std::u8string(ambientVars[i]), i);
        irBindModuleScope(scope, root);

        // $IR/module 的子节点 → MLIR 节点，按表分派并追加到 module body
        IrGenState state(ctx, body, moduleName, &debugInfo, &scope, highlightTokens, debugMetadata);
        irDispatch(state, root);

        return mlir::OwningOpRef<mlir::ModuleOp>(moduleOp);
    }
} // namespace biuc

#endif // BIUC_MLIR_GEN_HPP
