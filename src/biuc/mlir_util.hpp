// MLIR 生成共用辅助（mlir_gen.hpp 的语句降级与 mlir_exp.hpp 的表达式 lowering 共用）
//
// 本头文件只放「与规则无关」的生成辅助：模块名 mangle、类型/常量构造、module 级全局
// 字符串常量、runtime C 函数声明、外部调用，以及生成上下文 IrGenState。规则表
// （irGenTable）与表达式求值表（irExpTable）分别在 mlir_gen.hpp / mlir_exp.hpp。
//
// 依赖链：mlir_util.hpp ← mlir_exp.hpp ← mlir_gen.hpp（单向；mlir_util 不含任何 AST
// 规则知识，只有 IrGenState 与 MLIR 构造工具）。
//
// 使用 C++ API：调用方需在 MLIRContext 的 DialectRegistry 中注册 func / llvm 方言
// （generateIR 内 getOrLoadDialect 确保已加载）；MLIR 上下文由调用方创建并持有。
// header-only（inline）：biuc_core / compiler 不链接 MLIR，仅包含本头的目标需链接
// libMLIR.so + 系统 libLLVM-20.so（见 CMakeLists.txt 与 docs/compile.md §1/§9）。

#ifndef BIUC_MLIR_UTIL_HPP
#define BIUC_MLIR_UTIL_HPP

#include <algorithm>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Builders.h"          // OpBuilder（生成插入点）
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Location.h" // FileLineColLoc / FusedLoc / UnknownLoc
#include "mlir/IR/SymbolTable.h" // irEnsureDecl：符号可见性检查
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"  // LLVM::LLVMDialect（含 LLVMOps.h.inc）
#include "mlir/Dialect/LLVMIR/LLVMTypes.h"    // LLVM::LLVMPointerType / LLVMArrayType
#include "llvm/BinaryFormat/Dwarf.h"         // DW_LANG_*（DICompileUnit 的语言码）

#include "closure.hpp"   // IrClosurePlan（闭包捕获计划，docs/grammar/def.md §5）
#include "debug_metadata.hpp" // 调试检查元数据收集（docs/debugging.md 阶段 2）
#include "highlight_tokens.hpp" // 可选语义高亮 token 收集器
#include "parser.hpp"    // AST / error()
#include "scope.hpp"     // LexicalScope（编译期词法作用域解析，docs/grammar/exp.md §9.8）
#include "transform.hpp" // IR_RULE_SET / BUILTIN_RULE_SET
#include "base64.hpp"    // base64Encode（模块名非标识符段的符号名安全序列化）

namespace biuc
{
    // ---- 调试信息（docs/compile.md §11）----
    //
    // MLIR 的 DWARF 通路有两条前提，缺一不可：
    //   1. 每条指令的 Location 是 `FileLineColLoc`（本文件 irNodeLoc / IrGenState::loc）；
    //   2. 函数**自身**的 Location 带 `LLVM::DISubprogramAttr` 元数据——
    //      MLIR 文档原文：「Having a debug info subprogram attribute on a function is
    //      required for emitting line tables from MLIR FileLocCol locations」
    //      （Dialect/LLVMIR/Transforms/Passes.td 的 ensure-debug-info-scope-on-llvm-func）。
    //      LLVMFuncOp 在 MLIR 20 没有专门的调试属性槽，`FusedLoc` 的 metadata 是唯一通用
    //      通道，故 subprogram 经 `FusedLoc::get({fileLineCol}, subprogram, ctx)` 挂上去。
    // 满足后 translateModuleToLLVMIR 就会把 FileLineColLoc 翻成 `!DILocation`，
    // 进而由 LLVM 输出 `.debug_line`（`!DICompileUnit` 由 subprogram 的引用带出）。
    struct IrDebugInfo
    {
        mlir::LLVM::DIFileAttr file;               // 源文件（name + directory）
        mlir::LLVM::DICompileUnitAttr compileUnit; // 每 module 唯一（含 DistinctAttr id）
        bool enabled = false;
    };

    // 源文件路径 → DIFileAttr：拆成 (name, directory) 两段（DWARF 约定，调试器据此
    // 拼回绝对路径）。空路径 / 无文件名 → 返回空 attr（调用方关掉调试信息）。
    inline mlir::LLVM::DIFileAttr irDIFileOf(mlir::MLIRContext &ctx, const std::string *path)
    {
        if (path == nullptr || path->empty())
            return {};
        const std::filesystem::path p(*path);
        const std::string name = p.filename().string();
        if (name.empty())
            return {};
        const std::string dir = p.parent_path().string();
        return mlir::LLVM::DIFileAttr::get(&ctx, name, dir);
    }

    // AST 节点 → MLIR Location：row/col 缺失（<= 0）或文件名缺失 → UnknownLoc。
    // 正常路径上 fillMissingPositions（parser.hpp）已保证位置可用，这里的兜底只为
    // 「手工构造 $IR AST 直接调 generateIR」的调用方（公开 API）不崩、不产生 :0:0。
    inline mlir::Location irNodeLoc(mlir::MLIRContext &ctx, const AST &node)
    {
        if (!node.filename || node.filename->empty())
            return mlir::UnknownLoc::get(&ctx);
        if (node.position.row <= 0 || node.position.col <= 0)
            return mlir::UnknownLoc::get(&ctx);
        return mlir::FileLineColLoc::get(&ctx,
                                         llvm::StringRef(*node.filename),
                                         static_cast<uint64_t>(node.position.row),
                                         static_cast<uint64_t>(node.position.col));
    }

    // 循环 / 块区域上下文（语句级 CFG 生成用，docs/grammar/loop.md §4）：
    // break / continue 的目标块 + 标签名 + 是否可 continue（block 区域不行）。
    // 每函数独立——irGenerateFunc 入口清空，因此「不允许越过函数级词法区域」由构造保证。
    struct IrLoopContext
    {
        std::u8string label;               // 标签名（空 = 无名，只能被无名的 break/continue 命中）
        mlir::Block *continueTarget = nullptr; // continue 的去处（while / for = 条件块）
        mlir::Block *breakTarget = nullptr;    // break 的去处（区域的退出块）
        bool isLoop = true;                // false = 一次性 block 区域（continue 非法）
        const AST *node = nullptr;         // 该区域的 $IR 节点（报错位置）
        size_t cleanupDepth = 0;           // 进入该区域时的 finally cleanup 栈深度
    };

