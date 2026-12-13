#ifndef BIUC_OP_HPP
#define BIUC_OP_HPP

// 运算符实现装饰器 `@op(Operator.<名>)` 的编译期识别（docs/grammar/class.md §6.3）。
//
// 用户规格（约束）：
//   1. `op` 是 builtin 导出的**真实函数对象**（不是 `classmethod` 那样的符号量），因此
//      `op(...)` 在文法上就是一次合法的函数调用；编译器只在**装饰器位置**静态识别它，
//      识别后从运行期装饰链摘除（见 decorator.hpp），槽位由实参在编译期定位。
//   2. 实参必须是 `builtin.Operator` 的**成员**且占 `__op_table` 槽位 —— 六比较符
//      （LT/LE/GT/GE/EQ/NEQ）经 `Compare` 协议统一实现、不占槽位，故 `@op(Operator.LT)`
//      是编译期错误，正确写法是 `@op(Operator.Compare)`。
//   3. 本文件只做「表达式形状 + 名字 → 槽位」这一层；「只能用于类方法 / 参数个数 = arity /
//      至少一个参数约束是 `Self`」由 decorator.hpp 在分组出口用 def.hpp 的形状访问器校验。
//
// 名字表的**唯一权威**仍是运行时 `biu_op_index_table`（`src/biu_rt/type_sys.c`）。前端刻意
// 不 include `type_sys.h`（会把 GC / GMP 拉进前端），故此处复制一份**顺序完全一致**的名字
// / arity 表；`[type_sys]` 的 `OpDecorator.NameTable` 用例把两份表逐项比对，改一边忘另一边
// 会直接测试失败。

#include "exp.hpp"           // CommonExpId（表达式节点身份）
#include "parser.hpp"        // AST / RuleKey / BUILTIN_RULE_SET / TokenStream
#include "biu_rt/op_enum.h"  // BIU_OP_COUNT（槽位数）/ biu_op_index

