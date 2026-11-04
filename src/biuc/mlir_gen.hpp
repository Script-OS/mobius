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
        const size_t peak = irExpPeakOfBlock(carrier);
        const size_t frameVars = (state.scope != nullptr) ? state.scope->frameVarCount() : 0;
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
        bodyState.setFuncArgs(body->getArgument(0), body->getArgument(1), frame);
        irDispatch(bodyState, carrier);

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
    inline const std::array<IrRuleEntry, 10> irGenTable = {{
        {RuleKey{IR_RULE_SET, u8"func"}, &irGenerateFunc},
        {RuleKey{IR_RULE_SET, u8"import"}, &irGenerateImport},
        {RuleKey{IR_RULE_SET, u8"import_pkg"}, &irGenerateNoop},   // 仅作 $IR/import 的载荷
        {RuleKey{IR_RULE_SET, u8"import_seg"}, &irGenerateNoop},   // 同上
        {RuleKey{IR_RULE_SET, u8"import_bind"}, &irGenerateNoop},  // 同上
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

    // 预扫描 $IR 树，把每个 $IR/import 的绑定名按**生成顺序**绑定到模块作用域。
    // 生成顺序 = 模块子节点顺序（init 入口在前、macro 入口在后）；bind 的顺序 = 子节点
    // 顺序——与 irGenerateImport 里 biu_scope_define 的调用顺序完全一致。
    inline void irBindImportScope(LexicalScope &scope, const AST &root)
    {
        std::vector<std::u8string> bound;
        for (const AST *func : irAstChildren(root))
        {
            if (func->rule != RuleKey{IR_RULE_SET, u8"func"})
                continue;
            // 语句挂在 $IR/func 的承载 block（subNodes[0]，builtin/commonBlock）下
            //（与 irGenerateFunc / irDispatch 的遍历一致）
            if (func->subNodes.empty() || !std::holds_alternative<AST>(func->subNodes[0]))
                continue;
            for (const AST *stmt : irAstChildren(std::get<AST>(func->subNodes[0])))
            {
                if (stmt->rule != RuleKey{IR_RULE_SET, u8"import"})
                    continue;
                for (const AST *sub : irAstChildren(*stmt))
                    if (std::get<1>(sub->rule) == u8"import_bind")
                        bound.push_back(irImportBoundName(*sub));
            }
        }
        for (const auto &name : bound)
            scope.bindClosureVar(name, scope.closureVarCount());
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
        irBindImportScope(scope, root);

        // $IR/module 的子节点 → MLIR 节点，按表分派并追加到 module body
        IrGenState state(ctx, body, moduleName, &debugInfo, &scope);
        irDispatch(state, root);

        return mlir::OwningOpRef<mlir::ModuleOp>(moduleOp);
    }
} // namespace biuc

#endif // BIUC_MLIR_GEN_HPP