    // 装饰器的「延迟绑定」（docs/grammar/decorator.md §4）：定义在 $IR/decorated 内生成时
    // **只产出对象、不写值**——落点（模块 closure / 函数 closure / 栈帧）与槽号记录在此，
    // 由 irGenerateDecorated 在装饰链自下而上算完之后再写入运行期。
    //
    // 编译期的名字登记（scope->bindFrameVar / bindClosureVar、模块预扫描）**照旧发生**，
    // 因此后续语句仍能解析到该名字；被推迟的只是运行期那次写值。
    struct DeferredBind
    {
        bool active = false;
        std::u8string name;    // 定义名（装饰后仍以这个名字绑定）
        // 0 = 模块 closure / 1 = 函数 closure / 2 = 栈帧 / **3 = 类成员槽**
        //（3 用于类体内带装饰链的成员：成员名不是外层作用域的变量，见 grammar/class.md §5）
        int place = 0;
        size_t index = 0;      // closure 槽号或帧变量序数（place == 0 时无意义）
        mlir::Value value;     // 定义产出的对象（装饰链的起点）
        // place == 3 且成员是**实例方法**（`def`）时为 true：装饰链末端写成员槽前先把
        // self 槽挂到当前实例（docs/grammar/class.md §6）。类方法 / 嵌套类型 / 函数值成员恒 false。
        bool bindSelf = false;
        // 装饰链期间必须保持 pin 的命名 type_var 占位符（定义点 / 类特化参数）。
        // 装饰链完成并绑定最终值后由 irGenerateDecorated 逐一 biu_gc_unpin。
        std::vector<mlir::Value> pinnedTypeParams;
    };

    // 生成上下文：一条「生成目标」的全部可变状态。语句 handler 与表达式 lowering 都
    // 通过它取得目标 block、函数入口参数与求值栈帧——不再从 block 参数反推。
    struct IrGenState
    {
        mlir::MLIRContext &ctx;
        mlir::Block *block;               // 生成目标（module body / func body）
        std::u8string_view moduleName;    // 规范模块全名（入口符号 mangle 的输入）
        mlir::OpBuilder builder;          // 插入点已置于 block 末尾
        mlir::Value ctxArg;               // func body 的 %arg0（runtime_ctx*）
        mlir::Value calleeArg;            // func body 的 %arg1（callee / module）
        mlir::Value frame;                // 本函数帧（biu_frame_enter 的结果）
        IrDebugInfo const *debug = nullptr; // 每 module 一份（generateIR 建立、逐层转发）
        mlir::Location loc;               // 「当前生成位置」，默认 UnknownLoc
        LexicalScope *scope = nullptr; // 编译期词法作用域（generateIR 建立、逐层转发；
                                       // 生成期按源码顺序绑定变量名 → 非 const）
        HighlightTokenCollector *highlightTokens = nullptr; // 语义高亮旁路收集器（默认关闭；
                                                             // 只记录，不影响生成结果）
        DebugMetadataCollector *debugMetadata = nullptr; // 调试检查元数据收集器（默认关闭；
                                                         // 非空才追加帧调试槽并记录）

        size_t frameVarBase = 0;          // 帧内局部变量起始槽（= 本函数的求值栈峰值）
        size_t nextVarSlot = 0;           // 本函数**下一个**帧变量槽（函数级序数，源码顺序递增；
                                          // 控制流级作用域在运行期无实体，不重新编号）
        bool moduleScope = false;         // 当前承载 block 是否为**模块作用域**（$IR/func subId 0）：
                                          // true → 变量定义落模块 closure（biu_scope_var_def），
                                          // false → 落本函数栈帧（biu_var_def，嵌套 block 用）
        // 异常处理（docs/grammar/exception.md）：当前活动的 try dispatch 块栈。
    std::vector<mlir::Block *> tryDispatch;
    // 本函数的异常出口块（rethrow + frame_leave + return NULL）；由入口生成器设置。
    mlir::Block *exceptionExit = nullptr;
    // 表达式级检查的目标覆盖：非空时优先于 tryDispatch / exceptionExit。
    // 用于 except 类型表达式（失败进入后续 handler），由 irGenerateTry 临时设置。
    mlir::Block *exceptionTargetOverride = nullptr;
    // 当前活动的 finally 清理（先留空，cleanup 任务填充）。
    struct IrCleanup
    {
        const AST *body = nullptr;
        size_t tryDepth = 0;
    };
    std::vector<IrCleanup> cleanups;

    // 语句级 CFG（docs/grammar/loop.md §4）：break / continue 的目标块栈。
        // 每函数独立——irGenerateFunc 入口 clear()（跨函数跳转因此不可能）。
        std::vector<IrLoopContext> loops;
        // ---- `def` 与闭包捕获（docs/grammar/def.md §4/§5）----
        size_t defSeq = 0;              // 本函数的 `def` 生成序号（符号名去重，确定性）
        size_t nextClosureSlot = 0;     // 本函数**下一个** closure 变量槽（被捕获变量专用）
        bool hasOwnClosure = false;     // 本函数是否拥有自己的 closure（= 有被捕获变量）
        const IrClosurePlan *closurePlan = nullptr; // 捕获计划（名字 → closure 槽号）

        // ---- 类型参数（docs/grammar/def.md / class.md）----
        // 当前函数若是一个直接类成员（方法 / __init__ / @op），这里保存所属类的类型参数
        // 名（顺序与类 spec_desc 一致），函数体入口据此从 self/Self 上下文物化实际类型。
        // 嵌套函数不继承该列表（它们经 closure 捕获外层已物化的类型参数值）。
        std::vector<std::u8string> enclosingClassTypeParams;
        // 声明点（def/class）的类型参数占位符值（已 pin），供 VarPlace::TypeParam 读取。
        // 新建函数 / 默认值 thunk 状态默认空表：其中若仍解析到外层 TypeParam 绑定，
        // 会在 irLowerVar 中报“类型参数在当前生成上下文中不可用”，避免读到别的帧。
        std::vector<mlir::Value> typeParamValues;

