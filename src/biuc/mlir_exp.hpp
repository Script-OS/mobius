// commonExp 求值 lowering：表达式 AST → runtime 调用序列（docs/grammar/exp.md §9）
//
// 输入是 `$IR/exp` 节点携带的 `builtin/expression-stmt` 表达式子树（其 subId 即
// CommonExpId，运算符身份在文法层已完全确定，故**不再转成 $IR/exp_***，直接按
// CommonExpId 查表降级）。
//
// ---- 栈式求值：帧 = 操作数栈 ----
// 中间结果一律 push 进当前函数栈帧的临时槽、消费后 pop（docs/runtime/layout.md §2.5）：
//   * 帧容量在编译期按「语句内槽位峰值」规划（layout.md §2.2），槽号因此是编译期
//     常量（生成代码里是 i64 立即量），运行期只做边界校验（ops.h §8）；
//   * 必须落进帧而不是留在 MLIR SSA 值里：SSA 值不是 GC 根，`createGC*` 产生的中途
//     对象（builtin.Int 实例、成员读取结果、运算符结果）只被寄存器持有时会被一次显式
//     GCCollect 回收；写进帧槽后随「底部帧 → 帧链」（layout.md §2.4）可达。
//
// 单一不变量：irLowerExp(node) 进入时 stack.depth == d，返回时结果位于槽 d、
// stack.depth == d+1。峰值（irExpPeak）按同一规则推导，二者必须同步维护：
//   原子 1 / SubExp peak(inner) / Member peak(base) / 一元 peak(operand) /
//   二元与 Index max(peak(l), 1 + peak(r)) /
//   FuncType Σpeak(参数) + 1（参数类型元组）+ peak(返回) /
//   FuncCall·TypeSpec peak(callee) + Σpeak(实参) + 1（位置实参元组）(+1 命名元组)。
//
// ---- 逐节点状态（本轮覆盖矩阵；未覆盖者在编译期抛「表达式求值尚未实现」）----
//   已实现：Var / Int / Str / SubExp / Member / Index / Self / FuncType / FuncCall /
//           TypeSpec / Neg / LogicNot / BitNot / Mul…BitOr（10 个二元）/
//           LT LE GT GE EQ NEQ（经比较协议）/ Is / And / Xor / Or
//   留空（含理由）：Await（异步协议未定义）、Range（builtin.Range 未定义）；
//           另见辅助限制——多下标访问、TypeSpec 具名实参、And/Or 不做短路
//           （docs/grammar/exp.md §9.7）。
//
// 生成序列（`1 + 2 * 3`，peak = 3；运算符位置是常量，无符号名查找）：
//   %frame = biu_frame_enter(%ctx, 3)
//   push 槽0 ← biu_int_from_i64(%ctx, 1)
//   push 槽1 ← biu_int_from_i64(%ctx, 2)
//   push 槽2 ← biu_int_from_i64(%ctx, 3)
//   %r   = biu_call_op_at(%ctx, 4, read 槽1, read 槽2) → push 槽1, pop 槽2   ; 4 = Mul
//   %r2  = biu_call_op_at(%ctx, 7, read 槽0, read 槽1) → push 槽0, pop 槽1   ; 7 = Add
//   pop 槽0                                   ; 语句收尾：丢弃值并释放槽
//
// 调用类节点的序列（`f(1, y = 2)`）：
//   callee → 槽 d；实参按源码顺序求值累积；`biu_tuple_new` 装位置实参元组（占一槽、
//   立即入帧）；有具名实参时再 `biu_tuple_new(2k)` 装 (名字, 值) 对（再占一槽）；
//   `biu_invoke` / `biu_type_spec` 求值 → 覆写槽 d、其余出栈。

#ifndef BIUC_MLIR_EXP_HPP
#define BIUC_MLIR_EXP_HPP

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "control.hpp"
#include "enum.hpp"      // $IR/enum 形状（irIsEnumNode / irEnumNameOf / irEnumItemsOf）
#include "interface.hpp" // $IR/interface 形状（irIsInterfaceNode / irInterfaceNameOf / 成员访问器）
#include "decorator.hpp" // $IR/decorated 形状（irIsDecoratedNode / irDecoratorsOf / …）
#include "class.hpp"     // $IR/class 形状（irIsClassNode / irClassMembersOf / irClassPeak 用）
#include "loop.hpp"
#include "exception.hpp"      // $IR/loop 形状（irLoopBodyOf / irLoopCondOf / irLoopIterableOf）
#include "biu_rt/utf8.h" // 字符串字面量的严格 UTF-8 校验 / 编码
#include "exp.hpp"          // CommonExpId
#include "mlir_util.hpp"    // IrGenState / irCall / irI64 / irNull / irStringPtr
#include "biu_rt/op_enum.h" // 运算符编号契约（biu_op_pos / biu_op_index，与运行时共用）

#include "mlir/Dialect/SCF/IR/SCF.h" // `and` / `or` 的短路分支（scf.if）

namespace biuc
{
    // 求值栈的编译期状态：depth = 下一个空闲槽（0 起，运行期加 BIU_FRAME_VAR_BASE）。
    struct IrExpStack
    {
        size_t depth = 0;
    };

    // ---- 峰值：与降级同规则推导（帧容量 = BIU_FRAME_VAR_BASE + 语句峰值）----
    inline size_t irExpPeak(const AST &node);

    // ---- 逐节点 lowering（表驱动；契约见文件头不变量）----
    struct IrExpEntry;

    // keepRef = true → **不解 ref**（refExp 单参数形式的内层表达式求值，ref.md §4.2）。
    // 只有可能产出 ref 的节点形态允许走这条路，详见定义处。
    inline size_t irLowerExp(IrGenState &state, IrExpStack &stack, const AST &node,
                             bool keepRef = false);

    // 「保持 ref」求值（irLowerExp 的 keepRef 便捷包装，ref.md §4.2）。
    inline size_t irLowerExpKeepRef(IrGenState &state, IrExpStack &stack, const AST &node);

    // 表达式内部节点取子表达式（二元 2 个、一元/后缀/括号 1 个）
    inline const AST &irExpChild(const AST &node, size_t index)
    {
        const std::vector<const AST *> children = irAstChildren(node);
        if (index >= children.size())
            throw error(*node.filename, node.position,
                        "generateIR：表达式节点缺少操作数（" + irRuleName(node.rule) + "）");
        return *children[index];
    }

    // 原子 / 运算符的文本（标识符原子取 token 文本）
    inline std::u8string irExpText(const AST &node, size_t index)
    {
        const std::u8string text = irTokenText(node, index);
        if (text.empty())
            throw error(*node.filename, node.position, "generateIR：表达式节点缺少 token 文本");
        return text;
    }

