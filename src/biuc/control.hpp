#ifndef BIUC_CONTROL_HPP
#define BIUC_CONTROL_HPP

// 条件控制语句 if / elif / else（docs/grammar/if.md）：三条 category = 2 的语句规则，
// 注册在 commonBlock 里，由 BlockCategory 阶段的分组（block_category.hpp）把连续的
// if-elif-else 打包成一个分组 block，再由本文件的语法转换把它降级成 `$IR/if`。
//
// ---- 文法（macro stmt 形式，docs/grammar/if.md §1）----
//   macro stmt ifStmt   commonBlock Keyword("if")   + commonExp
//   macro stmt elifStmt commonBlock Keyword("elif") + commonExp
//   macro stmt elseStmt commonBlock Keyword("else")
// 三条规则的 subBlock 都是 **commonBlock 自身**（自递归）——语句体是缩进子块，
// 因此 if 可以任意嵌套，子块里可以出现任何 commonBlock 语句。
//
// ---- 分组属性（parser.hpp 的 StmtAttr，docs/compile.md §5.3）----
//   ifStmt   category = 2, head = true,  next = false, tail = false
//   elifStmt category = 2, head = false, next = true,  tail = false
//   elseStmt category = 2, head = false, next = true,  tail = true
// 三旗标如何合成 if-elif-else（详见 docs/compile.md §5.3.2 / docs/grammar/if.md §3）：
//   * head = false（elif / else）→ 不能作分组第一条：`elif` / `else` 前面没有 `if`
//     时报「第一条语句不允许作为开头」；
//   * next = false（if）→ 不能并入已有分组：连续两个 `if` 各自成组（每个 if 链独立）；
//   * tail = true（else）→ 分组封口：`else` 之后再来 `elif` / `else` 会另起分组，再因
//     head = false 报错 —— 恰好覆盖「两个 else」「else 之后又 elif」两种非法写法。
//
// ---- 语法转换（→ $IR，docs/compile.md §3）----
//   builtin/ifStmt   → $IR/if_branch{ $IR/if_cond{ <条件表达式> }, $IR/if_body{ <体语句…> } }
//   builtin/elifStmt → 同上
//   builtin/elseStmt → $IR/if_branch{ $IR/if_body{ <体语句…> } }        （无条件）
// 随后 `builtin/commonBlock` 的 SyntaxConvert（compile.hpp）把分组 block（subId != 0）
// 组装成 `$IR/if{ $IR/if_branch… }`（见 irMakeIfFromGroup）。
//
// 顺序上的两个关键点：
//   1) 本文件的规则在 compile.hpp ctor 里**最后**注册 → 其 SyntaxConvert **最先**应用
//      （应用顺序 = 注册逆序），所以分组组装（`builtin/commonBlock`，注册早 → 应用晚）
//      看到的子节点已经是 `$IR/if_branch`；
//   2) convertNode 是后序递归 → 内层语句先转换，故嵌套 if 与体语句（let / 赋值 /
//      表达式语句）都会在各自的轮次被正确降级。
//
// 语句体里可以出现 `let` / `const` / 赋值 / 表达式语句 / 嵌套 if：体块被展平进
// `$IR/if_body`，其中的语句保持原规则名，等待后续 SyntaxConvert 轮次。分支体内的变量
// 落**本函数栈帧**（不进模块 closure），见 mlir_gen.hpp 的 irGenerateIf / var.md §2。