        // ---- `return` 语句（docs/grammar/return.md §4）----
        // 调用方帧：函数入口 `biu_frame_current(ctx)` 的结果，由 irGenerateFunc /
        // irGenerateDef 写入。`$IR/return` 就地用它做 `biu_frame_leave` 断链——
        // 它是块支配的 SSA 值，任何块（含 if / loop 体内）都能直接使用。
        mlir::Value callerFrame;
        // 仅 `$IR/def` 的**用户函数体**为 true（模块 init 入口 / macro 入口 / 默认值
        // thunk 均为 false）：`return` 只对用户函数有意义（模块入口的契约是返回
        // module 对象），这是生成期的第二道防线（第一道在
        // return.hpp 的 SemanticCheck）。
        bool inDefBody = false;

        // 仅用户 def 函数体中的表达式求值把 `Self` 解析为当前函数对象的 Self 上下文；
        // 缺省 false（模块 init / 预填充 / 默认值 thunk / 声明点约束仍产生无名 type_var）。
        // 嵌套 def / 类 / 接口 / 枚举的定义点求值会临时关闭此标志并恢复。
        bool resolveSelfExpr = false;

        // ---- 装饰器（docs/grammar/decorator.md §4）----
        // 非空时，定义生成器**只产出对象、不写值**：把名字与落点记录到 *deferred，
        // 由 irGenerateDecorated 在装饰链算完后写入。默认 nullptr → 既有行为逐字不变。
        DeferredBind *deferred = nullptr;

        // ---- 类成员（docs/grammar/class.md §4/§5）----
        // 两个**定向模式**：非空时定义生成器改为「产出对象 + biu_member_def」，不做名字绑定。
        // 默认皆为 null → 既有行为逐字不变。
        //   prefillInst：成员预填充函数里的**实例**（args[0]）→ 写实例成员槽；
        //   memberOwner：类对象本身 → 写类成员槽（isConst 恒 true）。
        // 二者互斥，且都不会同时与 deferred 生效（成员定义没有独立名字）。
        mlir::Value prefillInst;  // 实例成员落点
        mlir::Value memberOwner;  // 类成员落点
        // 成员模式下用于暂存成员名 biu_bytes 的帧槽（写 biu_member_def 前先落槽，
        // 避免新建的 bytes 在调用前的 GC 空窗里不可达）。由 irGenerateClass 分配。
        size_t memberScratch = 0;

        IrGenState(mlir::MLIRContext &context, mlir::Block *target, std::u8string_view name,
                   IrDebugInfo const *debugInfo = nullptr, LexicalScope *lexicalScope = nullptr,
                   HighlightTokenCollector *tokenCollector = nullptr,
                   DebugMetadataCollector *metadataCollector = nullptr)
            : ctx(context), block(target), moduleName(name), builder(&context), debug(debugInfo),
              loc(mlir::UnknownLoc::get(&context)), scope(lexicalScope), highlightTokens(tokenCollector),
              debugMetadata(metadataCollector)
        {
            builder.setInsertionPointToEnd(target);
        }

        // 本状态的源码位置：调试信息关闭（generateIR 的 emitDebugInfo=false，或源文件名
        // 不可用）时恒为 UnknownLoc——关掉开关即回到「无位置的旧行为」。
        mlir::Location nodeLoc(const AST &node) const
        {
            if (debug == nullptr || !debug->enabled)
                return mlir::UnknownLoc::get(&ctx);
            return irNodeLoc(ctx, node);
        }

        // 函数体上下文的三个入口值：%arg0（ctx）/ %arg1（callee）/ 本帧
        void setFuncArgs(mlir::Value ctxValue, mlir::Value calleeValue, mlir::Value frameValue)
        {
            ctxArg = ctxValue;
            calleeArg = calleeValue;
            frame = frameValue;
        }
    };

    // ---- 调试检查 metadata 收集辅助（docs/debugging.md 阶段 2）----
    //
    // 只在 state.debugMetadata 非空（CompileManager 的 -g 开关开启）时生效；默认构建
    // 不记录 metadata、不追加 debug 槽、不生成调试登记调用。
    inline void irDebugBeginFunction(IrGenState &state, const std::u8string &symbol,
                                     size_t frameVarBase, size_t debugClosureSlot)
    {
        if (state.debugMetadata == nullptr)
            return;
        state.debugMetadata->beginFunction(
            std::string(reinterpret_cast<const char *>(symbol.data()), symbol.size()),
            frameVarBase, debugClosureSlot);
    }

    inline void irDebugEndFunction(IrGenState &state)
    {
        if (state.debugMetadata != nullptr)
            state.debugMetadata->endFunction();
    }

    inline void irDebugPushBlockScope(IrGenState &state, const AST &node)
    {
        if (state.debugMetadata != nullptr)
        {
            const std::pair<int, int> lines = irDebugSourceLines(node);
            state.debugMetadata->beginScope(lines.first, lines.second);
        }
        if (state.scope != nullptr)
            state.scope->pushBlockScope();
    }

    inline void irDebugPopBlockScope(IrGenState &state)
    {
        if (state.debugMetadata != nullptr)
        {
            static const std::vector<size_t> empty;
            state.debugMetadata->endScope(state.scope != nullptr
                                              ? state.scope->currentBlockFrameSlots()
                                              : empty);
        }
        if (state.scope != nullptr)
            state.scope->popBlockScope();
    }

    // 解析结果 → semantic-token 修饰符。source `const` 变量、import 绑定和 builtin
    // 是只读着色对象；def / class / enum / interface 本身虽以 const 变量绑定，但
    // 不属于语言层的 “只读变量” 语义，不额外加 readonly。
    inline uint32_t irHighlightBindingModifiers(const VarBinding &binding)
    {
        if (binding.defaultLibrary)
            return HIGHLIGHT_MOD_READONLY | HIGHLIGHT_MOD_DEFAULT_LIBRARY;
        if (binding.isConst && (binding.kind == HighlightTokenKind::Variable ||
                                binding.kind == HighlightTokenKind::Property ||
                                binding.kind == HighlightTokenKind::Namespace))
            return HIGHLIGHT_MOD_READONLY;
        return 0;
    }

    inline void irRecordHighlight(IrGenState &state, const Tokenizer::CodePosition &position,
                                  std::u8string_view text, HighlightTokenKind kind,
                                  uint32_t modifiers = 0)
    {
        if (state.highlightTokens != nullptr)
            state.highlightTokens->add(position, text, kind, modifiers);
    }