    // 子树内全部 token 文本（深度优先、按出现顺序）：后缀运算符的载荷（成员名等）
    // 在解析引擎里是 subRule 的 SeqNode 结果——包在子 AST 内，而非节点的直接 token。
    inline void irCollectTokens(const AST &node, std::vector<std::u8string> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(std::get<TokenStream::Token>(sub).data);
            else if (std::holds_alternative<AST>(sub))
                irCollectTokens(std::get<AST>(sub), out);
        }
    }

    // 子树内最后一个 token 文本（`.Identifier` 的成员名等）
    inline std::u8string irLastToken(const AST &node)
    {
        std::vector<std::u8string> tokens;
        irCollectTokens(node, tokens);
        if (tokens.empty() || tokens.back().empty())
            throw error(*node.filename, node.position, "generateIR：表达式节点缺少 token 文本");
        return tokens.back();
    }

    inline void irCollectTokenNodes(const AST &node, std::vector<const TokenStream::Token *> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(&std::get<TokenStream::Token>(sub));
            else if (std::holds_alternative<AST>(sub))
                irCollectTokenNodes(std::get<AST>(sub), out);
        }
    }

    // 成员名 token 的位置/原文；语义高亮需要在真正的 `.Identifier` 位置记录 token，
    // 不能使用 Member 节点本身的 base 起点。
    inline const TokenStream::Token *irLastTokenNode(const AST &node)
    {
        std::vector<const TokenStream::Token *> tokens;
        irCollectTokenNodes(node, tokens);
        return tokens.empty() ? nullptr : tokens.back();
    }

    // ---- 括号后缀的列表载荷（FuncCall `(…)` / Index `[…]` / TypeSpec `{…}` / FuncType 参数表）----
    //
    // 解析引擎把列表规则的结果原样放进 SeqNode 结果里，形状（test/common_exp_test.cpp 锁定）：
    //   list = [首项, (',' 项)* 重复, ','? 尾逗号]        ← 空列表分支 = 零子节点
    //   重复单元 = SeqNode 结果 [token ',', 项]           ← 每个重复单元是重复节点的 1 个 AST 子节点
    // 项本身：plain 项 = 表达式 AST（rule = builtin/expression-stmt）；
    //         named 项 = SelectNode 的 named 分支结果 [Identifier token, '=' token, 表达式]
    //         （该包装节点的 rule 为空——表达式节点总有 rule，故「rule 空」即 named 包装）。
    // 注意：`irAstChildren` 只收 AST、跳过 token，故取项一律「取 AST 子节点」而非按 subNodes 下标。
    inline std::vector<const AST *> irListItems(const AST &list)
    {
        std::vector<const AST *> items;
        const std::vector<const AST *> parts = irAstChildren(list);
        if (parts.empty())
            return items; // 空列表分支
        items.push_back(parts[0]); // 首项
        if (parts.size() > 1)
            for (const AST *separator : irAstChildren(*parts[1])) // (',' 项)*
            {
                const std::vector<const AST *> payload = irAstChildren(*separator);
                if (payload.empty())
                    throw error(*separator->filename, separator->position, "generateIR：列表分隔符缺项");
                items.push_back(payload.back()); // 分隔符是 token，AST 子节点只有被分隔的项
            }
        return items; // 尾逗号（parts[2]）不是项，忽略
    }

    // 后缀节点的列表载荷：node.subNodes = {左操作数, 括号 SeqNode 结果}，取括号结果里的列表
    inline std::vector<const AST *> irSuffixListItems(const AST &node)
    {
        return irListItems(irExpChild(irExpChild(node, 1), 0));
    }

    inline bool irIsNamedItem(const AST &item)
    {
        return std::get<0>(item.rule).empty() && std::get<1>(item.rule).empty();
    }

    // named 项 = [Identifier, '=', 表达式]
    inline std::u8string irNamedItemName(const AST &item)
    {
        const std::u8string name = irTokenText(item, 0);
        if (name.empty())
            throw error(*item.filename, item.position, "generateIR：具名实参缺少参数名");
        return name;
    }

    inline const AST &irNamedItemValue(const AST &item)
    {
        const std::vector<const AST *> payload = irAstChildren(item);
        if (payload.empty())
            throw error(*item.filename, item.position, "generateIR：具名实参缺少取值表达式");
        return *payload.back(); // named 包装 = [Identifier token, '=' token, 表达式 AST]
    }

    // ---- 帧槽位访问（ops.h §8）----
    inline void irFramePush(IrGenState &state, size_t slot, mlir::Value value)
    {
        irCall(state, "biu_frame_push", /*hasResult=*/false,
               mlir::ValueRange{state.ctxArg, state.frame, irI64(state.builder, static_cast<int64_t>(slot)), value});
    }

    inline mlir::Value irFrameRead(IrGenState &state, size_t slot)
    {
        return irCall(state, "biu_frame_read", /*hasResult=*/true,
                      mlir::ValueRange{state.ctxArg, state.frame, irI64(state.builder, static_cast<int64_t>(slot))});
    }

    inline mlir::Value irFramePop(IrGenState &state, size_t slot)
    {
        return irCall(state, "biu_frame_pop", /*hasResult=*/true,
                      mlir::ValueRange{state.ctxArg, state.frame, irI64(state.builder, static_cast<int64_t>(slot))});
    }

    // ---- 表达式级异常检查（docs/grammar/exception.md §4）----
    // 当前异常目标：except 类型表达式可临时覆盖；否则最近 try dispatch / 函数异常出口。
    inline mlir::Block *irExceptionTarget(IrGenState &state)
    {
        if (state.exceptionTargetOverride != nullptr)
            return state.exceptionTargetOverride;
        if (!state.tryDispatch.empty())
            return state.tryDispatch.back();
        return state.exceptionExit;
    }

    // 在可能失败的运行期操作后检查 ctx->exception：pending → target，否则进入继续块。
    // 结果已落在帧槽时用 irGuardPending；需要把 SSA 结果带到继续块时用 irGuardValue
    //（继续块以块参数承结果，避免跨块使用前驱块定义的 SSA）。两者都不改变表达式槽
    // 的编译期 slot 编号，因此峰值/帧容量规划不受影响。
    inline void irGuardPending(IrGenState &state)
    {
        mlir::Block *target = irExceptionTarget(state);
        if (target == nullptr)
            throw std::runtime_error("generateIR：表达式异常检查缺少异常处理目标");
        mlir::Value pending = irCallTyped(state, "biu_exception_pending",
                                          mlir::IntegerType::get(&state.ctx, 1),
                                          mlir::ValueRange{state.ctxArg});
        mlir::Region *region = state.block->getParent();
        if (region == nullptr)
            throw std::runtime_error("generateIR：表达式异常检查需要 region");
        mlir::Block *cur = state.block;
        mlir::Block *cont = state.builder.createBlock(region);
        state.builder.setInsertionPointToEnd(cur);
        state.builder.create<mlir::cf::CondBranchOp>(state.loc, pending, target,
                                                      mlir::ValueRange{}, cont, mlir::ValueRange{});
        irSetBlock(state, cont);
    }

    inline mlir::Value irGuardValue(IrGenState &state, mlir::Value value)
    {
        mlir::Block *target = irExceptionTarget(state);
        if (target == nullptr)
            throw std::runtime_error("generateIR：表达式异常检查缺少异常处理目标");
        mlir::Value pending = irCallTyped(state, "biu_exception_pending",
                                          mlir::IntegerType::get(&state.ctx, 1),
                                          mlir::ValueRange{state.ctxArg});
        mlir::Region *region = state.block->getParent();
        if (region == nullptr)
            throw std::runtime_error("generateIR：表达式异常检查需要 region");
        mlir::Block *cur = state.block;
        mlir::Block *cont = state.builder.createBlock(region);
        mlir::BlockArgument arg = cont->addArgument(value.getType(), state.loc);
        state.builder.setInsertionPointToEnd(cur);
        state.builder.create<mlir::cf::CondBranchOp>(state.loc, pending, target,
                                                      mlir::ValueRange{}, cont,
                                                      mlir::ValueRange{value});
        irSetBlock(state, cont);
        return arg;
    }

    // 运算符符号量（ops.h §8）：位置是**编译期常量**（`biu_op_pos`，见 biu_rt/op_enum.h），
    // 故按位置直取（一次 runtime 索引 + 边界校验），生成代码里不再出现运算符名字符串。
    inline mlir::Value irOpSymbol(IrGenState &state, biu_op_pos enumPos)
    {
        return irCall(state, "biu_op_symbol_at", /*hasResult=*/true,
                      mlir::ValueRange{state.ctxArg, irI64(state.builder, static_cast<int64_t>(enumPos))});
    }

    // ---- 原子：Var / Int ----

    // 词法作用域解析失败 → 编译错误（docs/grammar/exp.md §9.8）。
    // 顺序固定为：当前帧 → 当前 closure → 逐层父 closure → builtin → 报错。
    [[noreturn]] inline void irUndefinedVar(const AST &node, const std::u8string &name)
    {
        throw error(*node.filename, node.position,
                    "未定义的标识符「" + std::string(reinterpret_cast<const char *>(name.data()), name.size()) +
                        "」：当前帧 / closure 链 / builtin 导出变量均未找到"
                        "（docs/grammar/exp.md §9.8）");
    }

    // 解析出某个 Closure 绑定所在的那一层 closure（读路径与赋值写路径共用）。
    //   起点：本函数**拥有自己的 closure 层**（有被内层函数捕获的变量）→ 从帧里取
    //        （biu_frame_closure）；否则当前作用域就是上层 = callee.__closure
    //        （**不可缓存**：import 会替换该槽）。
    //   hops = binding.depth —— `depth` 的语义就是「在**拥有 closure 的层**栈中的距离」：
    //   编译期只有拥有捕获变量的函数才压一层（scope.hpp 的 pushFunctionClosureScope），
    //   运行期定义点同样跳过没有 closure 的函数层（docs/grammar/def.md §5），两侧对齐，
    //   故这里**不做任何偏移修正**。
    inline mlir::Value irResolveClosure(IrGenState &state, const VarBinding &binding)
    {
        const bool hasOwn = state.hasOwnClosure;
        const size_t hops = binding.depth;
        mlir::Value closure;
        if (hasOwn)
        {
            closure = irCall(state, "biu_frame_closure", /*hasResult=*/true,
                             mlir::ValueRange{state.ctxArg, state.frame});
        }
        else
        {
            closure = irCall(state, "biu_callee_closure", /*hasResult=*/true,
                             mlir::ValueRange{state.ctxArg, state.calleeArg});
        }
        for (size_t i = 0; i < hops; ++i)
            closure = irCall(state, "biu_closure_parent", /*hasResult=*/true,
                             mlir::ValueRange{state.ctxArg, closure});
        return closure;
    }

    // Var：**编译期解析出位置，运行期按槽号 O(1) 直取**（docs/grammar/exp.md §9.8）。
    //   名字只用于编译期查表——生成代码里既无名字字符串、也无运行期名字比较：
    //   Frame   → biu_frame_var_value(frame, frameVarBase + index)（帧变量槽放 var_desc，
    //             该原语内部解出 value 并归一化 tag，docs/grammar/var.md §6）
    //   Closure → 从本函数 closure（或上层 = callee.__closure）走 depth 层，再取 index 槽
    //   Builtin → biu_builtin_var_at(index)（下标是 biu_builtin_var_index 常量）
    inline size_t irLowerVar(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        const std::u8string name = irExpText(node, 0);
        if (state.scope == nullptr)
            throw error(*node.filename, node.position,
                        "generateIR：变量求值缺少编译期作用域表（docs/grammar/exp.md §9.8）");
        const std::optional<VarBinding> binding = state.scope->resolve(name);
        if (!binding)
            irUndefinedVar(node, name);
        irRecordHighlight(state, node.position, name, binding->kind, irHighlightBindingModifiers(*binding));

        mlir::Value value;
        switch (binding->place)
        {
        case VarPlace::Frame:
            // 帧变量槽内是 var_desc（名 / 类型约束 / 值）；biu_frame_var_value 按槽直取并
            // 解出值。槽号 = frameVarBase（求值栈峰值）+ 函数级变量序数（编译期常量）。
            value = irCall(state, "biu_frame_var_value", /*hasResult=*/true,
                           mlir::ValueRange{state.ctxArg, state.frame,
                                            irI64(state.builder,
                                                  static_cast<int64_t>(state.frameVarBase + binding->index))});
            break;
        case VarPlace::Builtin:
            value = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                           mlir::ValueRange{state.ctxArg,
                                            irI64(state.builder, static_cast<int64_t>(binding->index))});
            break;
        case VarPlace::Closure:
        {
            const mlir::Value closure = irResolveClosure(state, *binding);
            value = irCall(state, "biu_closure_var_at", /*hasResult=*/true,
                           mlir::ValueRange{state.ctxArg, closure,
                                            irI64(state.builder, static_cast<int64_t>(binding->index))});
            break;
        }
        case VarPlace::TypeParam:
            if (binding->index >= state.typeParamValues.size())
                throw error(*node.filename, node.position,
                            "类型参数「" +
                                std::string(reinterpret_cast<const char *>(name.data()), name.size()) +
                                "」在当前生成上下文中不可用（占位符绑定只对外层声明点有效）");
            value = state.typeParamValues[binding->index];
            break;
        }
        irFramePush(state, slot, value);
        stack.depth = slot + 1;
        return slot;
    }

    // 字符串字面量：带引号原文 → 严格解码后的 UTF-8 字节串。
    // 词法层保证引号与转义字符集；这里负责转义语义、scalar 校验与最终 UTF-8 校验。
    inline std::string irDecodeStringLiteral(const AST &node, const std::u8string &text)
    {
        if (text.size() < 2 || (text.front() != u8'\'' && text.front() != u8'"') ||
            text.back() != text.front())
            throw error(*node.filename, node.position, "字符串字面量格式非法");
        auto hexValue = [](char8_t c) -> int {
            if (c >= u8'0' && c <= u8'9')
                return c - u8'0';
            if (c >= u8'a' && c <= u8'f')
                return c - u8'a' + 10;
            if (c >= u8'A' && c <= u8'F')
                return c - u8'A' + 10;
            return -1;
        };
        std::string out;
        const size_t last = text.size() - 1;
        for (size_t i = 1; i < last; ++i)
        {
            const char8_t c = text[i];
            if (c != u8'\\')
            {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (++i >= last)
                throw error(*node.filename, node.position, "字符串字面量转义缺少字符");
            const char8_t esc = text[i];
            switch (esc)
            {
            case u8'\\': out.push_back('\\'); continue;
            case u8'\'': out.push_back('\''); continue;
            case u8'"': out.push_back('"'); continue;
            case u8'a': out.push_back('\a'); continue;
            case u8'b': out.push_back('\b'); continue;
            case u8't': out.push_back('\t'); continue;
            case u8'n': out.push_back('\n'); continue;
            case u8'v': out.push_back('\v'); continue;
            case u8'f': out.push_back('\f'); continue;
            case u8'e': out.push_back('\x1b'); continue;
            case u8'r': out.push_back('\r'); continue;
            case u8'0': out.push_back('\0'); continue;
            case u8'x':
            case u8'u':
            case u8'U':
                break;
            default:
                throw error(*node.filename, node.position, "字符串字面量包含未知转义");
            }
            const size_t digits = (esc == u8'x') ? 2 : (esc == u8'u') ? 4 : 8;
            if (i + digits >= last)
                throw error(*node.filename, node.position, "字符串字面量转义位数不足");
            uint32_t value = 0;
            for (size_t k = 0; k < digits; ++k)
            {
                const int h = hexValue(text[i + 1 + k]);
                if (h < 0)
                    throw error(*node.filename, node.position, "字符串字面量转义含非十六进制字符");
                value = (value << 4) | (uint32_t)h;
            }
            i += digits;
            if (esc == u8'x')
            {
                out.push_back(static_cast<char>(value & 0xFFu));
                continue;
            }
            if (!biu_utf8_is_scalar(value))
                throw error(*node.filename, node.position, "字符串字面量包含非法 Unicode scalar");
            uint8_t buf[4];
            const size_t n = biu_utf8_encode(value, buf);
            if (n == 0)
                throw error(*node.filename, node.position, "字符串字面量包含非法 Unicode scalar");
            out.append(reinterpret_cast<const char *>(buf), n);
        }
        if (!biu_utf8_validate(reinterpret_cast<const uint8_t *>(out.data()), out.size()))
            throw error(*node.filename, node.position, "字符串字面量不是合法 UTF-8");
        return out;
    }

    // Str：字符串字面量 → builtin.Str（runtime/string.md）
    inline size_t irLowerStr(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        const std::string bytes = irDecodeStringLiteral(node, irExpText(node, 0));
        const std::u8string literal(reinterpret_cast<const char8_t *>(bytes.data()), bytes.size());
        mlir::Value data = irStringPtr(state.builder, state.block, literal);
        mlir::Value value = irCall(state, "biu_str_from_utf8", /*hasResult=*/true,
                                   mlir::ValueRange{state.ctxArg, data,
                                                    irI64(state.builder, static_cast<int64_t>(bytes.size()))});
        irFramePush(state, slot, value);
        stack.depth = slot + 1;
        return slot;
    }

    // Int：十进制字面量 → builtin.Int（runtime/bigint.md）
    //   剥 `_` 分隔符（词法层允许 1_000）→ 校验全为十进制数字（否则编译期报错）→
    //   能装进 i64 时走 biu_int_from_i64（常见字面量不付 GMP 代价），否则走
    //   biu_int_from_decimal（mpn_set_str，任意精度）。两条路径结果语义相同。
    // Float：十进制字面量 → builtin.Float（docs/grammar/exp.md §6.2）。
    // 去掉 '_' 后规范化 `1.` / `.5`；溢出 / 非法格式在编译期报错，下溢正常舍入。
    inline size_t irLowerFloat(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        const std::u8string text = irExpText(node, 0);
        std::string digits;
        digits.reserve(text.size());
        for (const char8_t ch : text)
            if (ch != u8'_')
                digits.push_back(static_cast<char>(ch));
        if (digits.empty())
            throw error(*node.filename, node.position, "浮点字面量缺少数字");
        if (digits.front() == '.')
            digits.insert(digits.begin(), '0');
        if (digits.back() == '.')
            digits.push_back('0');
        double value = 0.0;
        const char *begin = digits.data();
        const char *end = begin + digits.size();
        auto parsed = std::from_chars(begin, end, value, std::chars_format::general);
        bool ok = parsed.ec == std::errc{} && parsed.ptr == end;
        if (!ok && parsed.ec == std::errc::result_out_of_range)
        {
            // from_chars 对 overflow / underflow 都报 out_of_range；用 strtod 分类。
            errno = 0;
            char *tail = nullptr;
            value = std::strtod(digits.c_str(), &tail);
            ok = tail != nullptr && *tail == '\0';
        }
        if (!ok)
            throw error(*node.filename, node.position, "浮点字面量格式非法");
        if (!std::isfinite(value))
            throw error(*node.filename, node.position, "浮点字面量超出 binary64 范围");
        mlir::Value obj = irCall(state, "biu_float_from_double", /*hasResult=*/true,
                                 mlir::ValueRange{state.ctxArg, irF64(state.builder, value)});
        irFramePush(state, slot, obj);
        stack.depth = slot + 1;
        return slot;
    }

    // ListLiteral：先建 List{Any}，再从左到右求值并 push；列表对象常驻结果槽。
    inline size_t irLowerListLiteral(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        mlir::Value any = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                                 mlir::ValueRange{state.ctxArg,
                                                  irI64(state.builder, BIU_BUILTIN_ANY)});
        mlir::Value list = irCall(state, "biu_list_new", /*hasResult=*/true,
                                  mlir::ValueRange{state.ctxArg, any});
        irFramePush(state, slot, list);
        irGuardPending(state);
        stack.depth = slot + 1;
        for (const AST *item : irListItems(irExpChild(node, 0)))
        {
            const size_t elemSlot = irLowerExp(state, stack, *item);
            irCall(state, "biu_list_push", /*hasResult=*/true,
                   mlir::ValueRange{state.ctxArg, irFrameRead(state, slot),
                                    irFrameRead(state, elemSlot)});
            irFramePop(state, elemSlot);
            stack.depth = slot + 1;
            irGuardPending(state);
        }
        return slot;
    }

    // DictLiteral：先建 Dict{Any,Any}，每项求值 key → value → insert（重复 key 报错）。
    inline size_t irLowerDictLiteral(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        mlir::Value any = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                                 mlir::ValueRange{state.ctxArg,
                                                  irI64(state.builder, BIU_BUILTIN_ANY)});
        mlir::Value dict = irCall(state, "biu_dict_new", /*hasResult=*/true,
                                  mlir::ValueRange{state.ctxArg, any, any});
        irFramePush(state, slot, dict);
        irGuardPending(state);
        stack.depth = slot + 1;
        for (const AST *item : irListItems(irExpChild(node, 0)))
        {
            const AST &key = irExpChild(*item, 0);
            const AST &value = irExpChild(*item, 1);
            const size_t keySlot = irLowerExp(state, stack, key);
            const size_t valueSlot = irLowerExp(state, stack, value);
            irCall(state, "biu_dict_insert", /*hasResult=*/true,
                   mlir::ValueRange{state.ctxArg, irFrameRead(state, slot),
                                    irFrameRead(state, keySlot), irFrameRead(state, valueSlot)});
            irFramePop(state, valueSlot);
            irFramePop(state, keySlot);
            stack.depth = slot + 1;
            irGuardPending(state);
        }
        return slot;
    }

    // SetLiteral：先建 Set{Any}，再从左到右求值并 insert；重复元素由 insert 置错。
    inline size_t irLowerSetLiteral(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        mlir::Value any = irCall(state, "biu_builtin_var_at", /*hasResult=*/true,
                                 mlir::ValueRange{state.ctxArg,
                                                  irI64(state.builder, BIU_BUILTIN_ANY)});
        mlir::Value set = irCall(state, "biu_set_new", /*hasResult=*/true,
                                 mlir::ValueRange{state.ctxArg, any});
        irFramePush(state, slot, set);
        irGuardPending(state);
        stack.depth = slot + 1;
        for (const AST *item : irListItems(irExpChild(node, 0)))
        {
            const size_t elemSlot = irLowerExp(state, stack, *item);
            irCall(state, "biu_set_insert", /*hasResult=*/true,
                   mlir::ValueRange{state.ctxArg, irFrameRead(state, slot),
                                    irFrameRead(state, elemSlot)});
            irFramePop(state, elemSlot);
            stack.depth = slot + 1;
            irGuardPending(state);
        }
        return slot;
    }

    inline size_t irLowerInt(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        const std::u8string text = irExpText(node, 0);
        std::string digits;
        digits.reserve(text.size());
        for (const char8_t ch : text)
            if (ch != u8'_')
                digits.push_back(static_cast<char>(ch)); // 词法层允许 1_000 形式的分隔符
        if (digits.empty())
            throw error(*node.filename, node.position, "整数字面量缺少数字（docs/grammar/exp.md §9）");
        for (const char ch : digits)
            if (ch < '0' || ch > '9')
                throw error(*node.filename, node.position, "整数字面量格式非法（只接受十进制数字与 '_' 分隔符）");

        mlir::Value intObj;
        int64_t value = 0;
        const char *begin = digits.data();
        const char *end = begin + digits.size();
        auto parsed = std::from_chars(begin, end, value);
        if (parsed.ec == std::errc{} && parsed.ptr == end)
        {
            intObj = irCall(state, "biu_int_from_i64", /*hasResult=*/true,
                            mlir::ValueRange{state.ctxArg, irI64(state.builder, value)});
        }
        else
        {
            // 超出 i64（result_out_of_range）→ 任意精度构造：数字串作 module 级常量
            const std::u8string literal(digits.begin(), digits.end());
            mlir::Value digitsPtr = irStringPtr(state.builder, state.block, literal);
            intObj = irCall(state, "biu_int_from_decimal", /*hasResult=*/true,
                            mlir::ValueRange{state.ctxArg, digitsPtr,
                                             irI64(state.builder, static_cast<int64_t>(digits.size()))});
        }
        irFramePush(state, slot, intObj);
        stack.depth = slot + 1;
        return slot;
    }

    // ---- 层 0：括号（透传——结果仍落同一槽，无额外槽位）----
    inline size_t irLowerSubExp(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        return irLowerExp(state, stack, irExpChild(node, 0));
    }

    // 成员引用是否为调用目标（`base.name(...)` / `base.name{...}`）。首版不推导 receiver
    // 类型，按调用上下文区分 method/property（规格明确此规则）。
    inline bool irMemberIsCallTarget(const AST &node)
    {
        const AST *parent = node.parent;
        if (parent == nullptr || parent->rule != RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"})
            return false;
        return parent->subId == static_cast<size_t>(CommonExpId::FuncCall) ||
               parent->subId == static_cast<size_t>(CommonExpId::TypeSpec);
    }

    // ---- 层 1：成员访问（base 占槽 d，读取结果覆写 d）----
    // 只走 `biu_get`（**默认解 ref**，docs/grammar/ref.md §6）——成员读没有「保持 ref」
    // 变体：`biu_get` 的解 ref 不可撤销，且成员槽里不可能存在 ref（ops.h §10）。
    inline size_t irLowerMember(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = irLowerExp(state, stack, irExpChild(node, 0)); // depth = slot + 1
        // 成员名在 `.Identifier` 后缀的 SeqNode 结果里（子 AST 的最后一个 token）
        const AST &suffix = irExpChild(node, 1);
        const std::u8string name = irLastToken(suffix);
        if (const TokenStream::Token *memberToken = irLastTokenNode(suffix))
            irRecordHighlight(state, memberToken->position, memberToken->data,
                              irMemberIsCallTarget(node) ? HighlightTokenKind::Method
                                                         : HighlightTokenKind::Property);
        mlir::Value nameBytes = irBytesLiteral(state, name);
        mlir::Value base = irFrameRead(state, slot);
        mlir::Value value = irCall(state, "biu_get", /*hasResult=*/true,
                                   mlir::ValueRange{state.ctxArg, base, nameBytes});
        irFramePush(state, slot, value); // 覆写：base 槽复用为结果槽
        return slot;
    }

    // ---- 一元（Neg / LogicNot / BitNot）：操作数在 d，结果覆写 d；右操作数传 NULL ----
    inline size_t irLowerUnary(IrGenState &state, IrExpStack &stack, const AST &node, biu_op_index opIndex)
    {
        const size_t slot = irLowerExp(state, stack, irExpChild(node, 0)); // depth = slot + 1
        mlir::Value operand = irFrameRead(state, slot);
        mlir::Value result = irCall(state, "biu_call_op_at", /*hasResult=*/true,
                                    mlir::ValueRange{state.ctxArg,
                                                     irI64(state.builder, static_cast<int64_t>(opIndex)), operand,
                                                     irNull(state.builder)});
        irFramePush(state, slot, result);
        return slot;
    }

    // ---- 二元（含 Index 的双操作数形态）：左在 d、右在 d+1，结果落 d、pop d+1 ----
    // useCompare = true → 六个比较符，走比较协议（需先取符号量，语义见 §5.2）；
    // false → 直接按 opIndex 分派（biu_call_op_at，无符号量构造）。
    inline size_t irLowerBinaryOperands(IrGenState &state, IrExpStack &stack, const AST &node,
                                        biu_op_pos enumPos, biu_op_index opIndex, bool useCompare)
    {
        const size_t slot = irLowerExp(state, stack, irExpChild(node, 0)); // depth = slot + 1
        irLowerExp(state, stack, irExpChild(node, 1));                    // depth = slot + 2
        mlir::Value left = irFrameRead(state, slot);
        mlir::Value right = irFrameRead(state, slot + 1);
        mlir::Value result;
        if (useCompare)
        {
            mlir::Value op = irOpSymbol(state, enumPos);
            result = irCall(state, "biu_compare", /*hasResult=*/true,
                            mlir::ValueRange{state.ctxArg, op, left, right});
        }
        else
        {
            result = irCall(state, "biu_call_op_at", /*hasResult=*/true,
                            mlir::ValueRange{state.ctxArg,
                                             irI64(state.builder, static_cast<int64_t>(opIndex)), left, right});
        }
        irFramePush(state, slot, result);
        irFramePop(state, slot + 1); // 右操作数出栈（槽可复用）
        stack.depth = slot + 1;
        return slot;
    }

    // ---- 表项（CommonExpId → handler；新增/启用一个节点 = 表加一行）----
    using IrExpHandler = size_t (*)(IrGenState &state, IrExpStack &stack, const AST &node);

    struct IrExpEntry
    {
        CommonExpId id;
        const char *name;      // 运算符短名 / 节点名（错误消息与文档对照用）
        biu_op_pos enumPos;    // builtin.Operator 符号表位置（非运算符节点 = BIU_OP_POS_COUNT）
        biu_op_index opIndex;  // __op_table 索引（非可重载运算符 = BIU_OP_COUNT）
        IrExpHandler handler;
    };

    // 表在下方定义（handler 们需要它反查节点名）
    inline const IrExpEntry *irExpEntryOf(const AST &node);

    // ---- 留空节点：编译期报错（覆盖矩阵见文件头）----
    inline size_t irLowerUnsupported(IrGenState &, IrExpStack &, const AST &node)
    {
        const IrExpEntry *entry = irExpEntryOf(node);
        const std::string name = entry != nullptr ? entry->name : "?";
        throw error(*node.filename, node.position,
                    "表达式求值尚未实现：commonExp 节点 " + name + "（docs/grammar/exp.md §9 覆盖矩阵）");
    }

    // ---- Index：对象 + 单个下标（下标列表是子规则的 SeqNode 结果，需逐层取载荷）----
    // 语法层允许 `a[i, j, ...]`（至少 1 项，docs/grammar/exp.md 层 1），但多下标访问的
    // 语义尚未定义（一次 Index 运算符只有 2 个操作数）→ 本轮只支持单下标，多项报错留空。
    inline const AST &irIndexSubscript(const AST &node)
    {
        const std::vector<const AST *> items = irSuffixListItems(node); // `[` 列表 `]`
        if (items.empty())
            throw error(*node.filename, node.position, "generateIR：Index 缺少下标表达式");
        if (items.size() > 1)
            throw error(*node.filename, node.position,
                        "多下标访问尚未实现（一次 Index 只接受 1 个下标，docs/grammar/exp.md §9.7）");
        return *items[0];
    }

    // keepRef = true 用于赋值目标 / ref(...) 内层：保留 Index 返回的 ref；
    // 普通读取则按「默认解 ref」纪律调用 biu_ref_resolve（非 ref 原样返回，兼容旧 Index）。
    inline size_t irLowerIndexImpl(IrGenState &state, IrExpStack &stack, const AST &node,
                                   bool keepRef)
    {
        // 形态检查**先于**子节点降级：多下标是「留空项」而不是「未定义标识符」，
        // 先把下标表取出来校验，错误优先级与检查前移前一致（docs/grammar/exp.md §9.7）。
        const AST &subscript = irIndexSubscript(node);
        const size_t slot = irLowerExp(state, stack, irExpChild(node, 0)); // 对象 → 槽 d
        irLowerExp(state, stack, subscript);                              // 下标 → 槽 d+1
        mlir::Value obj = irFrameRead(state, slot);
        mlir::Value index = irFrameRead(state, slot + 1);
        mlir::Value result = irCall(state, keepRef ? "biu_call_op_at_keep_ref" : "biu_call_op_at",
                                    /*hasResult=*/true,
                                    mlir::ValueRange{state.ctxArg,
                                     irI64(state.builder, static_cast<int64_t>(BIU_OP_IDX_INDEX)), obj, index});
        if (!keepRef)
            result = irCall(state, "biu_ref_resolve", /*hasResult=*/true,
                            mlir::ValueRange{state.ctxArg, result});
        irFramePush(state, slot, result);
        irFramePop(state, slot + 1);
        stack.depth = slot + 1;
        return slot;
    }

    inline size_t irLowerIndex(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        return irLowerIndexImpl(state, stack, node, /*keepRef=*/false);
    }

    // ---- 求值栈辅助：元组装配与批量出栈（ops.h §9）----
    // 元组新建后**立即**存进帧槽（`biu_frame_push`）——之后创建的名字 bytes / 嵌套调用
    // 即使分配，元组仍经帧可达（中间结果必须落进帧，docs/runtime/layout.md §2.5）。
    inline mlir::Value irTupleNewAt(IrGenState &state, size_t slot, size_t size)
    {
        mlir::Value tuple = irCall(state, "biu_tuple_new", /*hasResult=*/true,
                                   mlir::ValueRange{state.ctxArg,
                                                    irI64(state.builder, static_cast<int64_t>(size))});
        irFramePush(state, slot, tuple);
        return tuple;
    }

    inline void irTupleSetFromSlot(IrGenState &state, mlir::Value tuple, size_t index, size_t slot)
    {
        irCall(state, "biu_tuple_set", /*hasResult=*/false,
               mlir::ValueRange{state.ctxArg, tuple,
                                irI64(state.builder, static_cast<int64_t>(index)),
                                irFrameRead(state, slot)});
    }

    // 出栈区间 [from, depth)：读并清槽（引用交 GC、槽可复用）
    inline void irPopRange(IrGenState &state, size_t from, size_t depth)
    {
        for (size_t slot = from; slot < depth; ++slot)
            irFramePop(state, slot);
    }

    // =========================================================================
    // 层 0/1/10/11 的构造与协议类节点（docs/grammar/exp.md §9.3）
    // =========================================================================

    // ---- Self（关键字原子）：方法体求值按当前函数对象的 Self 上下文解析；其余生成
    // 上下文继续产生无名 type_var（type_sys.md §8.1）----
    inline size_t irLowerSelf(IrGenState &state, IrExpStack &stack, const AST &)
    {
        const size_t slot = stack.depth;
        mlir::Value selfVar = state.resolveSelfExpr
                                  ? irCall(state, "biu_self_type_value", /*hasResult=*/true,
                                           mlir::ValueRange{state.ctxArg, state.calleeArg})
                                  : irCall(state, "biu_self_type_var", /*hasResult=*/true,
                                           mlir::ValueRange{state.ctxArg});
        irFramePush(state, slot, selfVar);
        stack.depth = slot + 1;
        return slot;
    }

    // ---- self（小写关键字原子）：读取当前用户 def 函数对象自己的 self 槽 ----
    // 只允许出现在用户 def 函数体内；模块初始化 / 类预填充 / 默认值 thunk 等生成上下文
    // 的 inDefBody 为 false，必须在编译期拒绝（避免把 module 对象的 body[0] 误读为 self）。
    inline size_t irLowerSelfReceiver(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        if (!state.inDefBody)
            throw error(*node.filename, node.position,
                        "generateIR：self 只能在 def 函数体内使用（docs/grammar/exp.md §4）");
        const size_t slot = stack.depth;
        mlir::Value receiver = irCall(state, "biu_callee_self", /*hasResult=*/true,
                                      mlir::ValueRange{state.ctxArg, state.calleeArg});
        irFramePush(state, slot, receiver);
        stack.depth = slot + 1;
        return slot;
    }

    // ---- FuncType（`{ 参数… -> 返回 }`）：无实现的函数描述对象 ----
    // 形状：subNodes = ['{', 参数列表, '->', 返回表达式, '}']（tokens 不计入 AST 子节点，
    // 故 irExpChild(0) = 参数列表、irExpChild(1) = 返回表达式）。
    // 栈：参数逐个求值（累积）→ 参数类型元组占一槽 → 返回类型占一槽 → 构造并覆写 d。
    inline size_t irLowerFuncType(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        const std::vector<const AST *> params = irListItems(irExpChild(node, 0));
        std::vector<size_t> paramSlots;
        paramSlots.reserve(params.size());
        for (const AST *param : params)
            paramSlots.push_back(irLowerExp(state, stack, *param)); // 栈上累积
        const size_t tupleSlot = stack.depth;
        mlir::Value paramTuple = irTupleNewAt(state, tupleSlot, paramSlots.size());
        for (size_t i = 0; i < paramSlots.size(); ++i)
            irTupleSetFromSlot(state, paramTuple, i, paramSlots[i]);
        stack.depth = tupleSlot + 1;
        const size_t retSlot = irLowerExp(state, stack, irExpChild(node, 1));
        mlir::Value funcType = irCall(state, "biu_func_type_new", /*hasResult=*/true,
                                      mlir::ValueRange{state.ctxArg, irFrameRead(state, tupleSlot),
                                                       irFrameRead(state, retSlot)});
        const size_t depth = stack.depth;
        irFramePush(state, slot, funcType); // 覆写操作数起点 = 结果槽
        irPopRange(state, slot + 1, depth);
        stack.depth = slot + 1;
        return slot;
    }

    // ---- FuncCall / TypeSpec：callee + 实参元组（位置 / 具名）→ 调用或特化 ----
    // 栈布局（相对 d）：callee 于 d；全部实参按**源码顺序**求值并累积；位置实参元组占
    // 一槽；有具名实参时命名元组（成对 名字/值）再占一槽；结果覆写 d、其余全部出栈。
    inline size_t irLowerCallLike(IrGenState &state, IrExpStack &stack, const AST &node,
                                  const char *entry, const char *what, bool allowNamed,
                                  bool takesKwargs)
    {
        const size_t slot = stack.depth;
        const std::vector<const AST *> items = irSuffixListItems(node);
        // 形态检查**先于**子节点降级（含 callee）：具名类型实参是「留空项」而不是
        // 「未定义标识符」——错误优先级与检查前移前一致（docs/grammar/exp.md §9.7）。
        if (!allowNamed)
            for (const AST *item : items)
                if (irIsNamedItem(*item))
                    throw error(*item->filename, item->position,
                                "具名类型实参尚未实现（biu_type_spec 无 kwargs 入口，docs/grammar/exp.md §9.7）");

        irLowerExp(state, stack, irExpChild(node, 0)); // callee → 槽 d

        std::vector<size_t> positionalSlots;
        std::vector<std::pair<std::u8string, size_t>> namedSlots;
        for (const AST *item : items)
        {
            if (irIsNamedItem(*item))
                namedSlots.emplace_back(irNamedItemName(*item), irLowerExp(state, stack, irNamedItemValue(*item)));
            else
                positionalSlots.push_back(irLowerExp(state, stack, *item));
        }

        const size_t argsSlot = stack.depth;
        mlir::Value args = irTupleNewAt(state, argsSlot, positionalSlots.size());
        for (size_t i = 0; i < positionalSlots.size(); ++i)
            irTupleSetFromSlot(state, args, i, positionalSlots[i]);
        stack.depth = argsSlot + 1;

        mlir::Value kwargs;
        if (!namedSlots.empty())
        {
            const size_t kwargsSlot = stack.depth;
            mlir::Value tuple = irTupleNewAt(state, kwargsSlot, namedSlots.size() * 2);
            for (size_t i = 0; i < namedSlots.size(); ++i)
            {
                // 名字载体：biu_bytes_new（pin=false，写进元组后随元组可达）
                mlir::Value nameBytes = irBytesLiteral(state, namedSlots[i].first);
                irCall(state, "biu_tuple_set", /*hasResult=*/false,
                       mlir::ValueRange{state.ctxArg, tuple,
                                        irI64(state.builder, static_cast<int64_t>(i * 2)), nameBytes});
                irTupleSetFromSlot(state, tuple, i * 2 + 1, namedSlots[i].second);
            }
            stack.depth = kwargsSlot + 1;
            kwargs = irFrameRead(state, kwargsSlot);
        }

        const size_t depth = stack.depth;
        mlir::Value callee = irFrameRead(state, slot);
        mlir::Value argsValue = irFrameRead(state, argsSlot);
        // biu_invoke / biu_call / biu_new 带命名实参槽；biu_type_spec 只有 (ctx, callee, args)
        mlir::Value result = takesKwargs
                                 ? irCall(state, entry, /*hasResult=*/true,
                                          mlir::ValueRange{state.ctxArg, callee, argsValue,
                                                           kwargs ? kwargs : irNull(state.builder)})
                                 : irCall(state, entry, /*hasResult=*/true,
                                          mlir::ValueRange{state.ctxArg, callee, argsValue});
        if (!result)
            throw error(*node.filename, node.position,
                        std::string("generateIR：调用降级缺少结果（") + what + "）");
        irFramePush(state, slot, result);
        irPopRange(state, slot + 1, depth);
        stack.depth = slot + 1;
        return slot;
    }

    // ---- super(...)：编译器特殊函数（docs/grammar/class.md §7.1）----
    // 判据：callee 是**裸 Var 原子**且文本为 "super"，且该名在编译期作用域里**未定义**
    // （未定义 = 本来会走 irUndefinedVar；用户用同名变量遮蔽时回到普通调用路径）。
    inline bool irIsSuperCall(IrGenState &state, const AST &node)
    {
        const AST *callee = &irExpChild(node, 0);
        if (callee->subId != static_cast<size_t>(CommonExpId::Var))
            return false;
        if (irExpText(*callee, 0) != u8"super")
            return false;
        if (state.scope == nullptr)
            return false;
        return !state.scope->resolve(u8"super").has_value();
    }

    // super(type, *initArgs) → biu_super(ctx, calleeArg, type, 位置实参元组)
    //   calleeArg = **正在执行的函数对象**（BIU_FN 的 callee 参数）——self 由此取得，
    //   不需要任何新的捕获状态；模块级 / 类方法 / 嵌套函数里 self 为空 → 运行期置错。
    inline size_t irLowerSuperCall(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        const std::vector<const AST *> items = irSuffixListItems(node);
        std::vector<const AST *> positional;
        positional.reserve(items.size());
        for (const AST *item : items)
        {
            if (irIsNamedItem(*item))
                throw error(*item->filename, item->position,
                            "super 不接受命名实参（docs/grammar/class.md §7.1）");
            positional.push_back(item);
        }
        if (positional.empty())
            throw error(*node.filename, node.position,
                        "super 至少需要一个类型实参：super(type, ...)（docs/grammar/class.md §7.1）");

        irLowerExp(state, stack, *positional[0]); // 目标类型 → 槽 d
        std::vector<size_t> argSlots;
        for (size_t i = 1; i < positional.size(); ++i)
            argSlots.push_back(irLowerExp(state, stack, *positional[i]));

        const size_t argsSlot = stack.depth;
        mlir::Value args = irTupleNewAt(state, argsSlot, argSlots.size());
        for (size_t i = 0; i < argSlots.size(); ++i)
            irTupleSetFromSlot(state, args, i, argSlots[i]);
        stack.depth = argsSlot + 1;

        const size_t depth = stack.depth;
        mlir::Value result = irCall(state, "biu_super", /*hasResult=*/true,
                                    mlir::ValueRange{state.ctxArg, state.calleeArg,
                                                     irFrameRead(state, slot),
                                                     irFrameRead(state, argsSlot)});
        if (!result)
            throw error(*node.filename, node.position, "generateIR：super 降级缺少结果");
        irFramePush(state, slot, result);
        irPopRange(state, slot + 1, depth);
        stack.depth = slot + 1;
        return slot;
    }

    // keepRef = true → `biu_invoke_keep_ref`（不解 ref）；false → `biu_invoke`（默认解 ref）。
    inline size_t irLowerFuncCallImpl(IrGenState &state, IrExpStack &stack, const AST &node, bool keepRef)
    {
        // super(...) 是编译器特殊函数：不查变量、不构造 callee 值，直降 biu_super。
        // 其返回值不是 ref，keepRef 变体（refExp 内层）同款降级。
        if (irIsSuperCall(state, node))
            return irLowerSuperCall(state, stack, node);
        return irLowerCallLike(state, stack, node, keepRef ? "biu_invoke_keep_ref" : "biu_invoke",
                               "FuncCall", /*allowNamed=*/true, /*takesKwargs=*/true);
    }

    inline size_t irLowerFuncCall(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        return irLowerFuncCallImpl(state, stack, node, /*keepRef=*/false);
    }

    // ---- Ref（refExp 组件节点，docs/grammar/ref.md §4.1）----
    // 规整后 subNodes = [getter, setter?]（标点与可选组包装已剥掉，见 ref.hpp）。
    //   2 参数：getter → 槽 d、setter → 槽 d+1、`biu_ref_new` 覆写 d、pop d+1。
    //   1 参数：内层表达式按「**保持 ref**」求值 → 槽 d，再经 `biu_ref_check` 校验
    //           结果确实是 biu_ref（否则运行期置错）→ 覆写 d。
    inline size_t irLowerRef(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const size_t slot = stack.depth;
        if (node.subNodes.size() == 2)
        {
            irLowerExp(state, stack, irExpChild(node, 0)); // getter → 槽 d
            irLowerExp(state, stack, irExpChild(node, 1)); // setter → 槽 d+1
            mlir::Value ref = irCall(state, "biu_ref_new", /*hasResult=*/true,
                                     mlir::ValueRange{state.ctxArg, irFrameRead(state, slot),
                                                      irFrameRead(state, slot + 1)});
            irFramePush(state, slot, ref); // 覆写：getter 槽复用为结果槽
            irFramePop(state, slot + 1);
            stack.depth = slot + 1;
            return slot;
        }
        if (node.subNodes.size() == 1)
        {
            irLowerExpKeepRef(state, stack, irExpChild(node, 0)); // 裸 ref → 槽 d
            mlir::Value checked = irCall(state, "biu_ref_check", /*hasResult=*/true,
                                        mlir::ValueRange{state.ctxArg, irFrameRead(state, slot)});
            irFramePush(state, slot, checked);
            return slot;
        }
        throw error(*node.filename, node.position,
                    "refExp 必须有 1 或 2 个参数（docs/grammar/ref.md §1）");
    }

    inline size_t irLowerTypeSpec(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        return irLowerCallLike(state, stack, node, "biu_type_spec", "TypeSpec",
                              /*allowNamed=*/false, /*takesKwargs=*/false);
    }

    // ---- Is / Xor：左右操作数都求值 → 布尔原语（ops.h §9）→ True/False 符号量 ----
    inline size_t irLowerBoolBinary(IrGenState &state, IrExpStack &stack, const AST &node, const char *entry)
    {
        const size_t slot = irLowerExp(state, stack, irExpChild(node, 0)); // 左 → 槽 d
        irLowerExp(state, stack, irExpChild(node, 1));                     // 右 → 槽 d+1
        mlir::Value left = irFrameRead(state, slot);
        mlir::Value right = irFrameRead(state, slot + 1);
        mlir::Value result = irCall(state, entry, /*hasResult=*/true,
                                    mlir::ValueRange{state.ctxArg, left, right});
        irFramePush(state, slot, result);
        irFramePop(state, slot + 1);
        stack.depth = slot + 1;
        return slot;
    }

    // ---- And / Or：**短路**——右操作数只在需要时求值 ----
    //
    // 生成序列（相对 d）：
    //   slot  ← 求值左操作数                     ; depth = slot + 1
    //   lval  = biu_frame_read(slot)
    //   cond  = biu_bool_test(ctx, lval)         ; i1（严格真值化：非 Bool → 置错 + false）
    //   cond  = guardValue(cond)                 ; 失败立即转异常目标
    //   cond_br cond → [右分支 | 短路分支]
    //             and：cond 真 → 求值右并归一化后写回 slot；cond 假 → 短路（slot 保持 lval）
    //             or ：cond 真 → 短路（slot 保持 lval）；cond 假 → 求值右并归一化后写回 slot
    //   两个分支汇合到 join；join 里 pop slot+1；depth = slot + 1
    //
    // 峰值与二元同形（max(peak(l), 1 + peak(r))）：右操作数在右分支仍从槽 slot+1 起算，
    // 两个分支共用同一帧。短路未走右分支时 slot+1 是本语句范围内未使用的临时槽，
    // 无条件清一次无害。这里用显式 CFG 而非 scf.if：表达式失败检查需要从右分支
    // 直接跳到函数级异常目标，scf.if 的单块区域不允许这种跨区域跳转。
    inline size_t irLowerShortCircuit(IrGenState &state, IrExpStack &stack, const AST &node, bool isAnd)
    {
        const size_t slot = irLowerExp(state, stack, irExpChild(node, 0)); // 左 → 槽 d
        mlir::Value left = irFrameRead(state, slot);

        mlir::MLIRContext *mlirCtx = state.builder.getContext();
        const mlir::Location loc = state.loc; // 短路分支与所在表达式同一源码位置
        mlir::Value cond = irCallTyped(state, "biu_bool_test",
                                       mlir::IntegerType::get(mlirCtx, 1),
                                       mlir::ValueRange{state.ctxArg, left});
        cond = irGuardValue(state, cond);

        mlir::Region *region = state.block->getParent();
        if (region == nullptr)
            throw error(*node.filename, node.position, "generateIR：短路表达式需要 region");
        mlir::Block *condBlock = state.block;
        mlir::Block *shortBlock = state.builder.createBlock(region);
        mlir::Block *rightBlock = state.builder.createBlock(region);
        mlir::Block *joinBlock = state.builder.createBlock(region);
        state.builder.setInsertionPointToEnd(condBlock);
        if (isAnd)
            state.builder.create<mlir::cf::CondBranchOp>(loc, cond, rightBlock, mlir::ValueRange{},
                                                         shortBlock, mlir::ValueRange{});
        else
            state.builder.create<mlir::cf::CondBranchOp>(loc, cond, shortBlock, mlir::ValueRange{},
                                                         rightBlock, mlir::ValueRange{});

        // 短路分支：结果就是槽里已有的左操作数（Bool 符号量），无需再写。
        irSetBlock(state, shortBlock);
        state.builder.create<mlir::cf::BranchOp>(loc, joinBlock);

        // 右分支：求值右操作数、归一化并写回结果槽。右操作数及归一化失败都立即转异常目标。
        irSetBlock(state, rightBlock);
        stack.depth = slot + 1;
        const size_t rslot = irLowerExp(state, stack, irExpChild(node, 1));
        mlir::Value normalized = irCall(state, "biu_bool_normalize", /*hasResult=*/true,
                                        mlir::ValueRange{state.ctxArg, irFrameRead(state, rslot)});
        normalized = irGuardValue(state, normalized);
        irFramePush(state, slot, normalized);
        stack.depth = slot + 1;
        state.builder.create<mlir::cf::BranchOp>(loc, joinBlock);

        irSetBlock(state, joinBlock);
        irFramePop(state, slot + 1);
        stack.depth = slot + 1;
        return slot;
    }

    // ---- 表（CommonExpId → handler；表项类型见上）----
    // 顺序与 CommonExpId 枚举一致，便于逐行对照 exp.hpp。运算符节点的 enumPos 是
    // builtin.Operator 符号表位置（`biu_op_pos`）、opIndex 是 __op_table 索引
    // （`biu_op_index`）——两者都是**编译期常量**，且都由 biu_rt/op_enum.h 定义
    // （与运行时共用同一份编号，docs/grammar/exp.md §9.4），生成代码据此直取符号量 /
    // 直接分派，不做任何名字查找。非运算符节点用哨兵：enumPos = BIU_OP_POS_COUNT、
    // opIndex = BIU_OP_COUNT（越界值，语义即「本节点没有运算符」）；六个比较符不占
    // __op_table 索引（opIndex = BIU_OP_COUNT），走 biu_compare。
    inline const std::array<IrExpEntry, 41> irExpTable = {{
        {CommonExpId::Var, "Var", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerVar},
        {CommonExpId::Int, "Int", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerInt},
        {CommonExpId::Float, "Float", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerFloat},
        {CommonExpId::ListLiteral, "ListLiteral", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerListLiteral},
        {CommonExpId::DictLiteral, "DictLiteral", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerDictLiteral},
        {CommonExpId::SetLiteral, "SetLiteral", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerSetLiteral},
        {CommonExpId::Str, "Str", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerStr},
        {CommonExpId::Self, "Self", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerSelf},
        {CommonExpId::SubExp, "SubExp", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerSubExp},
        {CommonExpId::FuncType, "FuncType", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerFuncType},
        {CommonExpId::Member, "Member", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerMember},
        {CommonExpId::FuncCall, "FuncCall", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerFuncCall},
        {CommonExpId::Index, "Index", BIU_OP_POS_INDEX, BIU_OP_IDX_INDEX, &irLowerIndex},
        {CommonExpId::TypeSpec, "TypeSpec", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerTypeSpec},
        {CommonExpId::Neg, "Neg", BIU_OP_POS_NEG, BIU_OP_IDX_NEG,
         [](IrGenState &s, IrExpStack &t, const AST &n) { return irLowerUnary(s, t, n, BIU_OP_IDX_NEG); }},
        {CommonExpId::LogicNot, "LogicNot", BIU_OP_POS_LOGIC_NOT, BIU_OP_IDX_LOGIC_NOT,
         [](IrGenState &s, IrExpStack &t, const AST &n) { return irLowerUnary(s, t, n, BIU_OP_IDX_LOGIC_NOT); }},
        {CommonExpId::BitNot, "BitNot", BIU_OP_POS_BIT_NOT, BIU_OP_IDX_BIT_NOT,
         [](IrGenState &s, IrExpStack &t, const AST &n) { return irLowerUnary(s, t, n, BIU_OP_IDX_BIT_NOT); }},
        {CommonExpId::Mul, "Mul", BIU_OP_POS_MUL, BIU_OP_IDX_MUL,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_MUL, BIU_OP_IDX_MUL, /*useCompare=*/false);
         }},
        {CommonExpId::Div, "Div", BIU_OP_POS_DIV, BIU_OP_IDX_DIV,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_DIV, BIU_OP_IDX_DIV, /*useCompare=*/false);
         }},
        {CommonExpId::Mod, "Mod", BIU_OP_POS_MOD, BIU_OP_IDX_MOD,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_MOD, BIU_OP_IDX_MOD, /*useCompare=*/false);
         }},
        {CommonExpId::Add, "Add", BIU_OP_POS_ADD, BIU_OP_IDX_ADD,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_ADD, BIU_OP_IDX_ADD, /*useCompare=*/false);
         }},
        {CommonExpId::Sub, "Sub", BIU_OP_POS_SUB, BIU_OP_IDX_SUB,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_SUB, BIU_OP_IDX_SUB, /*useCompare=*/false);
         }},
        {CommonExpId::ShiftLeft, "ShiftLeft", BIU_OP_POS_SHIFT_LEFT, BIU_OP_IDX_SHIFT_LEFT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_SHIFT_LEFT, BIU_OP_IDX_SHIFT_LEFT,
                                          /*useCompare=*/false);
         }},
        {CommonExpId::ShiftRight, "ShiftRight", BIU_OP_POS_SHIFT_RIGHT, BIU_OP_IDX_SHIFT_RIGHT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_SHIFT_RIGHT, BIU_OP_IDX_SHIFT_RIGHT,
                                          /*useCompare=*/false);
         }},
        {CommonExpId::BitAnd, "BitAnd", BIU_OP_POS_BIT_AND, BIU_OP_IDX_BIT_AND,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_BIT_AND, BIU_OP_IDX_BIT_AND, /*useCompare=*/false);
         }},
        {CommonExpId::BitXor, "BitXor", BIU_OP_POS_BIT_XOR, BIU_OP_IDX_BIT_XOR,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_BIT_XOR, BIU_OP_IDX_BIT_XOR, /*useCompare=*/false);
         }},
        {CommonExpId::BitOr, "BitOr", BIU_OP_POS_BIT_OR, BIU_OP_IDX_BIT_OR,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_BIT_OR, BIU_OP_IDX_BIT_OR, /*useCompare=*/false);
         }},
        // 六个比较符统一经比较协议（ops.h §6：Compare 分派 → 符号 → True/False）
        {CommonExpId::LT, "LT", BIU_OP_POS_LT, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_LT, BIU_OP_COUNT, /*useCompare=*/true);
         }},
        {CommonExpId::LE, "LE", BIU_OP_POS_LE, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_LE, BIU_OP_COUNT, /*useCompare=*/true);
         }},
        {CommonExpId::GT, "GT", BIU_OP_POS_GT, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_GT, BIU_OP_COUNT, /*useCompare=*/true);
         }},
        {CommonExpId::GE, "GE", BIU_OP_POS_GE, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_GE, BIU_OP_COUNT, /*useCompare=*/true);
         }},
        {CommonExpId::EQ, "EQ", BIU_OP_POS_EQ, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_EQ, BIU_OP_COUNT, /*useCompare=*/true);
         }},
        {CommonExpId::NEQ, "NEQ", BIU_OP_POS_NEQ, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBinaryOperands(s, t, n, BIU_OP_POS_NEQ, BIU_OP_COUNT, /*useCompare=*/true);
         }},
        {CommonExpId::Is, "Is", BIU_OP_POS_COUNT, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBoolBinary(s, t, n, "biu_bool_is_type");
         }},
        {CommonExpId::And, "And", BIU_OP_POS_COUNT, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) { return irLowerShortCircuit(s, t, n, /*isAnd=*/true); }},
        {CommonExpId::Xor, "Xor", BIU_OP_POS_COUNT, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) {
             return irLowerBoolBinary(s, t, n, "biu_bool_xor");
         }},
        {CommonExpId::Or, "Or", BIU_OP_POS_COUNT, BIU_OP_COUNT,
         [](IrGenState &s, IrExpStack &t, const AST &n) { return irLowerShortCircuit(s, t, n, /*isAnd=*/false); }},
        // 层 12/13：Await（异步协议未定义）/ Range（builtin.Range 未定义）
        {CommonExpId::Await, "Await", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerUnsupported},
        {CommonExpId::Range, "Range", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerUnsupported},
        // refExp 组件节点（docs/grammar/ref.md）：不在 commonExp 的 wordMap / opTable 里，
        // 由 ref.hpp 的 normalizeRefExp 打上 subId 后进入本表。
        {CommonExpId::Ref, "Ref", BIU_OP_POS_COUNT, BIU_OP_COUNT, &irLowerRef},
        // 小写 self：读取用户 def 函数对象的 self 槽（独立于大写 Self 的类型占位符）。
        {CommonExpId::SelfReceiver, "SelfReceiver", BIU_OP_POS_COUNT, BIU_OP_COUNT,
         &irLowerSelfReceiver},
    }};

    inline const IrExpEntry *irExpEntryOf(const AST &node)
    {
        const auto id = static_cast<CommonExpId>(node.subId);
        for (const auto &entry : irExpTable)
            if (entry.id == id)
                return &entry;
        return nullptr;
    }

    inline size_t irLowerExp(IrGenState &state, IrExpStack &stack, const AST &node, bool keepRef)
    {
        if (node.rule != RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"})
            throw error(*node.filename, node.position,
                        "generateIR：表达式节点的规则集必须为 builtin/expression-stmt（实为 " +
                            irRuleName(node.rule) + "）");
        const IrExpEntry *entry = irExpEntryOf(node);
        if (entry == nullptr)
            throw error(*node.filename, node.position,
                        "generateIR：未知的 commonExp 节点 subId=" + std::to_string(node.subId));
        // 「当前生成位置」随节点收窄（docs/compile.md §11）：handler 里所有语义调用都经
        // irCall/irCallTyped 的 state 重载取 state.loc，故一处设置覆盖全部 41 个节点。
        // 节点缺位置（手构 AST）时保留外层位置，不把 :0:0 传给 MLIR。
        const mlir::Location saved = state.loc;
        const mlir::Location nodeLoc = state.nodeLoc(node);
        if (!mlir::isa<mlir::UnknownLoc>(nodeLoc))
            state.loc = nodeLoc;
        const auto id = static_cast<CommonExpId>(node.subId);
        size_t slot;
        if (keepRef)
        {
            // 「保持 ref」求值（docs/grammar/ref.md §4.2）：只接受**可能产出 ref** 的形态。
            //   SubExp   → 递归（括号透传）
            //   Var      → 槽原语本就返回裸值，无需额外动作
            //   Ref      → 本身就是 ref
            //   FuncCall → biu_invoke_keep_ref
            //   Member   → 构造成员 ref（目标对象只求值一次，getter/setter 捕获对象与名）
            switch (id)
            {
            case CommonExpId::SubExp:
                slot = irLowerExp(state, stack, irExpChild(node, 0), /*keepRef=*/true);
                break;
            case CommonExpId::Var:
            case CommonExpId::Ref:
                slot = entry->handler(state, stack, node);
                break;
            case CommonExpId::Member:
            {
                // 成员引用不是「保持成员读」：普通成员读仍走 biu_get。这里只求值目标对象
                // 一次，把对象与成员名交给 biu_member_ref_new，由其 getter/setter 复用
                // 既有成员读/写路径（docs/grammar/ref.md §4.2）。
                const size_t baseSlot = irLowerExp(state, stack, irExpChild(node, 0));
                const AST &suffix = irExpChild(node, 1);
                const std::u8string name = irLastToken(suffix);
                if (const TokenStream::Token *memberToken = irLastTokenNode(suffix))
                    irRecordHighlight(state, memberToken->position, memberToken->data,
                                      HighlightTokenKind::Property);
                mlir::Value nameBytes = irBytesLiteral(state, name);
                mlir::Value ref = irCall(state, "biu_member_ref_new", /*hasResult=*/true,
                                         mlir::ValueRange{state.ctxArg, irFrameRead(state, baseSlot),
                                                          nameBytes});
                irFramePush(state, baseSlot, ref);
                slot = baseSlot;
                break;
            }
            case CommonExpId::FuncCall:
                slot = irLowerFuncCallImpl(state, stack, node, /*keepRef=*/true);
                break;
            case CommonExpId::Index:
                slot = irLowerIndexImpl(state, stack, node, /*keepRef=*/true);
                break;
            default:
                throw error(*node.filename, node.position,
                            "refExp 的内层表达式必须可能产出 ref（只接受 Var / FuncCall / "
                            "括号 / ref / 成员访问），实为 " + std::string(entry->name) +
                                "（docs/grammar/ref.md §4.2）");
            }
        }
        else
        {
            slot = entry->handler(state, stack, node);
            // `Var` 求值**默认解 ref**（ref.md §6）：槽原语保持裸值语义不变，解 ref 在
            // 生成侧插入——这样 `biu_frame_var_value` / `biu_closure_var_at` /
            // `biu_builtin_var_at` 仍然是「按槽直取」的低层访问器。
            if (id == CommonExpId::Var)
                irFramePush(state, slot, irCall(state, "biu_ref_resolve", /*hasResult=*/true,
                                                mlir::ValueRange{state.ctxArg,
                                                                 irFrameRead(state, slot)}));
        }
        // 表达式级异常检查（docs/grammar/exception.md §4）：结果已落在 slot，后续父表达式
        // 只经帧槽读取结果，故这里直接插入 pending 分支；失败路径不撤销此前副作用。
        irGuardPending(state);
        state.loc = saved;
        return slot;
    }

    // 「保持 ref」求值的便捷包装（docs/grammar/ref.md §4.2）。
    inline size_t irLowerExpKeepRef(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        return irLowerExp(state, stack, node, /*keepRef=*/true);
    }

    // ---- 赋值语句的目标分类与求值（docs/grammar/assign.md §3）----

    // 目标的处理档位。**没有「编译期拒绝」档**：目标求值结果是否可写是运行期事实，
    // 由 ops.h §11 的 biu_ref_assign 裁决（assign.md §3.3）。
    enum class AssignTargetKind
    {
        Var,    // 向变量赋值（biu_frame_var_set / biu_closure_var_set）
        Member, // 成员写（biu_set）
        Other,  // 其它：求值 → 若是 ref 则经 setter 赋值（biu_ref_assign）
    };

    // 剥掉**外层括号**（层 0 的 VarLike → SubExp）：`(a) = 1` 与 `a = 1` 同义。
    inline const AST &irStripParens(const AST &node)
    {
        const AST *current = &node;
        while (std::get<0>(current->rule) == std::u8string_view(BUILTIN_RULE_SET) &&
               current->subId == static_cast<size_t>(CommonExpId::SubExp))
            current = &irExpChild(*current, 0);
        return *current;
    }

    // 分类：剥括号后按 subId 判定（`Var` / `Member` / 其它）。
    inline AssignTargetKind irAssignClassify(const AST &node)
    {
        const AST &target = irStripParens(node);
        if (std::get<1>(target.rule) != std::u8string_view(u8"expression-stmt"))
            return AssignTargetKind::Other; // 非表达式节点（防御；文法上不可能）
        switch (static_cast<CommonExpId>(target.subId))
        {
        case CommonExpId::Var:
            return AssignTargetKind::Var;
        case CommonExpId::Member:
            return AssignTargetKind::Member;
        case CommonExpId::SelfReceiver:
            throw error(*target.filename, target.position,
                        "self 是只读关键字，不能作为赋值目标（docs/grammar/exp.md §4）");
        default:
            return AssignTargetKind::Other;
        }
    }

    // 「其它」档的目标求值（assign.md §3.3）：先按**保持 ref** 求值，拿不到 ref 的
    // 形态按自身既有规则求值——两条都由运行时原语 biu_ref_assign 判定可写性。
    //   Ref / FuncCall → keep-ref（不解 ref，保留 ref 结构交给 setter）
    //   其余形态       → 普通求值（按该节点自身的既有规则；结果不是 ref 即运行期报错）
    inline size_t irLowerAssignTarget(IrGenState &state, IrExpStack &stack, const AST &node)
    {
        const AST &target = irStripParens(node);
        const auto id = static_cast<CommonExpId>(target.subId);
        if (id == CommonExpId::Ref || id == CommonExpId::FuncCall ||
            id == CommonExpId::Index)
            return irLowerExpKeepRef(state, stack, target);
        return irLowerExp(state, stack, target);
    }

    // ---- 峰值推导（与降级同规则；见文件头不变量）----
    inline size_t irExpPeak(const AST &node)
    {
        const IrExpEntry *entry = irExpEntryOf(node);
        if (entry == nullptr)
            throw error(*node.filename, node.position,
                        "generateIR：未知的 commonExp 节点 subId=" + std::to_string(node.subId));
        switch (static_cast<CommonExpId>(node.subId))
        {
        case CommonExpId::Var:
        case CommonExpId::Int:
        case CommonExpId::Float:
            return 1;
        case CommonExpId::ListLiteral:
        {
            size_t peak = 1;
            for (const AST *item : irListItems(irExpChild(node, 0)))
                peak = std::max(peak, 1 + irExpPeak(*item));
            return peak;
        }
        case CommonExpId::DictLiteral:
        {
            size_t peak = 1;
            for (const AST *item : irListItems(irExpChild(node, 0)))
            {
                peak = std::max(peak, 1 + irExpPeak(irExpChild(*item, 0)));
                peak = std::max(peak, 2 + irExpPeak(irExpChild(*item, 1)));
            }
            return peak;
        }
        case CommonExpId::SetLiteral:
        {
            size_t peak = 1;
            for (const AST *item : irListItems(irExpChild(node, 0)))
                peak = std::max(peak, 1 + irExpPeak(*item));
            return peak;
        }
        case CommonExpId::SubExp:
            return irExpPeak(irExpChild(node, 0));
        case CommonExpId::Member:
            return irExpPeak(irExpChild(node, 0));
        case CommonExpId::Neg:
        case CommonExpId::LogicNot:
        case CommonExpId::BitNot:
            return irExpPeak(irExpChild(node, 0)); // 操作数在 d，结果覆写 d
        case CommonExpId::Index:
            return std::max(irExpPeak(irExpChild(node, 0)), 1 + irExpPeak(irIndexSubscript(node)));
        case CommonExpId::Mul:
        case CommonExpId::Div:
        case CommonExpId::Mod:
        case CommonExpId::Add:
        case CommonExpId::Sub:
        case CommonExpId::ShiftLeft:
        case CommonExpId::ShiftRight:
        case CommonExpId::BitAnd:
        case CommonExpId::BitXor:
        case CommonExpId::BitOr:
        case CommonExpId::LT:
        case CommonExpId::LE:
        case CommonExpId::GT:
        case CommonExpId::GE:
        case CommonExpId::EQ:
        case CommonExpId::NEQ:
        case CommonExpId::Is:
        case CommonExpId::And:
        case CommonExpId::Xor:
        case CommonExpId::Or:
            // 左操作数在 d、右操作数在 d+1，结果覆写 d（Is / 逻辑三符与二元同形）
            return std::max(irExpPeak(irExpChild(node, 0)), 1 + irExpPeak(irExpChild(node, 1)));
        case CommonExpId::Self:
        case CommonExpId::SelfReceiver:
            return 1;
        case CommonExpId::Ref:
            // 2 参数：getter 于 d、setter 于 d+1，结果覆写 d；1 参数：内层占 d，
            // biu_ref_check 在原槽上覆写（同 ref.md §4.1，无额外槽位）。
            if (node.subNodes.size() == 2)
                return std::max(irExpPeak(irExpChild(node, 0)), 1 + irExpPeak(irExpChild(node, 1)));
            if (node.subNodes.size() == 1)
                return irExpPeak(irExpChild(node, 0));
            throw error(*node.filename, node.position,
                        "refExp 必须有 1 或 2 个参数（docs/grammar/ref.md §1）");
        case CommonExpId::FuncType:
        {
            // Σ peak(参数) + 参数类型元组一槽 + peak(返回)
            size_t total = 1;
            for (const AST *param : irListItems(irExpChild(node, 0)))
                total += irExpPeak(*param);
            return total + irExpPeak(irExpChild(node, 1));
        }
        case CommonExpId::FuncCall:
        case CommonExpId::TypeSpec:
        {
            // peak(callee) + Σ peak(实参) + 位置实参元组一槽 + (有具名实参 ? 命名元组一槽 : 0)
            size_t total = irExpPeak(irExpChild(node, 0));
            bool hasNamed = false;
            for (const AST *item : irSuffixListItems(node))
            {
                if (irIsNamedItem(*item))
                {
                    hasNamed = true;
                    total += irExpPeak(irNamedItemValue(*item));
                }
                else
                    total += irExpPeak(*item);
            }
            return total + 1 + (hasNamed ? 1 : 0);
        }
        default:
            // 留空节点（Str / Await / Range）：峰值无定义（降级会先报「尚未实现」，
            // 此处给 1 让峰值预扫描不额外报错）
            return 1;
        }
    }

    // ---- 表达式语句（`$IR/exp`）：求值 → 丢弃结果（弹出并释放结果槽）----
    inline void irLowerExpStatement(IrGenState &state, const AST &stmt)
    {
        IrExpStack stack;
        // 语句位置作为本语句的基准 loc（内层表达式节点会在 irLowerExp 里进一步收窄）；
        // 语句级调用（如收尾的 pop）落在语句所在行，符合行表预期。
        const mlir::Location saved = state.loc;
        const mlir::Location stmtLoc = state.nodeLoc(stmt);
        if (!mlir::isa<mlir::UnknownLoc>(stmtLoc))
            state.loc = stmtLoc;
        const AST &expression = irSingleChild(stmt);
        const size_t slot = irLowerExp(state, stack, expression);
        if (slot != 0 || stack.depth != 1)
            throw error(*stmt.filename, stmt.position, "generateIR：表达式求值的栈纪律被破坏");
        irFramePop(state, 0); // 语句值被丢弃：清槽（槽可被后续语句复用）
        stack.depth = 0;
        state.loc = saved;
    }

    // ---- 变量定义语句（`$IR/var_def`）：槽位峰值与变量槽计数（docs/grammar/var.md §5/§6）----
    //
    // $IR/var_def 的三个载荷子节点（顺序固定，可选者缺席时**没有节点**）：
    //   [0] $IR/var_name（变量名 token）
    //   [?] $IR/var_type（类型约束表达式）
    //   [?] $IR/var_init（初始化表达式）
    inline bool irIsVarDef(const AST &node)
    {
        return node.rule == RuleKey{IR_RULE_SET, u8"var_def"};
    }

    inline const AST *irVarDefPayload(const AST &node, std::u8string_view ruleName)
    {
        for (const AST *child : irAstChildren(node))
            if (std::get<1>(child->rule) == ruleName)
                return child;
        return nullptr;
    }

    // 类型约束 / 初始化表达式节点（$IR/var_type / $IR/var_init 的唯一 AST 子节点）；
    // 载荷缺失 → nullptr。
    inline const AST *irVarDefExpression(const AST &node, std::u8string_view ruleName)
    {
        const AST *payload = irVarDefPayload(node, ruleName);
        if (payload == nullptr)
            return nullptr;
        return &irSingleChild(*payload);
    }

    // 一条变量定义的求值栈峰值：类型与初始化是两个**顺序**求值的子表达式，但结果槽在
    // 调用 biu_var_def 之前必须同时在栈上（类型占 1 槽，初始化再从下一槽起算）：
    //   peak = max(类型峰值, 1 + 初始化峰值)；只有其一 → 该子表达式自己的峰值。
    inline size_t irVarDefPeak(const AST &node)
    {
        size_t peak = 0;
        size_t base = 0; // 已被占用的槽数（结果槽留在栈上）
        if (const AST *typeExpr = irVarDefExpression(node, u8"var_type"))
        {
            peak = std::max(peak, base + irExpPeak(*typeExpr));
            base += 1; // 类型约束结果占 1 槽
        }
        if (const AST *initExpr = irVarDefExpression(node, u8"var_init"))
            peak = std::max(peak, base + irExpPeak(*initExpr));
        return peak;
    }

    // 一条赋值语句的求值栈峰值（docs/grammar/assign.md §4）：
    //   Var    → 目标不占槽（只做编译期解析 + 运行期按槽写），峰值 = peak(值)
    //   Member → base 占 1 槽，值从下一槽起算：max(peak(base), 1 + peak(值))
    //   Other  → 同上（目标整体占 1 槽）
    inline size_t irAssignPeak(const AST &node)
    {
        const std::vector<const AST *> parts = irAstChildren(node);
        if (parts.size() != 2)
            throw error(*node.filename, node.position,
                        "generateIR：$IR/assign 必须恰有 2 个子表达式（目标 / 值）");
        const AST &target = *parts[0];
        const AST &value = *parts[1];
        switch (irAssignClassify(target))
        {
        case AssignTargetKind::Var:
            return irExpPeak(value);
        case AssignTargetKind::Member:
            return std::max(irExpPeak(irExpChild(irStripParens(target), 0)), 1 + irExpPeak(value));
        default:
            return std::max(irExpPeak(irStripParens(target)), 1 + irExpPeak(value));
        }
    }

    // 一个承载 block 内 `$IR/var_def` 语句的数量 = 本函数需要的帧变量槽数。
    // 与 irGenerateVarDef 的 nextVarSlot 计数同源（同一批节点、同一前序顺序），两者必须
    // 相等——否则运行期 biu_var_def 的槽位边界校验会置错。
    // `$IR/if` 的分支体（docs/grammar/if.md §4）是**嵌套控制流级作用域**：其帧槽与
    // 函数体不共享，故各分支体内的 `$IR/var_def` 必须**求和**计入本函数容量。
    inline bool irIsIfNode(const AST &node)
    {
        return node.rule == RuleKey{IR_RULE_SET, u8"if"};
    }

    inline size_t irVarDefCountOfBlock(const AST &block, const IrClosurePlan *plan);
    inline size_t irTryAliasCount(const AST &tryNode);

    inline size_t irVarDefCountOfIf(const AST &ifNode, const IrClosurePlan *plan)
    {
        size_t count = 0;
        for (const AST *branch : irIfBranches(ifNode))
            count += irVarDefCountOfBlock(irIfBodyOf(*branch), plan);
        return count;
    }

    // `$IR/def`（docs/grammar/def.md §4）：函数名是一个 const 变量，占**一个**帧槽；
    // 若该名字被内层函数捕获，则落 closure（不占帧槽）。
    inline bool irIsDefNode(const AST &node)
    {
        return node.rule == RuleKey{IR_RULE_SET, u8"def"};
    }

    // 该名字是否被内层函数捕获（→ 落 closure，不占帧槽）
    inline bool irIsCapturedName(const IrClosurePlan *plan, const std::u8string &name)
    {
        return plan != nullptr && plan->isCaptured(name);
    }

    // 直接挂在 block 下的 `$IR/var_def` / `$IR/def` 数量（不含嵌套分支体）。
    // 被捕获的声明**不占帧槽**（它的值写在 closure 里，见 closure.hpp）。
    inline size_t irDirectVarDefCountOfBlock(const AST &block, const IrClosurePlan *plan)
    {
        size_t count = 0;
        for (const AST *child : irAstChildren(block))
        {
            if (irIsVarDef(*child))
            {
                const AST *nameNode = irVarDefPayload(*child, u8"var_name");
                const std::u8string name = nameNode == nullptr ? std::u8string{} : irTokenText(*nameNode, 0);
                if (!irIsCapturedName(plan, name))
                    ++count;
            }
            else if (irIsDefNode(*child))
            {
                if (!irIsCapturedName(plan, irDefNameOf(*child)))
                    ++count;
            }
            else if (irIsEnumNode(*child))
            {
                // 嵌套 enum 的枚举名同样是本函数的局部 const 变量（docs/grammar/enum.md §3）
                if (!irIsCapturedName(plan, irEnumNameOf(*child)))
                    ++count;
            }
            else if (irIsInterfaceNode(*child))
            {
                // 嵌套 interface 的接口名同样是本函数的局部 const 变量
                //（docs/grammar/interface.md §3）
                if (!irIsCapturedName(plan, irInterfaceNameOf(*child)))
                    ++count;
            }
            else if (irIsDecoratedNode(*child))
            {
                // 内层定义占用的局部变量槽。装饰器临时槽统一由
                // irDecoratorTempCountOfBlock 统计（与实际 irRuntimeDecoratorsOf 列表一致），
                // 避免在直接变量计数与装饰器计数中各算一次。
                const AST *definition = irDecoratedDefinitionOf(*child);
                if (definition != nullptr)
                {
                    if (irIsDefNode(*definition))
                    {
                        if (!irIsCapturedName(plan, irDefNameOf(*definition)))
                            ++count;
                    }
                    else if (irIsEnumNode(*definition))
                    {
                        if (!irIsCapturedName(plan, irEnumNameOf(*definition)))
                            ++count;
                    }
                    else if (irIsInterfaceNode(*definition))
                    {
                        if (!irIsCapturedName(plan, irInterfaceNameOf(*definition)))
                            ++count;
                    }
                    else if (irIsClassNode(*definition))
                    {
                        // 本地被装饰 class 仍会生成本地 class 名变量槽；类成员在
                        // 同一帧生成，其装饰器临时槽另由装饰器计数统计。
                        if (!irIsCapturedName(plan, irClassNameOf(*definition)))
                            ++count;
                    }
                }
            }
            else if (irIsClassNode(*child))
            {
                // `class`（docs/grammar/class.md §4）：本地类名占 1 个变量槽；成员名暂存
                // 复用求值栈槽（state.memberScratch = kBase），不是帧变量。
                // 实例成员在**合成的成员预填充函数**里生成，其帧槽不计入本函数；
                // 类成员（类方法 / 嵌套类型）在本函数生成，但走成员模式、不产生变量名。
                if (!irIsCapturedName(plan, irClassNameOf(*child)))
                    ++count;
            }
        }
        return count;
    }

    // `$IR/loop`（docs/grammar/loop.md §4）：体内直接定义的是**函数局部变量**（不计
    // moduleScope），且 `for` 额外占**一个隐藏帧槽**（迭代器对象跨块存活）。
    inline bool irIsLoopNode(const AST &node)
    {
        return node.rule == RuleKey{IR_RULE_SET, u8"loop"};
    }

    // 一个 `$IR/loop` 自己要用多少个帧变量槽（**不含**体内 `$IR/var_def`——那部分由
    // irFrameVarCountOfBlock 递归统计）：
    //   while / block → 0；
    //   for           → 2：隐藏的迭代器槽 + 迭代变量槽（迭代变量在生成期占一个普通帧
    //                   变量槽，与 `let` 同源计数——两者都在 nextVarSlot 上顺序递增）。
    inline size_t irHiddenVarCountOfLoop(const AST &loop, const IrClosurePlan *plan)
    {
        if (irLoopKindOf(loop) != static_cast<size_t>(LoopKind::For))
            return 0;
        // 隐藏迭代器槽恒占 1；迭代变量槽被捕获时落 closure（不占帧槽）。
        return irIsCapturedName(plan, irLoopVarNameOf(loop)) ? 1 : 2;
    }

    // 装饰器链占用的**帧临时槽**数（docs/grammar/decorator.md §4）。
    // 与变量槽不同，这些槽**模块作用域也必须计入**：装饰器值要跨「定义生成」存活
    //（定义生成器会把求值栈清回 0，栈上放不住），而模块 init 入口同样有自己的帧。
    inline size_t irDecoratorTempCountOfBlock(const AST &block);

    // 类成员中哪些在**定义处所在函数帧**生成：@classmethod、@op、嵌套
    // enum/interface/class，以及特殊但同属类成员原型的 __init__。
    // 普通实例方法/字段在合成的实例预填充函数中生成，不计入外层帧。
    inline bool irIsClassLevelMember(const AST &member)
    {
        if (irIsClassmethodMarked(member) || irIsOpMarked(member))
            return true;
        const AST *inner = irIsDecoratedNode(member) ? irDecoratedDefinitionOf(member) : &member;
        if (inner == nullptr)
            return false;
        if (irIsEnumNode(*inner) || irIsInterfaceNode(*inner) || irIsClassNode(*inner))
            return true;
        return irIsDefNode(*inner) && irDefNameOf(*inner) == u8"__init__";
    }

    // class 定义处所在帧中，类成员装饰链占用的临时槽。嵌套 class 的类成员也在
    // 同一帧生成，因此递归统计；实例成员的装饰链在预填充函数的独立帧中统计。
    inline size_t irClassMemberDecoratorTempCount(const AST &classNode)
    {
        size_t count = 0;
        for (const AST *member : irClassMembersOf(classNode))
        {
            if (!irIsClassLevelMember(*member))
                continue;
            const AST *inner =
                irIsDecoratedNode(*member) ? irDecoratedDefinitionOf(*member) : member;
            if (irIsDecoratedNode(*member))
                count += irRuntimeDecoratorsOf(*member).size();
            if (inner != nullptr && irIsClassNode(*inner))
                count += irClassMemberDecoratorTempCount(*inner);
        }
        return count;
    }

    // class 预填充函数中，实例成员（不含 __init__，它是类成员原型）装饰链占用的临时槽。
    inline size_t irInstanceMemberDecoratorTempCount(const AST &classNode)
    {
        size_t count = 0;
        for (const AST *member : irClassMembersOf(classNode))
            if (!irIsClassLevelMember(*member) && irIsDecoratedNode(*member))
                count += irRuntimeDecoratorsOf(*member).size();
        return count;
    }

    inline size_t irDecoratorTempCountOfIf(const AST &ifNode)
    {
        size_t count = 0;
        for (const AST *branch : irIfBranches(ifNode))
            count += irDecoratorTempCountOfBlock(irIfBodyOf(*branch));
        return count;
    }

    inline size_t irDecoratorTempCountOfBlock(const AST &block)
    {
        size_t count = 0;
        for (const AST *child : irAstChildren(block))
        {
            if (irIsDecoratedNode(*child))
            {
                count += irRuntimeDecoratorsOf(*child).size();
                const AST *definition = irDecoratedDefinitionOf(*child);
                if (definition != nullptr && irIsClassNode(*definition))
                    count += irClassMemberDecoratorTempCount(*definition);
            }
            else if (irIsClassNode(*child))
            {
                count += irClassMemberDecoratorTempCount(*child);
            }
            else if (irIsIfNode(*child))
                count += irDecoratorTempCountOfIf(*child);
            else if (irIsLoopNode(*child))
                count += irDecoratorTempCountOfBlock(irLoopBodyOf(*child));
            else if (child->rule == RuleKey{IR_RULE_SET, u8"try"})
            {
                if (const AST *body = irTryBodyOf(*child))
                    count += irDecoratorTempCountOfBlock(*body);
                for (const AST *except : irTryExcepts(*child))
                    if (const AST *body = irExceptBody(*except))
                        count += irDecoratorTempCountOfBlock(*body);
                if (const AST *fin = irTryFinally(*child))
                    if (const AST *body = irFinallyBody(*fin))
                        count += irDecoratorTempCountOfBlock(*body);
            }
        }
        return count;
    }

    inline size_t irVarDefCountOfBlock(const AST &block, const IrClosurePlan *plan)
    {
        size_t count = irDirectVarDefCountOfBlock(block, plan);
        for (const AST *child : irAstChildren(block))
        {
            if (irIsIfNode(*child))
                count += irVarDefCountOfIf(*child, plan);
            else if (irIsLoopNode(*child))
                count += irHiddenVarCountOfLoop(*child, plan) +
                         irVarDefCountOfBlock(irLoopBodyOf(*child), plan);
            else if (child->rule == RuleKey{IR_RULE_SET, u8"try"})
            {
                // try 自身的隐藏异常槽 / except alias 槽，以及 try/except/finally 体内
                // 的局部变量和嵌套 try 的隐藏槽。没有这一分支时，嵌套 try/finally 的
                // 保存句柄槽不会被计入帧容量。
                count += irTryAliasCount(*child);
                if (const AST *body = irTryBodyOf(*child))
                    count += irVarDefCountOfBlock(*body, plan);
                for (const AST *except : irTryExcepts(*child))
                    if (const AST *body = irExceptBody(*except))
                        count += irVarDefCountOfBlock(*body, plan);
                if (const AST *fin = irTryFinally(*child))
                    if (const AST *body = irFinallyBody(*fin))
                        count += 1 + irVarDefCountOfBlock(*body, plan);
            }
        }
        return count;
    }

    // 本函数**栈帧**需要的变量槽数（帧容量的第二部分）。
    //   * moduleScope（$IR/func subId 0 的承载 block 顶层）→ 顶层 `let` / `const` 落模块
    //     closure、**不占帧槽**，但分支体（$IR/if）/ 循环体（$IR/loop）内的是函数局部
    //     变量 → 计入（另加 `for` 的隐藏迭代器槽）；
    //   * 其它（宏入口 / 未来的嵌套函数）→ 全部计入。
    // 统计顺序与生成顺序一致（同类语句按源码顺序），故槽号总数与 nextVarSlot 走到底的
    // 结果逐项吻合——这是 biu_var_def 槽位边界校验成立的前提。
    inline size_t irFrameVarCountOfBlock(const AST &block, bool moduleScope,
                                         const IrClosurePlan *plan = nullptr)
    {
        size_t total = (moduleScope ? 0 : irDirectVarDefCountOfBlock(block, plan)) +
                       irDecoratorTempCountOfBlock(block);
        for (const AST *child : irAstChildren(block))
        {
            if (irIsIfNode(*child))
                total += irVarDefCountOfIf(*child, plan);
            else if (irIsLoopNode(*child))
                total += irHiddenVarCountOfLoop(*child, plan) +
                         irVarDefCountOfBlock(irLoopBodyOf(*child), plan);
            else if (child->rule == RuleKey{IR_RULE_SET, u8"try"})
            {
                total += irTryAliasCount(*child);
                if (const AST *body = irTryBodyOf(*child))
                    total += irVarDefCountOfBlock(*body, plan);
                for (const AST *except : irTryExcepts(*child))
                    if (const AST *body = irExceptBody(*except))
                        total += irVarDefCountOfBlock(*body, plan);
                if (const AST *fin = irTryFinally(*child))
                    if (const AST *body = irFinallyBody(*fin))
                        total += 1 + // finally 入口保存异常句柄的隐藏帧槽
                                 irVarDefCountOfBlock(*body, plan);
            }
        }
        return total;
    }

    // 一个承载 block 的全部表达式语句的槽位峰值（帧容量的编译期规划依据）。
    // 统计 `$IR/exp`（表达式语句）、`$IR/var_def`（变量定义的类型 / 初始化子表达式）、
    // `$IR/assign`（赋值的目标 / 值子表达式）与 `$IR/if`（条件 + 各分支体）；import /
    // pass 等语句不使用求值栈（贡献 0）。
    // `$IR/if`（docs/grammar/if.md §4）：条件在**本层**求值后立即弹出槽 0，随后选支；
    // 因此峰值 = max over 分支( max(条件峰值, 该分支体峰值) )。
    inline size_t irExpPeakOfBlock(const AST &block);

    // `$IR/loop`：条件（while）/ 迭代对象表达式（for）与语句体峰值取 max。
    // 条件每次迭代都在同一个求值栈上重新算（栈在语句边界恒为空），故取 max 而非求和。
    inline size_t irExpPeakOfLoop(const AST &loop)
    {
        size_t peak = 0;
        if (const AST *cond = irLoopCondOf(loop))
            peak = std::max(peak, irExpPeak(*cond));
        if (const AST *iterable = irLoopIterableOf(loop))
            peak = std::max(peak, irExpPeak(*iterable));
        peak = std::max(peak, irExpPeakOfBlock(irLoopBodyOf(loop)));
        return peak;
    }

    inline size_t irExpPeakOfIf(const AST &ifNode)
    {
        size_t peak = 0;
        for (const AST *branch : irIfBranches(ifNode))
        {
            if (const AST *cond = irIfCondOf(*branch))
                peak = std::max(peak, irExpPeak(*cond));
            peak = std::max(peak, irExpPeakOfBlock(irIfBodyOf(*branch)));
        }
        return peak;
    }

    // `$IR/def` 的求值栈峰值（**定义点装配**，不含函数体——体是独立的 llvm.func）：
    //   槽 0 名字 / 槽 1 参数表 / 槽 2 类型参数表 / 槽 3 返回值约束 / 槽 4 函数指针 native；
    //   各参数的约束、默认值与返回约束**逐个**求值并立即写进表 → 从槽 5 起复用，
    //   故峰值 = max(6, 5 + max over 各表达式峰值)。
    inline size_t irDefPeak(const AST &node)
    {
        size_t exprPeak = 0;
        auto scanParams = [&exprPeak](const AST &owner, size_t subId) {
            for (const AST *param : irDefParamsOf(owner, subId))
            {
                if (const AST *typeExpr = irDefExprOf(*param, u8"def_param_type"))
                    exprPeak = std::max(exprPeak, irExpPeak(*typeExpr));
                if (const AST *defaultExpr = irDefExprOf(*param, u8"def_param_default"))
                    exprPeak = std::max(exprPeak, irExpPeak(*defaultExpr));
            }
        };
        if (const AST *spec = irDefPartOf(node, u8"def_spec"))
            scanParams(*spec, 0);
        scanParams(node, 1);
        if (const AST *ret = irDefExprOf(node, u8"def_ret"))
            exprPeak = std::max(exprPeak, irExpPeak(*ret));
        return std::max<size_t>(6, 5 + exprPeak);
    }

    // `$IR/enum` 的求值栈峰值（docs/grammar/enum.md §4）：定义点装配只用 3 个固定槽
    //   槽 0 枚举名 / 槽 1 符号名表 / 槽 2 复用的枚举项名（见 mlir_gen.hpp irGenerateEnum）。
    // 枚举项数**不影响**峰值（槽 2 反复覆写），故恒为 3。
    inline size_t irEnumPeak(const AST &)
    {
        return 3;
    }

    // `$IR/interface` 的求值栈峰值（docs/grammar/interface.md §4）：定义点装配用
    //   槽 0 接口名 / 槽 1 描述表 / 槽 2 方法签名表 / 槽 3 参数表临时槽 /
    //   槽 4 复用的成员名或参数名 / 槽 5 起求值成员返回/类型约束与参数约束
    //（见 mlir_gen.hpp irGenerateInterface）。峰值 = 5 + max(所有约束表达式峰值)；
    // 空接口只需槽 0/1/2 → 3。
    inline size_t irInterfacePeak(const AST &node)
    {
        const std::vector<const AST *> members = irInterfaceMembersOf(node);
        if (members.empty())
            return 3; // 接口名（0）/ 描述表（1）/ 方法签名表（2）
        size_t constraintPeak = 0;
        for (const AST *member : members)
        {
            if (const AST *constraint = irInterfaceMemberConstraintOf(*member))
                constraintPeak = std::max(constraintPeak, irExpPeak(*constraint));
            if (irInterfaceMemberIsFunc(*member))
                for (const AST *param : irDefParamsOf(*member, 1))
                    if (const AST *typeExpr = irDefExprOf(*param, u8"def_param_type"))
                        constraintPeak = std::max(constraintPeak, irExpPeak(*typeExpr));
        }
        // 固定槽 0..4（名 / 描述 / 签名 / 参数表 / 名字暂存），约束从槽 5 起求值。
        return 5 + constraintPeak;
    }

    inline size_t irClassPeak(const AST &classNode);

    // `$IR/decorated` 的求值栈峰值（docs/grammar/decorator.md §4）：装饰器表达式与内层
    // 定义**各自在空栈上求值**（装饰器结果随即转存进帧临时槽，不占求值栈），故峰值取
    // max 而非求和 —— 与 `$IR/if` 的各分支同理。
    inline size_t irDecoratedPeak(const AST &decorated)
    {
        size_t peak = 0;
        for (const AST *dec : irDecoratorsOf(decorated))
            if (const AST *expr = irDecoratorExpressionOf(*dec))
                peak = std::max(peak, irExpPeak(*expr));
        if (const AST *definition = irDecoratedDefinitionOf(decorated))
        {
            if (irIsDefNode(*definition))
                peak = std::max(peak, irDefPeak(*definition));
            else if (irIsEnumNode(*definition))
                peak = std::max(peak, irEnumPeak(*definition));
            else if (irIsInterfaceNode(*definition))
                peak = std::max(peak, irInterfacePeak(*definition));
            else if (irIsClassNode(*definition))
                peak = std::max(peak, irClassPeak(*definition));
        }
        return peak;
    }

    // `$IR/class` 的求值栈峰值（docs/grammar/class.md §4）：类名 / 实例索引表 / 类成员
    // 索引表 / mixins / 类对象占槽 0..4，成员约束表达式与 mixin 实参**从槽 5 起**求值
    // （见 irGenerateClass 的 kBase）；类成员在定义点生成、各自在空栈上求值 → 取 max。
    // 实例成员的表达式在**合成的预填充函数**里求值，其峰值由 irGenerateClass 单独估算。
    inline size_t irClassPeak(const AST &classNode)
    {
        constexpr size_t kBase = 6; // 类名 / 索引表 / mixins / 类对象 / spec 表之后的求值基址
        size_t peak = kBase + 1;    // kBase 本身是成员名 / 约束表达式的暂存槽
        for (const AST *param : irClassSpecParamsOf(classNode))
            if (const AST *constraint = irDefExprOf(*param, u8"def_param_type"))
                peak = std::max(peak, kBase + irExpPeak(*constraint));
        for (const AST *arg : irClassMixinArgsOf(classNode))
            peak = std::max(peak, kBase + irExpPeak(*arg));
        auto innerOf = [](const AST &m) -> const AST * {
            return defIsRule(m, IR_RULE_SET, u8"decorated") ? irDecoratedDefinitionOf(m) : &m;
        };
        const std::vector<const AST *> members = irClassMembersOf(classNode);
        for (const AST *m : members)
        {
            const AST *inner = innerOf(*m);
            if (inner == nullptr)
                continue;
            if (irIsVarDef(*inner))
                peak = std::max(peak, kBase + irVarDefPeak(*inner));
        }
        for (const AST *m : members)
        {
            const AST *inner = innerOf(*m);
            if (inner == nullptr)
                continue;
            if (defIsRule(*m, IR_RULE_SET, u8"decorated"))
                peak = std::max(peak, irDecoratedPeak(*m));
            if (irIsDefNode(*inner))
                peak = std::max(peak, irDefPeak(*inner));
            else if (irIsEnumNode(*inner))
                peak = std::max(peak, irEnumPeak(*inner));
            else if (irIsInterfaceNode(*inner))
                peak = std::max(peak, irInterfacePeak(*inner));
            else if (irIsClassNode(*inner))
                peak = std::max(peak, irClassPeak(*inner));
        }
        return peak;
    }

    inline size_t irExpPeakOfTry(const AST &tryNode)
    {
        size_t peak = 0;
        if (const AST *body = irTryBodyOf(tryNode))
            peak = std::max(peak, irExpPeakOfBlock(*body));
        for (const AST *except : irTryExcepts(tryNode))
        {
            if (const AST *type = irExceptType(*except))
                peak = std::max(peak, irExpPeak(*type));
            if (const AST *body = irExceptBody(*except))
                peak = std::max(peak, irExpPeakOfBlock(*body));
        }
        if (const AST *fin = irTryFinally(tryNode))
            if (const AST *body = irFinallyBody(*fin))
                peak = std::max(peak, irExpPeakOfBlock(*body));
        return peak;
    }

    // try 的 alias 每个占一个帧变量槽（含模块作用域——alias 是分支局部变量）。
    // 带类型表达式的 except 还需一个隐藏槽：类型表达式求值期间挂起原异常时保存
    // 异常句柄（GC 根），成功/失败后恢复。每个 try 复用一个槽即可（各 handler 串行求值）。
    inline bool irTryHasTypedExcept(const AST &tryNode)
    {
        for (const AST *except : irTryExcepts(tryNode))
            if (irExceptType(*except) != nullptr)
                return true;
        return false;
    }

    inline size_t irTryAliasCount(const AST &tryNode)
    {
        size_t count = irTryHasTypedExcept(tryNode) ? 1 : 0;
        for (const AST *except : irTryExcepts(tryNode))
            if (irExceptName(*except) != nullptr)
                ++count;
        return count;
    }

    inline size_t irExpPeakOfBlock(const AST &block)
    {
        size_t peak = 0;
        for (const AST *child : irAstChildren(block))
        {
            if (child->rule == RuleKey{IR_RULE_SET, u8"exp"})
                peak = std::max(peak, irExpPeak(irSingleChild(*child)));
            else if (irIsVarDef(*child))
                peak = std::max(peak, irVarDefPeak(*child));
            else if (child->rule == RuleKey{IR_RULE_SET, u8"assign"})
                peak = std::max(peak, irAssignPeak(*child));
            else if (irIsIfNode(*child))
                peak = std::max(peak, irExpPeakOfIf(*child));
            else if (irIsLoopNode(*child))
                peak = std::max(peak, irExpPeakOfLoop(*child));
            else if (child->rule == RuleKey{IR_RULE_SET, u8"try"})
                peak = std::max(peak, irExpPeakOfTry(*child));
            else if (child->rule == RuleKey{IR_RULE_SET, u8"raise"})
            {
                const std::vector<const AST *> kids = irAstChildren(*child);
                if (!kids.empty())
                    peak = std::max(peak, irExpPeak(*kids.front()));
            }
            else if (irIsDefNode(*child))
                peak = std::max(peak, irDefPeak(*child));
            else if (irIsEnumNode(*child))
                peak = std::max(peak, irEnumPeak(*child));
            else if (irIsInterfaceNode(*child))
                peak = std::max(peak, irInterfacePeak(*child));
            else if (irIsDecoratedNode(*child))
            {
                // `$IR/decorated`（docs/grammar/decorator.md §4）：装饰器表达式与内层定义
                // 各自在空栈上求值 → 取 max（见 irDecoratedPeak）
                peak = std::max(peak, irDecoratedPeak(*child));
            }
            else if (irIsClassNode(*child))
            {
                // `$IR/class`（docs/grammar/class.md §4）：见 irClassPeak
                peak = std::max(peak, irClassPeak(*child));
            }
            else if (child->rule == RuleKey{IR_RULE_SET, u8"return"})
            {
                // `$IR/return`（docs/grammar/return.md §4）：至多一个取值表达式，结果在
                // 同一槽里求值后立即读回、断链并 llvm.return —— 不额外占槽，故峰值
                // = 该表达式的峰值；裸 return（无子节点）贡献 0。
                for (const AST *value : irAstChildren(*child))
                {
                    peak = std::max(peak, irExpPeak(*value));
                    break; // 文法保证至多一个子节点
                }
            }
        }
        return peak;
    }
} // namespace biuc

#endif // BIUC_MLIR_EXP_HPP
