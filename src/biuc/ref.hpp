#ifndef BIUC_REF_HPP
#define BIUC_REF_HPP

// ref 表达式组件（docs/grammar/ref.md）：`ref(getter, setter)` / `ref(x)`（成员目标
// `ref(a.b)` 在降级时构造成员引用）。
// **组件，不是语句**——它只提供一颗可复用的表达式文法节点（makeRefExp），由宿主
// 语句在需要的位置接进来；宿主是 letStmt / constStmt 的**初始化槽**与 returnStmt
// 的取值槽（var.md §1、return.md §2，槽位 = `refExp / commonExp`）。不注册 StmtRule、
// 不产生语句节点。
//
// 产生式（ref.md §1，逐字对应需求表述；`?` = 0 或 1 次 ≡ `(0, 1)`）：
//   refExp = Keyword("ref") + Symbol("(") + commonExp + (Symbol(",") + commonExp)? + Symbol(")")
//
// 语义（ref.md §2）：
//   * 2 参数 —— 新建 biu_ref 对象，两个成员分别是 getter / setter 的求值结果。
//   * 1 参数 —— 一般表达式按「保持 ref 结构」求值，结果必须确实是 biu_ref，否则
//     **运行时报错**（biu_ref_check）；成员访问目标则调用 biu_member_ref_new 构造
//     新的成员引用（ref.md §2.2/§4.2）。
//
// `ref` 是**保留关键字**（subtype = KeywordTokenId）：这是文法可判定的前提——
// 否则 `ref(a, b)` 会被 commonExp 的 {Word, IdentifierTokenId} 通配当成普通的
// `FuncCall{Var(ref), …}` 吃掉。
//
// AST 形状：SelectNode 的两个分支返回各自子规则的解析结果，故成功的 refExp 节点是
// **无 rule、无 subId** 的 SeqNode 结果（与 VarLike 的 `(expr)` / `{… -> …}` 同一处
// 境）。求值降级要求节点有身份，因此在转 $IR 时由 normalizeRefExp 规整为
// `builtin/expression-stmt` + subId = CommonExpId::Ref（与 normalizeCommonExpVarLike
// 同款做法，不发明新机制）。规整后 subNodes = [getter, setter?]，标点与可选组包装
// 全部剥掉。

#include "exp.hpp" // CommonExpId / normalizeCommonExpVarLike
#include "parser.hpp"

#include <memory>
#include <set>
#include <string>

namespace biuc
{
    // refExp 组件节点（供 letStmt / constStmt 的初始化槽使用）。
    //
    // 返回的表达式**自带 commonExp 回退分支**（SelectNode 第一分支 = ref(...)，
    // 第二分支 = commonExp）——即槽位语义 `refExp / commonExp`。之所以把回退放在
    // 这里而不是把 refExp 主体做成「ref(...) / commonExp」，是为了让 refExp 本体
    // 与需求给的产生式**逐字一致**（ref.md §1）。
    //
    // 副作用：把 `ref` 插入 keywordSet（保留关键字，ref.md §1）。宿主语句只需调用
    // 本函数即可，不必自己登记关键字。
    inline std::any makeRefExp(const Expression::Ptr &commonExp,
                               std::shared_ptr<std::set<std::u8string>> &keywords)
    {
        keywords->insert(u8"ref");
        auto commaExpGroup = RepeatNode{
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                commonExp,
            }},
            0, 1};
        auto refCall = SeqNode{{
            TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"ref"},
            TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
            commonExp,
            commaExpGroup,
            TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
        }};
        return SelectNode{{
            refCall,
            commonExp, // 槽位回退分支（ref 是关键字 → 两支互斥，顺序无关）
        }};
    }

    // refExp 节点规整（转 $IR 时调用，逐节点递归）：无 rule 且首 token 是关键字
    // `ref` 的组合子节点 → `builtin/expression-stmt` + subId = CommonExpId::Ref，
    // subNodes 只留 [getter, setter?]。其余节点（含已成形节点、非 ref 起首的组合子
    // 节点）原样返回。
    inline void normalizeRefExp(AST &node)
    {
        for (auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                normalizeRefExp(std::get<AST>(sub));
        if (!std::get<0>(node.rule).empty() || !std::get<1>(node.rule).empty())
            return; // 已成形（原子 / 后缀 / 前缀 / 二元 / SubExp / FuncType）：无需规整
        if (node.subNodes.empty() || !std::holds_alternative<TokenStream::Token>(node.subNodes[0]))
            return;
        const TokenStream::Token &head = std::get<TokenStream::Token>(node.subNodes[0]);
        if (head.type != Tokenizer::TokenType::Word || head.subtype != KeywordTokenId ||
            head.data != u8"ref")
            return;

        // 形状（makeRefExp 的 SeqNode）：['ref', '(', getter, 逗号组, ')']。
        // 逗号组是 RepeatNode 结果：0 个 SeqNode（1 参数）或 1 个 SeqNode{[',', setter]}。
        std::vector<ASTSub> args;
        if (node.subNodes.size() >= 3 && std::holds_alternative<AST>(node.subNodes[2]))
            args.push_back(std::move(std::get<AST>(node.subNodes[2])));
        if (node.subNodes.size() >= 4 && std::holds_alternative<AST>(node.subNodes[3]))
        {
            AST &group = std::get<AST>(node.subNodes[3]);
            if (!group.subNodes.empty() && std::holds_alternative<AST>(group.subNodes[0]))
            {
                AST &seq = std::get<AST>(group.subNodes[0]);
                if (!seq.subNodes.empty() && std::holds_alternative<AST>(seq.subNodes.back()))
                    args.push_back(std::move(std::get<AST>(seq.subNodes.back())));
            }
        }
        node.rule = RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"};
        node.subId = static_cast<size_t>(CommonExpId::Ref);
        node.subNodes = std::move(args);
        for (auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                std::get<AST>(sub).parent = nullptr; // 父链由后续 linkParents 重建
    }
}

#endif // BIUC_REF_HPP