    // ---- 语句级 CFG 辅助（docs/grammar/loop.md §4）----
    //
    // 语句级控制流（if / while / for / block / break / continue）一律生成**显式 CFG 块**
    // + `cf.br` / `cf.cond_br`：break / continue 必须能跳到循环之外的块，而 scf.if /
    // scf.while 的 region 是单块的、无法从内部跳到外部。表达式级短路（and / or）仍用
    // scf.if —— 它的 region 自包含，可嵌在任意 CFG 块里。
    //
    // 与运行期模型的配合：本编译器是**栈式**的，中间值都落在运行期帧槽里，因此跨块传递
    // 不依赖 SSA phi——块的切换只影响「后续指令写进哪个块」。

    // 块是否已有终结符（`cf.br` / `llvm.unreachable` / `func.return` …）
    inline bool irTerminated(mlir::Block *block)
    {
        return block != nullptr && !block->empty() &&
               block->back().hasTrait<mlir::OpTrait::IsTerminator>();
    }

    // 把插入点切到 block 末尾，并同步 state.block
    inline void irSetBlock(IrGenState &state, mlir::Block *block)
    {
        state.block = block;
        state.builder.setInsertionPointToEnd(block);
    }

    // 在**同一 region** 末尾追加一个新块并切换过去
    inline mlir::Block *irNewBlock(IrGenState &state)
    {
        mlir::Region *region = state.block->getParent();
        if (region == nullptr)
            throw std::runtime_error("generateIR：语句级 CFG 需要一个 region 承载块");
        mlir::Block *block = state.builder.createBlock(region);
        irSetBlock(state, block);
        return block;
    }

    // 保证当前块还有位置可写：已有终结符（break / continue 之后的死代码）→ 追加一个
    // 新块继续生成（死块，语义等价，但 AST 结构不被跳过）。
    inline void irEnsureOpenBlock(IrGenState &state)
    {
        if (irTerminated(state.block))
            irNewBlock(state);
    }

    // 模块名 → 入口符号后缀：逐段转换、段间 '.' 保留
    //（docs/runtime/layout.md §6.2/§6.3：biu_module$init$<名> / biu_module$macro$<名>）。
    // - 段内字符全属 MLIR/LLVM 裸标识符安全集 [A-Za-z0-9_$] → 原样保留：'.' 为 MLIR 裸
    //   标识符 / LLVM IR 裸标识符合法字符（已实证），不再转下划线；
    // - 否则该段整体 base64（base64Encode：无填充、'+'→'_'、'/'→'$'）并加前缀 "b64$"——
    //   '$' 不在模块段字符集中，保证 base64 段与原样 ASCII 段永不碰撞。
    //   该分支覆盖两类段：(a) 含非 ASCII 段（UTF-8 多语言字符，MLIR 符号名无法裸表示）；
    //   (b) 含非标识符 ASCII 字符的段——典型是 package 名（package.yaml 的 name 不做
    //   标识符校验，如 "my-lib"），其 '-' 等字符必须在符号名中转义，否则
    //   ModuleOp::verify / JIT 直接失败。
    inline std::u8string irMangleModuleName(std::u8string_view moduleName)
    {
        std::u8string result;
        size_t start = 0;
        while (true)
        {
            size_t dot = moduleName.find(u8'.', start);
            std::u8string_view seg = (dot == std::u8string_view::npos)
                ? moduleName.substr(start)
                : moduleName.substr(start, dot - start);
            if (std::all_of(seg.begin(), seg.end(), [](char8_t c) {
                    return (c >= u8'a' && c <= u8'z') || (c >= u8'A' && c <= u8'Z') ||
                           (c >= u8'0' && c <= u8'9') || c == u8'_' || c == u8'$';
                }))
                result += seg;
            else
                result += u8"b64$" + base64Encode(seg);
            if (dot == std::u8string_view::npos)
                break;
            result += u8'.';
            start = dot + 1;
        }
        return result;
    }

    // RuleKey → "<set>/<name>" 字符串（错误消息用，如 "$IR/func"）。
    inline std::string irRuleName(const RuleKey &key)
    {
        return std::string(reinterpret_cast<const char *>(std::get<0>(key).data()), std::get<0>(key).size())
            + "/" + std::string(reinterpret_cast<const char *>(std::get<1>(key).data()), std::get<1>(key).size());
    }

    inline mlir::Type irPtrType(mlir::MLIRContext &ctx)
    {
        return mlir::LLVM::LLVMPointerType::get(&ctx, 0);
    }

    // 函数体 block → 所属 module 的 body block（全局字符串常量挂在这里）
    inline mlir::Block *irModuleBodyOf(mlir::Block *funcBody)
    {
        mlir::Operation *owner = funcBody->getParentOp();
        if (owner == nullptr)
            return nullptr;
        auto moduleOp = owner->getParentOfType<mlir::ModuleOp>();
        if (!moduleOp)
            return nullptr;
        return &moduleOp.getBodyRegion().front();
    }

