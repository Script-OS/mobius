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

#include "mlir_util.hpp" // IrGenState + 生成辅助（含 parser.hpp / transform.hpp）
#include "mlir_exp.hpp"  // 表达式求值 lowering（帧即求值栈）

namespace biuc
{
    // 表驱动分派（定义见下：规则表就位后统一实现；$IR/func 的函数体降级需要它）
    inline void irDispatch(IrGenState &state, const AST &parent);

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

        // 链根：package 段（目录型空白 module：包根 module 恒无实现文件，init = NULL）。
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
            mlir::Value pkgBytes = irBytesLiteral(state, pkgName);
            base = irCall(state, "biu_import", /*hasResult=*/true,
                          mlir::ValueRange{ctxValue, irNull(builder), pkgBytes, irNull(builder)});
            modules.push_back(base);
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
        const bool isConst = node.subId == 1;

        // 弹出临时槽（先弹高槽），结果已由 var_desc 持有
        if (hasInit)
            irFramePop(state, initSlot);
        if (hasType)
            irFramePop(state, typeSlot);

        mlir::Type i1 = mlir::IntegerType::get(&state.ctx, 1);
        if (state.moduleScope)
        {
            // 模块级：落模块 closure（persistent，随 module 存活）。槽号由预扫描确定，
            // 这里只校验它在册（不在册 = 预扫描与生成顺序不一致 → 生成代码与规划不符）。
            if (state.scope != nullptr && !state.scope->closureVarIndexOf(name).has_value())
                throw error(*node.filename, node.position,
                            "generateIR：模块级变量「" + std::string(name.begin(), name.end()) +
                                "」未在预扫描（irBindModuleScope）中登记");
            // 声明的返回类型是 bool（i1），用带类型的调用并丢弃结果；失败经 ctx->error 反映
            irCallTyped(state.builder, "biu_scope_var_def", i1,
                        mlir::ValueRange{state.ctxArg, state.calleeArg, nameValue, typeValue, valueValue,
                                         irBool(state.builder, isConst)},
                        state.loc);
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
                    state.scope->bindFrameVar(name, state.nextVarSlot, isConst);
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
            const std::u8string member = irLastToken(irExpChild(target, 1));        // `.名` 的末 token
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

    // $IR/if（if-elif-else 链，docs/grammar/if.md §4）：嵌套 scf.if。
    //
    // 子节点是源码顺序的 $IR/if_branch；每支 { $IR/if_cond{条件}, $IR/if_body{语句…} }，
    // else 支只有 $IR/if_body。生成形状（三分支为例）：
    //
    //   %c0 = biu_bool_test(ctx, <cond0>)          ; 本层求值
    //   scf.if %c0 {  <body0>  } else {
    //     %c1 = biu_bool_test(ctx, <cond1>)        ; 条件在**上级 else 区**里求值
    //     scf.if %c1 { <body1> } else { <body2> }
    //   }
    //
    // 因此：条件只在需要时求值；命中一支后，其余分支位于当前 scf.if 的 else 区内层，
    // 天然不再执行 —— 即「执行完 block 内容后跳出当前 ifStmt 所在的 sub-block」。
    //
    // 运行期判据：biu_bool_test 严格真值化 —— 恰为 builtin.Bool.True/False 取真值，
    // 其它（含 NULL / 非符号量）**置 ctx->error 并给 false**（即「条件不是 Bool 类型时
    // 运行时报错」，且不进入任何分支）。
    //
    // 帧与作用域：条件结果占槽 0、读完立即弹出（与 $IR/exp 同纪律）；分支体内
    // moduleScope = false（变量落本函数栈帧而非模块 closure）、压入一层块作用域，
    // 体内的 $IR/var_def 因而在块内可见、块外不可见（var.md §2）。帧容量已由
    // irExpPeakOfBlock / irVarDefCountOfBlock 递归统计（mlir_exp.hpp）。
    inline void irGenerateIf(IrGenState &state, const AST &node)
    {
        if (!state.ctxArg || !state.frame)
            throw error(*node.filename, node.position, "generateIR：$IR/if 必须位于 $IR/func 的函数体内");
        const std::vector<const AST *> branches = irIfBranches(node);
        if (branches.empty())
            throw error(*node.filename, node.position, "generateIR：$IR/if 至少需要 1 个分支");

        const mlir::Location savedLoc = state.loc;
        mlir::Location nodeLoc = state.nodeLoc(node);
        if (mlir::isa<mlir::UnknownLoc>(nodeLoc))
            nodeLoc = state.loc;

        // 链的入口块 = 调用方的当前插入块；退出时插入点回到它的末尾
        mlir::Block *rootBlock = state.builder.getInsertionBlock();
        if (rootBlock == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/if 缺少插入块");

        // 在一个块里生成某分支的语句体（含块作用域 push/pop 与状态切换）。
        // terminate = true 时在块尾补 scf.yield（scf.if 的 then 区必须有终结符）。
        // 插入点与管理一律**显式设置**（不用 save/restore）：嵌套 irGenerateIf 会在
        // 多个块之间来回切，靠保存点容易把后续指令写进错误的块。
        const auto buildBody = [&state](const AST &bodyNode, mlir::Block *target, bool terminate) {
            mlir::Block *savedBlock = state.block;
            const bool savedModuleScope = state.moduleScope;
            state.block = target;
            state.moduleScope = false; // 分支体内的变量落本函数栈帧（var.md §2）
            state.builder.setInsertionPointToEnd(target);
            if (state.scope != nullptr)
                state.scope->pushBlockScope();
            irDispatch(state, bodyNode);
            if (state.scope != nullptr)
                state.scope->popBlockScope();
            state.builder.setInsertionPointToEnd(target); // dispatch 可能改过插入点
            if (terminate)
                state.builder.create<mlir::scf::YieldOp>(state.loc);
            state.block = savedBlock;
            state.moduleScope = savedModuleScope;
        };

        // 递归构建第 index 支：条件在 cur 里求值，else 区里继续下一支
        std::function<void(size_t, mlir::Block *)> buildBranch =
            [&](size_t index, mlir::Block *cur) {
                if (index >= branches.size())
                    return;
                const AST &branch = *branches[index];
                const AST *cond = irIfCondOf(branch);
                if (cond == nullptr)
                {
                    // else 支：直接在当前块里生成语句体（没有 scf.if 包装；终结符由调用方补）
                    buildBody(irIfBodyOf(branch), cur, /*terminate=*/false);
                    return;
                }

                // ① 条件在当前块里求值（槽 0）→ 严格真值化成 i1 → 立即弹出槽
                mlir::Block *savedBlock = state.block;
                state.block = cur;
                state.builder.setInsertionPointToEnd(cur);
                mlir::Value condValue;
                {
                    IrExpStack stack;
                    const size_t slot = irLowerExp(state, stack, *cond);
                    condValue = irCallTyped(state, "biu_bool_test",
                                            mlir::IntegerType::get(&state.ctx, 1),
                                            mlir::ValueRange{state.ctxArg, irFrameRead(state, slot)});
                    irFramePop(state, slot);
                }

                // ② scf.if（无结果）：then 区生成语句体，else 区继续下一支
                state.builder.setInsertionPointToEnd(cur);
                auto ifOp = state.builder.create<mlir::scf::IfOp>(
                    nodeLoc, mlir::TypeRange{}, condValue,
                    /*addThenBlock=*/false, /*addElseBlock=*/false);
                mlir::Block *thenBlock = state.builder.createBlock(&ifOp.getThenRegion());
                mlir::Block *elseBlock = state.builder.createBlock(&ifOp.getElseRegion());
                buildBody(irIfBodyOf(branch), thenBlock, /*terminate=*/true);
                buildBranch(index + 1, elseBlock);
                // else 区必须有终结符：末支缺席、else 支体、或内嵌 scf.if 之后都要补
                if (elseBlock->empty() || !elseBlock->back().hasTrait<mlir::OpTrait::IsTerminator>())
                {
                    state.builder.setInsertionPointToEnd(elseBlock);
                    state.builder.create<mlir::scf::YieldOp>(state.loc);
                }
                state.block = savedBlock;
            };

        buildBranch(0, rootBlock);
        // 退出：插入点回到链所在块的末尾（后续语句继续写这里）
        state.builder.setInsertionPointToEnd(rootBlock);
        state.block = rootBlock;
        state.loc = savedLoc;
    }

    // $IR/func → func.func：sym_name 按 subId 区分入口，function_type 符合 BIU_FN。
    // 函数体：3 个 !llvm.ptr 块参数（ctx / callee / args）；入口处建帧（容量按承载 block
    // 的表达式槽位峰值规划）、按表降级语句、出口断链并还原 ctx->callerFrame，末尾
    // func.return %callee（init 入口返回构造好的 module 对象，docs/runtime/layout.md §6.2）。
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
        // 峰值与帧变量数都**递归**统计（含 $IR/if 各分支体，见 mlir_exp.hpp）：
        // 分支体（$IR/if）内的表达式与 let 同样占本函数的帧容量。
        const size_t peak = irExpPeakOfBlock(carrier);
        // 帧变量槽数：模块作用域顶层的 let/const 落 closure（不占帧槽），**分支体内**的
        // 才是函数局部变量（docs/grammar/if.md §4）——按 moduleScope 二分统计。
        const size_t frameVars = irFrameVarCountOfBlock(carrier, moduleScope);
        mlir::OpBuilder entryBuilder(&ctx);
        entryBuilder.setInsertionPointToStart(body);
        mlir::Value callerFrame = irCall(entryBuilder, "biu_frame_current", /*hasResult=*/true,
                                         mlir::ValueRange{body->getArgument(0)}, nodeLoc);
        mlir::Value frame = irCall(entryBuilder, "biu_frame_enter", /*hasResult=*/true,
                                   mlir::ValueRange{body->getArgument(0),
                                                    irI64(entryBuilder, static_cast<int64_t>(peak + frameVars))},
                                   nodeLoc);

        // ---- 按需创建本函数作用域的 closure（docs/grammar/exp.md §9.8）----
        // 编译期判定有任何变量被分配到本函数的 closure 中时才建：value[0] = 上层作用域
        // closure（callee.__closure），变量槽由 biu_scope_define / 变量定义语句填充。
        // 当前文法没有「函数级 closure 变量」（无变量定义语句、无嵌套函数），故
        // needsClosure() 恒 false，不生成该调用；机制与原语已就位。
        if (state.scope != nullptr && state.scope->needsClosure())
        {
            // 注意：父必须在**使用点**取，不能在入口缓存——import 会替换 module.body[1]，
            // 同一个 init 函数里 import 之后的 closure 父仍是同一个模块作用域但元组已换。
            irCall(entryBuilder, "biu_frame_open_closure", /*hasResult=*/false,
                   mlir::ValueRange{body->getArgument(0), frame,
                                    irCall(entryBuilder, "biu_callee_closure", /*hasResult=*/true,
                                           mlir::ValueRange{body->getArgument(0), body->getArgument(1)},
                                           nodeLoc),
                                    irI64(entryBuilder, static_cast<int64_t>(state.scope->closureVarCount()))},
                   nodeLoc);
        }

        // ---- 函数体：按表降级承载 block 的子语句 ----
        IrGenState bodyState(ctx, body, state.moduleName, state.debug, state.scope);
        bodyState.frameVarBase = peak; // 帧局部变量从求值栈峰值之后开始
        bodyState.moduleScope = moduleScope;
        bodyState.setFuncArgs(body->getArgument(0), body->getArgument(1), frame);
        // 函数级词法作用域下的第一个控制流级作用域 = 函数体块；变量定义在降级过程中按
        // 源码顺序绑定名字（docs/grammar/var.md §4）。嵌套 block 落地时在其入口/出口
        // 各加一次 push/popBlockScope 即可。
        if (bodyState.scope != nullptr)
            bodyState.scope->pushBlockScope();
        irDispatch(bodyState, carrier);
        if (bodyState.scope != nullptr)
            bodyState.scope->popBlockScope();

        // ---- 出口：断链 + 还原调用方帧，然后返回被构造的 module 对象（callee）----
        mlir::OpBuilder &exitBuilder = bodyState.builder;
        exitBuilder.setInsertionPointToEnd(body);
        irCall(exitBuilder, "biu_frame_leave", /*hasResult=*/false,
               mlir::ValueRange{body->getArgument(0), callerFrame}, nodeLoc);
        exitBuilder.create<mlir::func::ReturnOp>(nodeLoc, mlir::ValueRange{body->getArgument(1)});
    }

    // 表驱动：$IR 规则 → 生成回调。handler 契约：按 node 生成 MLIR 节点并追加到
    // state.block（module body 或 func body——handler 自行决定挂载位置）。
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
    inline const std::array<IrRuleEntry, 19> irGenTable = {{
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
        {RuleKey{IR_RULE_SET, u8"var_name"}, &irGenerateNoop},     // 仅作 $IR/var_def 的载荷
        {RuleKey{IR_RULE_SET, u8"var_type"}, &irGenerateNoop},     // 同上
        {RuleKey{IR_RULE_SET, u8"var_init"}, &irGenerateNoop},     // 同上
        {RuleKey{IR_RULE_SET, u8"exp"}, &irGenerateExp},
        {RuleKey{IR_RULE_SET, u8"pass"}, &irGenerateNoop},
        {RuleKey{IR_RULE_SET, u8"macro_block"}, &irGenerateNoop},     // $IR/macro_* 运行期注册留空
        {RuleKey{IR_RULE_SET, u8"macro_block_add"}, &irGenerateNoop}, // 同上
        {RuleKey{IR_RULE_SET, u8"macro_stmt"}, &irGenerateNoop},      // 同上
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
            it->handler(state, child);
        }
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
        // (名字, 是否只读)：import 绑定恒只读（import.md §4）；`$IR/var_def` 取 subId
        //（0 = let / 1 = const）。只读性供赋值语句的编译期左值检查用（assign.md §3.1）。
        std::vector<std::pair<std::u8string, bool>> bound;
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
                    for (const AST *sub : irAstChildren(*stmt))
                        if (std::get<1>(sub->rule) == u8"import_bind")
                            bound.emplace_back(irImportBoundName(*sub), /*isConst=*/true);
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
                    bound.emplace_back(name, /*isConst=*/stmt->subId == 1);
                }
            }
        }
        for (const auto &entry : bound)
        {
            const std::u8string &name = entry.first;
            // 重名：模块 closure 一个名字只能有一条 var_desc（运行期 biu_scope_var_def /
            // biu_scope_define 同样拒绝）。VarRegister 已按 rootScope 双向查重，这里是
            // 生成期的兜底（例如嵌入宿主绕过 transform 直接喂 $IR 树）。
            if (!scope.bindClosureVar(name, scope.closureVarCount(), entry.second))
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
                                                       std::span<const std::u8string> ambientVars = {})
    {
        if (root.rule != RuleKey{IR_RULE_SET, u8"module"})
            throw error(*root.filename, root.position, "generateIR：根节点必须为 $IR/module");

        // 加载 func / llvm 方言（func.func 与 llvm.ptr 需要；注册于调用方上下文的
        // DialectRegistry，此处经 getOrLoadDialect 确保已加载）
        ctx.getOrLoadDialect<mlir::func::FuncDialect>();
        ctx.getOrLoadDialect<mlir::LLVM::LLVMDialect>();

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
        IrGenState state(ctx, body, moduleName, &debugInfo, &scope);
        irDispatch(state, root);

        return mlir::OwningOpRef<mlir::ModuleOp>(moduleOp);
    }
} // namespace biuc

#endif // BIUC_MLIR_GEN_HPP
