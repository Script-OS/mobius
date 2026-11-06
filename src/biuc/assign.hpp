#ifndef BIUC_ASSIGN_HPP
#define BIUC_ASSIGN_HPP

// 赋值语句（docs/grammar/assign.md）：`= `左侧是赋值目标、右侧是被赋的值。
//
// 产生式（macro stmt 表示法，见 docs/grammar/assign.md §1 与 macro.md §2.5；RuleKey
// 第二段 == 产生式名）：
//   macro stmt assignStmt None commonExp + Symbol("=") + commonExp
//
// 三条赋值通路（docs/grammar/assign.md §3；目标形态在**转 $IR 后**由代码生成判定）：
//   目标 = Var       → 向变量赋值（该变量带 const 约束 → 编译期报错）
//   目标 = Member    → 转为 biu_set（按名字写成员）
//   其它             → 目标求值结果若是 ref 则经 setter 赋值；不是 ref / setter 无效
//                      → 运行期报错（ops.h §11 的 biu_ref_assign）
//
// 装配入口 initAssignStmt 在 CompileContext::CompileContext 中于 initVarsStmt **之后**、
// initImportsStmt **之前**调用：BlockRule::parse 按子规则**逆序**匹配，故赋值语句在
// `expression-stmt` 之前被尝试（`a = 1` 必须先试赋值，否则表达式语句在 `=` 处失败）；
// `let` / `const` / `macro` / `import` / `pass` 首 token 是关键字、与本规则不重叠。
// test/grammar_test_util.hpp 的 makeStandardBlock 同步调用（装配双点纪律）。
//
// 为什么 `=` 不会与表达式文法冲突：`=` **不是** commonExp 的运算符（opTable 无 `=`），
// 普通表达式解析到 `=` 处自然停住；`==` 是 commonExp 层的比较运算符，会被完整吃掉，
// 因此 `a == b` 仍归 expression-stmt（赋值规则因「下一个 token 不是 `=`」失败回退）。
// commonExp 里唯一的 `Identifier '=' commonExp` 只出现在**列表槽位**（FuncCall / TypeSpec
// 的具名实参，exp.hpp 的 namedValue），与语句层无关。
//
// 三阶段回调（docs/compile.md §5）：
//   * SemanticCheck —— 结构校验（根节点须是 3 子节点 SeqNode，且中位是 `Symbol("=")`）。
//   * VarRegister  —— **不设置**：赋值不引入新名字。
//   * SyntaxConvert —— 就地转换为 $IR/assign（返回 1 个节点 → convertNode 原位替换）。

#include "exp.hpp"   // normalizeCommonExpVarLike（VarLike 节点规整）
#include "ref.hpp"   // normalizeRefExp（refExp 组件规整）
#include "parser.hpp"
#include "transform.hpp"

#include <optional>
#include <set>
#include <string>
#include <vector>

namespace biuc
{
    struct CompileContext; // 完整定义见 compile.hpp

    // 一条赋值语句的解析结果（两个子表达式都必存在——文法上 `commonExp + "=" + commonExp`）
    struct AssignStmtInfo
    {
        const AST *target = nullptr; // 等号左侧：赋值目标
        const AST *value = nullptr;  // 等号右侧：被赋的值
    };

    // 语句节点 → 唯一子节点（StmtRule 把 rootNode 的解析结果放进 subNodes[0]）
    inline const AST *assignSeqOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 根 SeqNode 的形状固定为 [目标 AST, '=' token, 值 AST]，顺序不可换（目标在左）。
    inline std::optional<AssignStmtInfo> assignStmtInfo(const AST &stmt)
    {
        const AST *seq = assignSeqOf(stmt);
        if (seq == nullptr || seq->subNodes.size() != 3)
            return std::nullopt;
        if (!std::holds_alternative<AST>(seq->subNodes[0]) ||
            !std::holds_alternative<TokenStream::Token>(seq->subNodes[1]) ||
            !std::holds_alternative<AST>(seq->subNodes[2]))
            return std::nullopt;
        const TokenStream::Token &eq = std::get<TokenStream::Token>(seq->subNodes[1]);
        if (eq.type != Tokenizer::TokenType::Symbol || eq.data != u8"=")
            return std::nullopt;
        AssignStmtInfo info;
        info.target = &std::get<AST>(seq->subNodes[0]);
        info.value = &std::get<AST>(seq->subNodes[2]);
        return info;
    }

    inline void initAssignStmt(BlockRule::Ptr &commonBlock,
                               const Expression::Ptr &commonExp,
                               std::shared_ptr<std::set<std::u8string>> &keywords,
                               std::vector<TransformRule> &transforms)
    {
        (void)keywords; // 赋值语句不新增关键字（`=` 是符号）

        // macro stmt assignStmt None commonExp + Symbol("=") + commonExp
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"assignStmt"},
            0,
            SeqNode{{
                commonExp,
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"="},
                commonExp,
            }},
            nullptr));

        // ---- SemanticCheck：结构校验 ----
        auto assignSemanticCheck = [](CompileContext &, AST &node) {
            if (!assignStmtInfo(node).has_value())
                throw error(*node.filename, node.position, "赋值语句结构非法");
        };

        // ---- SyntaxConvert：就地转换为 $IR/assign（返回 1 个节点 → 原位置替换）----
        // $IR/assign 直接带两个表达式子节点（与 $IR/exp 同款，不加载荷包装）：
        //   subNodes[0] = 目标表达式、subNodes[1] = 值表达式。
        // 表达式仍属 builtin 规则集（builtin/expression-stmt，subId = CommonExpId）——
        // 代码生成经 irLowerExp 直接降级。VarLike 节点（`(...)` / `{... -> ...}`）与
        // refExp 组件节点在此规整（与 $IR/exp / $IR/var_* 同一组 helper）。
        auto assignSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = assignStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "赋值语句结构非法");

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"assign"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            for (const AST *part : {info->target, info->value})
            {
                AST copy = *part;
                copy.parent = nullptr; // 父链由后续 linkParents 重建
                normalizeCommonExpVarLike(copy);
                normalizeRefExp(copy);
                ir.subNodes.push_back(std::move(copy));
            }
            return {std::move(ir)};
        };

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"assignStmt"},
            assignSemanticCheck, std::nullopt, std::nullopt, std::nullopt, assignSyntaxConvert});
    }
} // namespace biuc

#endif // BIUC_ASSIGN_HPP