    // 字符串常量 → !llvm.ptr：module 级 llvm.mlir.global internal constant（带结尾 NUL）
    // + llvm.mlir.addressof。每次调用新建一个全局（名字按既有全局数递增，模块内唯一）。
    // 注：本安装的 MLIR 无 `Op::create` 静态工厂 → 一律经 OpBuilder::create<T>。
    inline mlir::Value irStringPtr(mlir::OpBuilder &builder, mlir::Block *funcBody, const std::u8string &text)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        mlir::Block *moduleBody = irModuleBodyOf(funcBody);
        if (moduleBody == nullptr)
            throw std::runtime_error("generateIR：无法定位 module body（函数体未挂接到 module）");
        size_t index = 0;
        for ([[maybe_unused]] auto global : moduleBody->getOps<mlir::LLVM::GlobalOp>())
            ++index;
        std::string name = "__biu_str_" + std::to_string(index);
        std::string data(reinterpret_cast<const char *>(text.data()), text.size());
        data.push_back('\0');
        mlir::OpBuilder moduleBuilder(moduleBody, moduleBody->begin());
        auto arrayTy = mlir::LLVM::LLVMArrayType::get(mlir::IntegerType::get(ctx, 8), data.size());
        moduleBuilder.create<mlir::LLVM::GlobalOp>(mlir::UnknownLoc::get(ctx), arrayTy, /*isConstant=*/true,
                                                   mlir::LLVM::Linkage::Internal, name,
                                                   mlir::StringAttr::get(ctx, data));
        return builder.create<mlir::LLVM::AddressOfOp>(mlir::UnknownLoc::get(ctx), irPtrType(*ctx),
                                                       mlir::FlatSymbolRefAttr::get(ctx, name));
    }

    // 立即量：i64 / i1
    inline mlir::Value irI64(mlir::OpBuilder &builder, int64_t value)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return builder.create<mlir::LLVM::ConstantOp>(mlir::UnknownLoc::get(ctx), mlir::IntegerType::get(ctx, 64),
                                                      builder.getI64IntegerAttr(value));
    }

    inline mlir::Value irF64(mlir::OpBuilder &builder, double value)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return builder.create<mlir::LLVM::ConstantOp>(mlir::UnknownLoc::get(ctx), mlir::Float64Type::get(ctx),
                                                      builder.getF64FloatAttr(value));
    }

    inline mlir::Value irBool(mlir::OpBuilder &builder, bool value)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return builder.create<mlir::LLVM::ConstantOp>(mlir::UnknownLoc::get(ctx), mlir::IntegerType::get(ctx, 1),
                                                     builder.getBoolAttr(value));
    }

    // 空指针常量（!llvm.ptr 的 0）
    inline mlir::Value irNull(mlir::OpBuilder &builder)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return builder.create<mlir::LLVM::ZeroOp>(mlir::UnknownLoc::get(ctx), irPtrType(*ctx));
    }

    // 外部符号声明（llvm.func，无 body）：LLVM 方言要求被 llvm.call / llvm.mlir.addressof
    // 引用的符号在本 module 作用域内可见（否则验证失败「does not reference a symbol in
    // the current scope」）。已存在同名符号 → 恒等返回。
    inline void irEnsureDecl(mlir::Block *moduleBody, llvm::StringRef name, mlir::Type result,
                             llvm::ArrayRef<mlir::Type> inputs)
    {
        mlir::Operation *moduleOp = moduleBody->getParentOp();
        mlir::MLIRContext *ctx = moduleOp->getContext();
        if (mlir::SymbolTable::lookupSymbolIn(moduleOp, name) != nullptr)
            return;
        mlir::OpBuilder moduleBuilder(moduleBody, moduleBody->begin());
        auto fnType = mlir::LLVM::LLVMFunctionType::get(result, inputs);
        moduleBuilder.create<mlir::LLVM::LLVMFuncOp>(mlir::UnknownLoc::get(ctx), name, fnType);
    }

    // runtime C 函数声明（签名与 src/biu_rt/ops.h 的 C 原型逐字一致——无 ABI 谎报；
    // 声明必须显式给出返回类型，否则 LLVMFunctionType::get 收到空 Type 会崩溃）。
    inline void irDeclareRuntimeFns(mlir::Block *moduleBody)
    {
        mlir::MLIRContext *ctx = moduleBody->getParentOp()->getContext();
        mlir::Type ptr = irPtrType(*ctx);
        mlir::Type i64 = mlir::IntegerType::get(ctx, 64);
        mlir::Type i1 = mlir::IntegerType::get(ctx, 1);
        mlir::Type f64 = mlir::Float64Type::get(ctx);
        mlir::Type voidTy = mlir::LLVM::LLVMVoidType::get(ctx);
        // §7 / §5 / §2：import 与 scope 绑定
        irEnsureDecl(moduleBody, "biu_bytes_new", ptr, {ptr, ptr, i64, i1});
        irEnsureDecl(moduleBody, "biu_import", ptr, {ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_get", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_scope_define", voidTy, {ptr, ptr, ptr, ptr, i1});
        // §7 模块作用域预分配（模块 init 入口）：slots = 完整模块 closure 变量槽数
        irEnsureDecl(moduleBody, "biu_scope_reserve", i1, {ptr, ptr, i64});
        // §7 模块级变量定义（docs/grammar/var.md §2/§6）：带类型约束，返回 bool（丢弃）
        irEnsureDecl(moduleBody, "biu_scope_var_def", i1, {ptr, ptr, ptr, ptr, ptr, i1});
        // §10：ref 对象（docs/grammar/ref.md §5）——构造 / 成员引用构造 / 解 ref / 保持 ref 校验，
        // 以及三个「不解 ref」的变体（refExp 单参数形式的内层表达式用，ref.md §6）
        irEnsureDecl(moduleBody, "biu_ref_new", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_member_ref_new", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_ref_resolve", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_ref_check", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_call_keep_ref", ptr, {ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_invoke_keep_ref", ptr, {ptr, ptr, ptr, ptr});
        // §8：栈帧生命周期与求值栈（docs/grammar/exp.md §9）
        irEnsureDecl(moduleBody, "biu_frame_current", ptr, {ptr});
        irEnsureDecl(moduleBody, "biu_frame_enter", ptr, {ptr, i64});
        irEnsureDecl(moduleBody, "biu_frame_leave", voidTy, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_frame_push", voidTy, {ptr, ptr, i64, ptr});
        irEnsureDecl(moduleBody, "biu_frame_read", ptr, {ptr, ptr, i64});
        irEnsureDecl(moduleBody, "biu_frame_pop", ptr, {ptr, ptr, i64});
        // §8 函数作用域 closure（按需创建）与读取
        irEnsureDecl(moduleBody, "biu_frame_closure", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_frame_open_closure", ptr, {ptr, ptr, ptr, i64});
        // 运算符符号量：builtin.Operator 枚举位置是**编译期常量**（docs/grammar/exp.md §9.4
        // 「枚举位置表」），故按索引直取——不再传名字做遍历查找。
        irEnsureDecl(moduleBody, "biu_op_symbol_at", ptr, {ptr, i64});
        // 求值入口：builtin.Int 构造 / 运算符分派 / 比较协议（type_sys.h、ops.h §6）
        irEnsureDecl(moduleBody, "biu_int_from_i64", ptr, {ptr, i64});
        irEnsureDecl(moduleBody, "biu_int_from_decimal", ptr, {ptr, ptr, i64});
        irEnsureDecl(moduleBody, "biu_float_from_double", ptr, {ptr, f64});
        irEnsureDecl(moduleBody, "biu_list_new", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_list_push", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_dict_new", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_dict_put", ptr, {ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_dict_insert", ptr, {ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_set_new", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_set_insert", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_exception_raise", voidTy, {ptr, ptr, ptr, i64, i64});
        irEnsureDecl(moduleBody, "biu_exception_pending", i1, {ptr});
        irEnsureDecl(moduleBody, "biu_exception_current", ptr, {ptr});
        irEnsureDecl(moduleBody, "biu_exception_take", ptr, {ptr});
        irEnsureDecl(moduleBody, "biu_exception_suspend", ptr, {ptr});
        irEnsureDecl(moduleBody, "biu_exception_resume", voidTy, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_exception_clear", voidTy, {ptr});
        irEnsureDecl(moduleBody, "biu_exception_rethrow", voidTy, {ptr});
        irEnsureDecl(moduleBody, "biu_exception_entry_boundary", voidTy, {ptr});
        irEnsureDecl(moduleBody, "biu_obj_is_type", i1, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_str_from_utf8", ptr, {ptr, ptr, i64});
        irEnsureDecl(moduleBody, "biu_call_op_at", ptr, {ptr, i64, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_call_op_at_keep_ref", ptr, {ptr, i64, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_compare", ptr, {ptr, ptr, ptr, ptr});
        // §7 变量按编译期位置直取（docs/grammar/exp.md §9.8 词法作用域）：
        // callee.__closure（上层作用域 closure）/ closure 槽直取 / 父 closure / builtin 下标
        irEnsureDecl(moduleBody, "biu_callee_closure", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_closure_var_at", ptr, {ptr, ptr, i64});
        irEnsureDecl(moduleBody, "biu_closure_parent", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_builtin_var_at", ptr, {ptr, i64});
        // §7.2 变量定义与按槽读取（docs/grammar/var.md §5/§6）：
        //   biu_var_def(frame, slot, name, type, value, isConst) → bool（丢弃结果，错误经
        //     ctx->exception 反映；name/type/value 均为 ptr，isConst 为 i1）
        //   biu_frame_var_value(frame, slot) → 变量值（帧变量槽 → var_desc → value）
        irEnsureDecl(moduleBody, "biu_var_def", i1, {ptr, ptr, i64, ptr, ptr, ptr, i1});
        irEnsureDecl(moduleBody, "biu_frame_var_value", ptr, {ptr, ptr, i64});
        // §11 赋值落地（docs/grammar/assign.md §5）：按槽写帧 / closure 变量（bool 丢弃，
        // 错误经 ctx->exception 反映）+ 经 ref 的 setter 赋值（bool 丢弃）＋既有的 biu_set（void）
        irEnsureDecl(moduleBody, "biu_frame_var_set", i1, {ptr, ptr, i64, ptr});
        irEnsureDecl(moduleBody, "biu_closure_var_set", i1, {ptr, ptr, i64, ptr});
        irEnsureDecl(moduleBody, "biu_ref_assign", i1, {ptr, ptr, ptr});
        // §12 迭代协议（docs/grammar/iter.md）：取迭代器 / 是否结束 / 取下一个元素
        irEnsureDecl(moduleBody, "biu_iter_new", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_iter_done", i1, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_iter_next", ptr, {ptr, ptr});
        // §13 函数定义与闭包定义槽（docs/grammar/def.md）：
        //   biu_native_new(fn_ptr) → biu_native（函数指针包装 / 参数默认值工厂）
        //   biu_func_new(name, spec_desc, arg_desc, fn_native, ret_type, closure) → 函数对象
        //   biu_arg_at(args, i) → 第 i 个位置实参（函数体入口绑定参数）
        //   biu_func_param(callee, i) → 第 i 个参数的声明约束（同上）
        //   biu_closure_var_def(closure, i, name, type, value, isConst) → bool（丢弃结果）
        irEnsureDecl(moduleBody, "biu_native_new", ptr, {ptr, ptr}); // (ctx, fn_ptr)
        irEnsureDecl(moduleBody, "biu_func_new", ptr, {ptr, ptr, ptr, ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_arg_at", ptr, {ptr, ptr, i64});
        irEnsureDecl(moduleBody, "biu_func_param", ptr, {ptr, ptr, i64});
        irEnsureDecl(moduleBody, "biu_closure_var_def", i1, {ptr, ptr, i64, ptr, ptr, ptr, i1});
        // §14 enum 类型对象构造（docs/grammar/enum.md §5）：biu_enum_new(name, symbol_names)
        //   → 枚举对象（type → builtin.Enum、extendType = BIU_ENUM_EXTEND_TYPE）；
        //   symbol_names 为元素是「非空 biu_bytes」的元组（空枚举传 size == 0 的元组）。
        irEnsureDecl(moduleBody, "biu_enum_new", ptr, {ptr, ptr, ptr});
        // §15 interface 类型对象构造（docs/grammar/interface.md §5）：
        //   biu_interface_new(name, desc, sigs, constMask) → 接口对象
        //   （type → builtin.Interface、extendType = BIU_INTERFACE_EXTEND_TYPE）
        //   desc = 2n 元组（成员名 bytes + 类型约束，约束可为 NULL）；
        //   sigs = n 元组（属性 NULL / 方法参数描述表：名、约束、默认值 NULL）；
        //   constMask 第 i 位 = 成员 i 是否只读（只读 → FIELD_TAG_CONST）。
        irEnsureDecl(moduleBody, "biu_interface_new", ptr, {ptr, ptr, ptr, ptr, i64});
        // §16 类类型对象构造与成员定义（docs/grammar/class.md §4）：
        //   biu_class_new(name, closure, spec_desc, member_index, mixins, prefill,
        //                 op_table, class_member_index) → class 对象
        //     （type → builtin.Class、extendType = BIU_CLASS_EXTEND_TYPE；容量 = 8 + 类成员数）
        //   biu_member_def(obj, name, value, isConst) → bool（丢弃结果，错误经 ctx->exception 反映）
        //     普通实例 → 成员索引表（槽 = 序数）；class 对象 → 类成员索引表（槽 = 8 + 序数）
        irEnsureDecl(moduleBody, "biu_class_new", ptr,
                     {ptr, ptr, ptr, ptr, ptr, ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_member_def", i1, {ptr, ptr, ptr, ptr, i1});
        // §13 方法函数对象的 self / Self 上下文槽绑定（docs/grammar/class.md §6）：
        //   biu_func_obj_bind_self(fn, self)：把**实例方法**函数对象的 body[0] 置为实例。
        //   生成端只在成员预填充模式、且成员是 `def` 时调用（函数值成员不调用）。
        //   biu_func_obj_bind_self_type(fn, owner)：把**类方法**函数对象的 body[1] 置为
        //   所属 class（self 槽保持 NULL）。生成端在写类成员槽时调用。
        irEnsureDecl(moduleBody, "biu_func_obj_bind_self", voidTy, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_func_obj_bind_self_type", voidTy, {ptr, ptr, ptr});
        // §13 原型派生（docs/grammar/class.md §7）：
        //   biu_func_obj_derive(proto, self, pin) → 函数对象（共享描述对象、body[0] = self）。
        //   预填充用它为每个实例派生 `__init__` 副本；biu_super 用它临时派生被调对象。
        irEnsureDecl(moduleBody, "biu_func_obj_derive", ptr, {ptr, ptr, ptr, i1});
        // 编译器特殊函数 super(type, *initArgs)（docs/grammar/class.md §7.1）：
        //   biu_super(callee, type, args) → 被调 __init__ 的结果；callee = 本函数对象。
        irEnsureDecl(moduleBody, "biu_super", ptr, {ptr, ptr, ptr, ptr});
        // §5.2.1 运算符实现登记（docs/grammar/class.md §6.3）：
        //   biu_op_impl_add(cls, index, fn)：按函数描述对象的**声明参数约束**组
        //   `(左类型, 右类型, 实现)` 三元组，懒建 / 追加到 class __op_table[index]；
        //   参数个数与 arity 不符、约束里没有 Self、索引越界 → 置错。
        irEnsureDecl(moduleBody, "biu_op_impl_add", voidTy, {ptr, ptr, i64, ptr});
        irEnsureDecl(moduleBody, "biu_set", voidTy, {ptr, ptr, ptr, ptr});
        // §9 求值支撑：元组装配 / Self / 函数类型 / 调用分派 / 真值与逻辑
        irEnsureDecl(moduleBody, "biu_tuple_new", ptr, {ptr, i64});
        irEnsureDecl(moduleBody, "biu_tuple_set", voidTy, {ptr, ptr, i64, ptr});
        irEnsureDecl(moduleBody, "biu_self_type_var", ptr, {ptr});
        irEnsureDecl(moduleBody, "biu_self_type_value", ptr, {ptr, ptr});
        // 命名 type_var 占位符（pin 由调用方决定；声明点代码用 pin=true + biu_gc_unpin）。
        irEnsureDecl(moduleBody, "biu_named_type_var", ptr, {ptr, ptr, i1});
        // 代码生成可调用的 unpin（gc.h 的 unpinGCItem 是宏，不能直接进 IR）。
        irEnsureDecl(moduleBody, "biu_gc_unpin", ptr, {ptr, ptr});
        // 当前函数自身 / 所属类的特化实参读取（运行时按名字表与环境解析）。
        irEnsureDecl(moduleBody, "biu_func_type_arg", ptr, {ptr, ptr, i64});
        irEnsureDecl(moduleBody, "biu_class_type_arg", ptr, {ptr, ptr, i64});
        // 当前函数对象的 Self/类上下文来源（self_type 槽优先，否则 self 槽）。
        irEnsureDecl(moduleBody, "biu_callee_self_context", ptr, {ptr, ptr});
        // 小写 self：读取当前函数对象自身的 self 槽（不解 self_type，不回退到类对象）。
        irEnsureDecl(moduleBody, "biu_callee_self", ptr, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_func_type_new", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_invoke", ptr, {ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_type_spec", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_bool_is_type", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_bool_and", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_bool_or", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_bool_xor", ptr, {ptr, ptr, ptr});
        // `and` / `or` 短路：真值条件（i1）与分支结果归一化
        irEnsureDecl(moduleBody, "biu_bool_test", i1, {ptr, ptr});
        irEnsureDecl(moduleBody, "biu_bool_normalize", ptr, {ptr, ptr});
    }

    // 目标 module 的 init 入口声明（BIU_FN：biu_ptr(runtime_ctx*, biu_ptr, biu_ptr)）
    inline void irDeclareInitFn(mlir::Block *moduleBody, llvm::StringRef symbol)
    {
        mlir::MLIRContext *ctx = moduleBody->getParentOp()->getContext();
        mlir::Type ptr = irPtrType(*ctx);
        irEnsureDecl(moduleBody, symbol, ptr, {ptr, ptr, ptr});
    }

    // biu_bytes_new(ctx, data, len, pin) —— 名字载体（见下方 pin 说明）
    //
    // pin = false：名称 bytes 在**同一次调用内即被消费**——要么经 biu_import 复制进
    // 完整名（ops.h §5），要么写进 module 变量环境的 var_desc（biu_scope_define）后
    // 由模块可达。本 runtime 的 GC 不在分配路径上触发（只有显式 GCCollect/GCLoop），
    // 故两次调用之间不可能被回收；若将来改为分配触发 GC，须改 pin=true 并显式解除
    // （`unpinGCItem` 是 gc.h 的宏、没有可调用的符号，故当前不能在 IR 里调用它）。
    inline mlir::Value irBytesLiteral(mlir::OpBuilder &builder, mlir::Block *funcBody, mlir::Value ctxValue,
                                      const std::u8string &text, mlir::Location loc)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        mlir::Type ptr = irPtrType(*ctx);
        mlir::Value data = irStringPtr(builder, funcBody, text);
        mlir::Value len = irI64(builder, static_cast<int64_t>(text.size()));
        mlir::Value pin = irBool(builder, false);
        auto call = builder.create<mlir::LLVM::CallOp>(loc, mlir::TypeRange{ptr},
                                                       mlir::FlatSymbolRefAttr::get(ctx, "biu_bytes_new"),
                                                       mlir::ValueRange{ctxValue, data, len, pin});
        return call.getResult();
    }

    // 无位置版本（旧行为：UnknownLoc）
    inline mlir::Value irBytesLiteral(mlir::OpBuilder &builder, mlir::Block *funcBody, mlir::Value ctxValue,
                                      const std::u8string &text)
    {
        return irBytesLiteral(builder, funcBody, ctxValue, text, mlir::UnknownLoc::get(builder.getContext()));
    }

    // 带位置的重载：名字载体与所在表达式同一源码位置（state.loc）
    inline mlir::Value irBytesLiteral(IrGenState &state, const std::u8string &text)
    {
        return irBytesLiteral(state.builder, state.block, state.ctxArg, text, state.loc);
    }

    // 外部 C 函数调用（实参类型自由，返回值类型显式给出；`mlir::Type{}` = 无返回值）。
    // 位置显式版本：调用方（表达式 lowering / 语句降级）传入当前源码位置，使 `llvm.call`
    // 带上 `FileLineColLoc`（DWARF 行表的来源，docs/compile.md §11）。
    // 注：`mlir::Location` 没有默认构造函数，故「无位置」用独立的重载而不是默认实参。
    inline mlir::Value irCallTyped(mlir::OpBuilder &builder, llvm::StringRef callee, mlir::Type resultType,
                                   mlir::ValueRange args, mlir::Location loc)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        // TypeRange 持有类型数组的指针：不能用 mlir::TypeRange{resultType} 的
        // initializer_list 临时量初始化一个跨语句存活的局部变量（临时量在语句末销毁，
        // 优化构建会留下悬空类型，导致生成 !builtin<> / 未注册操作）。
        mlir::Type resultTypes[1] = {resultType};
        mlir::TypeRange results = resultType
                                      ? mlir::TypeRange(llvm::ArrayRef<mlir::Type>(resultTypes, 1))
                                      : mlir::TypeRange{};
        auto call = builder.create<mlir::LLVM::CallOp>(loc, results, mlir::FlatSymbolRefAttr::get(ctx, callee), args);
        return resultType ? call.getResult() : mlir::Value{};
    }

    // 无位置版本：loc = UnknownLoc（不进行表，用于常量 / 全局 / 声明附近的调用）
    inline mlir::Value irCallTyped(mlir::OpBuilder &builder, llvm::StringRef callee, mlir::Type resultType,
                                   mlir::ValueRange args)
    {
        return irCallTyped(builder, callee, resultType, args, mlir::UnknownLoc::get(builder.getContext()));
    }

    // 外部 C 函数调用（实参类型自由，可选 !llvm.ptr 返回值）
    inline mlir::Value irCall(mlir::OpBuilder &builder, llvm::StringRef callee, bool hasResult, mlir::ValueRange args,
                              mlir::Location loc)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return irCallTyped(builder, callee, hasResult ? irPtrType(*ctx) : mlir::Type{}, args, loc);
    }

    inline mlir::Value irCall(mlir::OpBuilder &builder, llvm::StringRef callee, bool hasResult, mlir::ValueRange args)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return irCall(builder, callee, hasResult, args, mlir::UnknownLoc::get(ctx));
    }

    // 带位置的重载：用 state.loc（「当前生成位置」）。表达式 lowering 一律走这两个。
    inline mlir::Value irCallTyped(IrGenState &state, llvm::StringRef callee, mlir::Type resultType,
                                   mlir::ValueRange args)
    {
        return irCallTyped(state.builder, callee, resultType, args, state.loc);
    }

    inline mlir::Value irCall(IrGenState &state, llvm::StringRef callee, bool hasResult, mlir::ValueRange args)
    {
        return irCall(state.builder, callee, hasResult, args, state.loc);
    }

    // 调试构建的帧登记：只声明/生成 biu_debug_frame_enter（运行期 ABI 见
    // src/biu_rt/debug.h）。调用点由 metadata collector 开关门控。
    inline void irDeclareDebugRuntimeFns(mlir::Block *moduleBody)
    {
        mlir::MLIRContext *ctx = moduleBody->getParentOp()->getContext();
        mlir::Type ptr = irPtrType(*ctx);
        mlir::Type i64 = mlir::IntegerType::get(ctx, 64);
        mlir::Type voidTy = mlir::LLVM::LLVMVoidType::get(ctx);
        irEnsureDecl(moduleBody, "biu_debug_frame_enter", voidTy, {ptr, ptr, ptr, i64});
    }

    inline void irEmitDebugFrameEnter(mlir::OpBuilder &builder, mlir::Block *moduleBody,
                                      mlir::Value ctxArg, mlir::Value calleeArg,
                                      mlir::Value frame, size_t debugClosureSlot,
                                      mlir::Location loc)
    {
        if (moduleBody == nullptr)
            throw std::runtime_error("generateIR：无法定位调试帧登记所需的 module body");
        irDeclareDebugRuntimeFns(moduleBody);
        irCallTyped(builder, "biu_debug_frame_enter", mlir::Type{},
                    mlir::ValueRange{ctxArg, frame, calleeArg,
                                     irI64(builder, static_cast<int64_t>(debugClosureSlot))},
                    loc);
    }

    // node 的 AST 子节点（$IR/import 的 seg / bind、$IR/exp 的表达式子树）
    inline std::vector<const AST *> irAstChildren(const AST &node)
    {
        std::vector<const AST *> out;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    // 只含 token 的 $IR 节点的 token 文本
    inline std::u8string irTokenText(const AST &node, size_t index)
    {
        size_t seen = 0;
        for (const auto &sub : node.subNodes)
        {
            if (!std::holds_alternative<TokenStream::Token>(sub))
                continue;
            if (seen++ == index)
                return std::get<TokenStream::Token>(sub).data;
        }
        return u8"";
    }

    // 唯一一个 AST 子节点（$IR/exp 的表达式子树）；缺失 / 多于 1 个 → 抛 error。
    inline const AST &irSingleChild(const AST &node)
    {
        const std::vector<const AST *> children = irAstChildren(node);
        if (children.size() != 1)
            throw error(*node.filename, node.position,
                        "generateIR：" + irRuleName(node.rule) + " 必须恰有 1 个表达式子节点");
        return *children.front();
    }
} // namespace biuc

#endif // BIUC_MLIR_UTIL_HPP