#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace biuc
{
    // ---- 运算符名表（顺序 = __op_table 槽位 = biu_op_index_table 顺序）----
    inline constexpr const char *opIndexNames[BIU_OP_COUNT] = {
        "Index",     "Neg",      "LogicNot", "BitNot",  "Mul",      "Div",
        "Mod",       "Add",      "Sub",      "ShiftLeft", "ShiftRight", "BitAnd",
        "BitXor",    "BitOr",    "Compare",  "Hash",     "Convert"};
    inline constexpr int opIndexArities[BIU_OP_COUNT] = {
        2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1};
    // 六比较符：属 builtin.Operator，但不占 __op_table 槽位（经 Compare 协议统一实现）。
    inline constexpr const char *opCompareNames[6] = {"LT", "LE", "GT", "GE", "EQ", "NEQ"};

    inline int opIndexByName(std::u8string_view name)
    {
        for (int i = 0; i < BIU_OP_COUNT; ++i)
        {
            const char *candidate = opIndexNames[i];
            if (name.size() == std::char_traits<char>::length(candidate) &&
                std::u8string_view(reinterpret_cast<const char8_t *>(candidate),
                                   name.size()) == name)
                return i;
        }
        return -1;
    }

    inline bool opIsCompareName(std::u8string_view name)
    {
        for (const char *candidate : opCompareNames)
            if (name.size() == std::char_traits<char>::length(candidate) &&
                std::u8string_view(reinterpret_cast<const char8_t *>(candidate),
                                   name.size()) == name)
                return true;
        return false;
    }

    inline int opArityOfIndex(int index)
    {
        if (index < 0 || index >= BIU_OP_COUNT)
            return 0;
        return opIndexArities[index];
    }

    inline const char *opIndexName(int index)
    {
        if (index < 0 || index >= BIU_OP_COUNT)
            return nullptr;
        return opIndexNames[index];
    }

    // ---- 表达式形状工具（只读；与 mlir_exp.hpp 的同名工具同义，避免前端头互相包含）----

    inline bool opIsExpNode(const AST &node)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET &&
               std::get<1>(node.rule) == u8"expression-stmt";
    }

    inline std::vector<const AST *> opAstChildren(const AST &node)
    {
        std::vector<const AST *> children;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                children.push_back(&std::get<AST>(sub));
        return children;
    }

    inline void opCollectTokens(const AST &node,
                                std::vector<const TokenStream::Token *> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(&std::get<TokenStream::Token>(sub));
            else if (std::holds_alternative<AST>(sub))
                opCollectTokens(std::get<AST>(sub), out);
        }
    }

    inline void opCollectTokenTexts(const AST &node, std::vector<std::u8string> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(std::get<TokenStream::Token>(sub).data);
            else if (std::holds_alternative<AST>(sub))
                opCollectTokenTexts(std::get<AST>(sub), out);
        }
    }

    // 裸标识符原子（`op` / `Operator`）：整棵子树只有 1 个 Word token 且文本相符。
    inline bool opIsBareIdentifier(const AST &node, std::u8string_view name)
    {
        if (!opIsExpNode(node) || static_cast<CommonExpId>(node.subId) != CommonExpId::Var)
            return false;
        std::vector<const TokenStream::Token *> tokens;
        opCollectTokens(node, tokens);
        return tokens.size() == 1 && tokens[0]->type == Tokenizer::TokenType::Word &&
               tokens[0]->data == name;
    }

    // 括号列表载荷（形状同 mlir_exp.hpp 的 irListItems）：列表节点 = [首项, (',' 项)*, ','?]。
    inline std::vector<const AST *> opListItems(const AST &list)
    {
        std::vector<const AST *> items;
        const std::vector<const AST *> parts = opAstChildren(list);
        if (parts.empty())
            return items;
        items.push_back(parts[0]);
        if (parts.size() > 1)
            for (const AST *separator : opAstChildren(*parts[1]))
            {
                const std::vector<const AST *> payload = opAstChildren(*separator);
                if (!payload.empty())
                    items.push_back(payload.back());
            }
        return items;
    }

    // named 项（`op(operator = ...)`）= SelectNode 的 named 分支包装（rule 为空）。
    inline bool opIsNamedItem(const AST &item)
    {
        return std::get<0>(item.rule).empty() && std::get<1>(item.rule).empty();
    }

    // ---- 装饰器识别 ----

    enum class OpDecoratorKind
    {
        NotOp,   // 不是 `op(...)`：普通运行期装饰器（含 `@a.b` / `@f(x)` / `@mod.op(x)`）
        Valid,   // `op(Operator.<可重载名>)`：index 有效
        Compare, // `op(Operator.LT | LE | GT | GE | EQ | NEQ)`：不占槽位
        Unknown, // `op(...)` 但实参不是 `Operator.<名>` / 名字未知
        BadArity // `op(...)` 但实参个数 != 1（含具名实参）
    };

    struct OpDecoratorInfo
    {
        OpDecoratorKind kind = OpDecoratorKind::NotOp;
        int index = -1;      // Valid 时有效
        std::u8string name;  // 实参里的成员名（诊断用；可能为空）
    };

    // `Operator.<名>` 的成员名（Member 节点：基址是裸标识符 Operator、末 token 是成员名）。
    inline bool opOperatorMemberName(const AST &arg, std::u8string &name)
    {
        if (!opIsExpNode(arg) || static_cast<CommonExpId>(arg.subId) != CommonExpId::Member)
            return false;
        const std::vector<const AST *> children = opAstChildren(arg);
        if (children.size() < 2)
            return false;
        if (!opIsBareIdentifier(*children[0], u8"Operator"))
            return false;
        std::vector<std::u8string> tokens;
        opCollectTokenTexts(*children[1], tokens);
        if (tokens.empty() || tokens.back().empty())
            return false;
        name = tokens.back();
        return true;
    }

    // 装饰器表达式 → 识别结果。`op` 的判别：FuncCall 且 callee 是**裸标识符** `op`
    //（`mod.op(...)` / `self.op(...)` 都不算内置装饰器，照常进运行期装饰链）。
    inline OpDecoratorInfo opDecoratorInfo(const AST &expression)
    {
        OpDecoratorInfo info;
        if (!opIsExpNode(expression) ||
            static_cast<CommonExpId>(expression.subId) != CommonExpId::FuncCall)
            return info;
        const std::vector<const AST *> children = opAstChildren(expression);
        if (children.size() < 2 || !opIsBareIdentifier(*children[0], u8"op"))
            return info;

        // 列表载荷的形状与 mlir_exp.hpp 的 irSuffixListItems 同款：FuncCall 子树 =
        // [callee, SeqNode{'(', namedList, ')'}]，列表本体是 SeqNode 结果的**唯一 AST 子节点**。
        const std::vector<const AST *> callParts = opAstChildren(*children[1]);
        if (callParts.empty())
        {
            info.kind = OpDecoratorKind::BadArity;
            return info;
        }
        const std::vector<const AST *> items = opListItems(*callParts[0]);
        if (items.size() != 1 || opIsNamedItem(*items[0]))
        {
            info.kind = OpDecoratorKind::BadArity;
            return info;
        }
        info.kind = OpDecoratorKind::Unknown;
        std::u8string name;
        if (!opOperatorMemberName(*items[0], name))
            return info;
        info.name = name;
        if (opIsCompareName(name))
        {
            info.kind = OpDecoratorKind::Compare;
            return info;
        }
        const int index = opIndexByName(name);
        if (index >= 0)
        {
            info.kind = OpDecoratorKind::Valid;
            info.index = index;
        }
        return info;
    }

    inline bool decoratorExpressionIsOpCall(const AST &expression)
    {
        return opDecoratorInfo(expression).kind != OpDecoratorKind::NotOp;
    }

    // 约束表达式是否**就是** `Self` 原子（允许括号包裹：`(Self)`）。
    inline bool opIsSelfConstraint(const AST &expression)
    {
        const AST *node = &expression;
        while (opIsExpNode(*node) && static_cast<CommonExpId>(node->subId) == CommonExpId::SubExp)
        {
            const std::vector<const AST *> children = opAstChildren(*node);
            if (children.size() != 1)
                return false;
            node = children[0];
        }
        return opIsExpNode(*node) && static_cast<CommonExpId>(node->subId) == CommonExpId::Self;
    }
} // namespace biuc

#endif // BIUC_OP_HPP