#include "block_category.hpp" // stmtRuleName（报错文案用的规则名）
#include "exp.hpp"            // normalizeCommonExpVarLike
#include "parser.hpp"
#include "ref.hpp"            // normalizeRefExp
#include "transform.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace biuc
{
    struct CompileContext;

    // 一条控制语句的解析结果（cond 对 else 分支为 nullptr）。
    // 模板化以便同时提供 const / 非 const 两种视图（语法转换在拷贝上就地搬移子树）。
    template <typename Node>
    struct ControlInfoT
    {
        std::u8string kind;   // ifStmt / elifStmt / elseStmt
        bool hasCond = false; // else 分支为 false
        Node *cond = nullptr; // 条件表达式子树
        Node *body = nullptr; // 语句体子块（builtin/commonBlock）
    };

    using ControlStmtInfo = ControlInfoT<const AST>;

    // 语句的子节点里所有 AST（跳过 token）
    inline std::vector<AST *> controlAstParts(AST &stmt)
    {
        std::vector<AST *> out;
        for (auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    inline std::vector<const AST *> controlAstParts(const AST &stmt)
    {
        std::vector<const AST *> out;
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    inline bool controlIsRule(const AST &node, const std::u8string &name)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET && std::get<1>(node.rule) == name;
    }

    // 语句 → 结构信息。非控制语句 / 结构不完整 → nullopt。
    // 判别依据：
    //   * rootNode 的解析结果（rule 为空）是第一个非子块 AST 子节点；
    //   * 条件 = rootNode 结果里**最后一个** AST 子节点（SeqNode{Keyword, commonExp}）；
    //   * 语句体 = 最后一个 rule 为 builtin/commonBlock 的 AST 子节点。
    template <typename Node>
    inline std::optional<ControlInfoT<Node>> controlInfoOf(Node &stmt)
    {
        if (std::get<0>(stmt.rule) != BUILTIN_RULE_SET)
            return std::nullopt;
        const std::u8string &name = std::get<1>(stmt.rule);
        const bool isIf = name == u8"ifStmt";
        const bool isElif = name == u8"elifStmt";
        const bool isElse = name == u8"elseStmt";
        if (!isIf && !isElif && !isElse)
            return std::nullopt;

        ControlInfoT<Node> info;
        info.kind = name;
        Node *root = nullptr;
        for (Node *part : controlAstParts(stmt))
        {
            if (controlIsRule(*part, u8"commonBlock"))
                info.body = part;
            else if (root == nullptr)
                root = part;
        }
        if (info.body == nullptr)
            return std::nullopt; // 缺语句体
        if (isElse)
            return info; // else 无条件
        if (root == nullptr)
            return std::nullopt;
        Node *cond = nullptr;
        for (Node *part : controlAstParts(*root))
            cond = part; // 取最后一个 AST 子节点
        if (cond == nullptr)
            return std::nullopt; // 缺条件
        info.hasCond = true;
        info.cond = cond;
        return info;
    }

    inline std::optional<ControlStmtInfo> controlStmtInfo(const AST &stmt)
    {
        return controlInfoOf(stmt);
    }

    // 规则名 → 报错用的关键字（if / elif / else）
    inline std::string controlKeywordOf(const AST &stmt)
    {
        const std::u8string &name = std::get<1>(stmt.rule);
        if (name == u8"ifStmt")
            return "if";
        if (name == u8"elifStmt")
            return "elif";
        return "else";
    }

    // 结构非法时的统一报错文案（if 语句结构非法 / elif … / else …）
    [[noreturn]] inline void controlThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position, controlKeywordOf(stmt) + " 语句结构非法");
    }

    // ---- $IR 形状访问器（mlir_exp / mlir_gen / 本文件共用）----

    // $IR/if 的分支（源码顺序）
    inline std::vector<const AST *> irIfBranches(const AST &ifNode)
    {
        std::vector<const AST *> out;
        for (const auto &sub : ifNode.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    // 分支的条件表达式；else 分支（无 $IR/if_cond）→ nullptr
    inline const AST *irIfCondOf(const AST &branch)
    {
        for (const auto &sub : branch.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (std::get<0>(part.rule) != IR_RULE_SET || std::get<1>(part.rule) != u8"if_cond")
                continue;
            for (const auto &expr : part.subNodes)
                if (std::holds_alternative<AST>(expr))
                    return &std::get<AST>(expr);
        }
        return nullptr;
    }

    // 分支的语句体载体（$IR/if_body）；缺失 → 抛 error
    inline const AST &irIfBodyOf(const AST &branch)
    {
        for (const auto &sub : branch.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (std::get<0>(part.rule) == IR_RULE_SET && std::get<1>(part.rule) == u8"if_body")
                return part;
        }
        throw error(*branch.filename, branch.position, "generateIR：$IR/if_branch 缺少 $IR/if_body 子节点");
    }

    // 分组 block → $IR/if（compile.hpp 的 builtin/commonBlock syntaxConvert 调用）。
    // 分组 block（subId = 分组编号）的子节点此时应已全部降级为 $IR/if_branch（本文件的
    // SyntaxConvert 先应用）；否则说明分组里混入了其它分组语句 → 明确报错。
    inline AST irMakeIfFromGroup(const AST &group)
    {
        AST ifNode;
        ifNode.rule = RuleKey{std::u8string(IR_RULE_SET), u8"if"};
        ifNode.subId = 0;
        ifNode.filename = group.filename;
        ifNode.position = group.position;

        std::vector<AST> branches;
        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            AST branch = std::get<AST>(sub);
            if (std::get<0>(branch.rule) != IR_RULE_SET || std::get<1>(branch.rule) != u8"if_branch")
                throw error(*branch.filename, branch.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载控制流分支语句（docs/grammar/if.md §3），实际为：" +
                                stmtRuleName(branch.rule));
            branch.parent = nullptr; // 父链由后续 linkParents 重建
            branches.push_back(std::move(branch));
        }
        if (branches.empty())
            throw error(*group.filename, group.position,
                        "分组 block（category = " + std::to_string(group.subId) + "）没有任何分支语句");
        // else 分支（无条件）只能是最后一个
        for (size_t i = 0; i + 1 < branches.size(); ++i)
            if (irIfCondOf(branches[i]) == nullptr)
                throw error(*branches[i].filename, branches[i].position,
                            "else 分支必须是 if 链的最后一个分支（docs/grammar/if.md §3）");

        for (auto &branch : branches)
            ifNode.subNodes.push_back(std::move(branch));
        return ifNode;
    }

    // 条件表达式 = commonExp **去掉 Range 二元运算符（`:`）**。
    //
    // 为什么必须去掉：`:` 在 commonExp 里是最低优先级（层 13）的二元 Range 运算符，
    // 而语句块的 `:`（`StmtRule::parse` 在 rootNode 之后要求 `: EOL`）用的是同一个
    // token。若条件用完整的 commonExp，`if cond:` 会把 `cond` 后面那个 `:` 当成 Range
    // 并要求右操作数，行尾 EOL 使整条表达式失败 → `if` 语句根本不成立。
    //
    // 因此条件用「去掉 Range 层」的表达式：`if` / `elif` 的 `:` 直接交给语句规则。
    // 代价是**条件里不能裸写 Range**（`if a:b:` 不成立）；需要 Range 时加括号——
    // 层 0 的 `( … )` 走的是完整的 commonExp，所以 `if (a:b):` 正常（docs/grammar/if.md §1）。
    inline Expression::Ptr makeCondExp(const Expression::Ptr &commonExp)
    {
        auto cond = std::make_shared<Expression>();
        cond->rule = commonExp->rule;
        cond->wordMap = commonExp->wordMap;
        cond->wordTypes = commonExp->wordTypes;
        cond->opTable = commonExp->opTable;
        for (auto &level : cond->opTable)
            level.erase(std::remove_if(level.begin(), level.end(),
                                       [](const Expression::OpDesc &op) {
                                           if (op.type != Expression::OpType::Binary)
                                               return false;
                                           if (op.subRule.type() != typeid(TokenNode))
                                               return false;
                                           return std::any_cast<TokenNode>(op.subRule).specValue == u8":";
                                       }),
                        level.end());
        return cond;
    }

    // ---- 装配入口（compile.hpp ctor 与 test/grammar_test_util.hpp 双点同步）----

    inline void initControlStmt(BlockRule::Ptr &commonBlock,
                                const Expression::Ptr &commonExp,
                                std::shared_ptr<std::set<std::u8string>> &keywords,
                                std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"if");
        keywords->insert(u8"elif");
        keywords->insert(u8"else");
        // if / elif 的条件表达式：commonExp 去掉 Range（`:` 归语句块，见 makeCondExp）
        const Expression::Ptr condExp = makeCondExp(commonExp);

        // macro stmt ifStmt commonBlock Keyword("if") + commonExp（缩进子块自递归）
        auto ifRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"ifStmt"},
            2,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"if"},
                condExp,
            }},
            commonBlock);
        ifRule->attr = StmtAttr{2, /*head=*/true, /*next=*/false, /*tail=*/false, /*tailable=*/true};

        // macro stmt elifStmt commonBlock Keyword("elif") + commonExp
        auto elifRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"elifStmt"},
            2,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"elif"},
                condExp,
            }},
            commonBlock);
        elifRule->attr = StmtAttr{2, /*head=*/false, /*next=*/true, /*tail=*/false, /*tailable=*/true};

        // macro stmt elseStmt commonBlock Keyword("else")
        auto elseRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"elseStmt"},
            2,
            TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"else"},
            commonBlock);
        elseRule->attr = StmtAttr{2, /*head=*/false, /*next=*/true, /*tail=*/true, /*tailable=*/true};

        commonBlock->subRules.push_back(ifRule);
        commonBlock->subRules.push_back(elifRule);
        commonBlock->subRules.push_back(elseRule);

        // ---- SemanticCheck：结构校验 ----
        auto controlSemanticCheck = [](CompileContext &, AST &node) {
            if (!controlStmtInfo(node).has_value())
                controlThrowBadShape(node);
        };

        // ---- SyntaxConvert：语句 → $IR/if_branch ----
        auto controlSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            // 在整条语句的拷贝上取材：体块语句要原样搬进 $IR/if_body
            AST work = node;
            work.parent = nullptr;
            auto info = controlInfoOf(work);
            if (!info.has_value())
                controlThrowBadShape(work);

            AST branch;
            branch.rule = RuleKey{std::u8string(IR_RULE_SET), u8"if_branch"};
            branch.subId = 0;
            branch.filename = work.filename;
            branch.position = work.position;

            if (info->hasCond)
            {
                AST condNode;
                condNode.rule = RuleKey{std::u8string(IR_RULE_SET), u8"if_cond"};
                condNode.subId = 0;
                condNode.filename = info->cond->filename;
                condNode.position = info->cond->position;
                AST cond = std::move(*info->cond);
                cond.parent = nullptr;
                normalizeCommonExpVarLike(cond);
                normalizeRefExp(cond); // 条件里不会出现 ref，调用保持与 var.hpp 同款规整
                condNode.subNodes.push_back(std::move(cond));
                branch.subNodes.push_back(std::move(condNode));
            }

            AST bodyNode;
            bodyNode.rule = RuleKey{std::u8string(IR_RULE_SET), u8"if_body"};
            bodyNode.subId = 0;
            bodyNode.filename = info->body->filename;
            bodyNode.position = info->body->position;
            for (auto &sub : info->body->subNodes)
            {
                if (!std::holds_alternative<AST>(sub))
                    continue; // 子块里只有语句 AST（token 不会出现）
                AST &stmt = std::get<AST>(sub);
                stmt.parent = nullptr; // 父链由后续 linkParents 重建
                bodyNode.subNodes.push_back(std::move(stmt));
            }
            branch.subNodes.push_back(std::move(bodyNode));
            return {std::move(branch)};
        };

        for (const auto &rule : {ifRule, elifRule, elseRule})
            transforms.push_back(TransformRule{
                rule->rule,
                controlSemanticCheck,
                std::nullopt,
                std::nullopt,
                std::nullopt,
                controlSyntaxConvert,
            });
    }
} // namespace biuc

#endif // BIUC_CONTROL_HPP
