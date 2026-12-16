#ifndef BIUC_LOOP_HPP
#define BIUC_LOOP_HPP

// 循环 / 块区域控制语句（docs/grammar/loop.md）：while / for / block / label /
// break / continue 六条语句规则，注册在 commonBlock 里。
//
// ---- 文法（macro stmt 形式，docs/grammar/loop.md §1）----
//   macro stmt whileStmt    commonBlock Keyword("while") + condExp
//   macro stmt forStmt      commonBlock Keyword("for") + Identifier() + Keyword("in") + condExp
//   macro stmt blockStmt    commonBlock Keyword("block")
//   macro stmt labelStmt    None Symbol("~>") + Identifier()
//   macro stmt breakStmt    None Keyword("break") + Identifier()(0, 1)
//   macro stmt continueStmt None Keyword("continue") + Identifier()(0, 1)
// 前三条的 subBlock 是 commonBlock 自身（自递归）→ 语句体是缩进子块、可任意嵌套；
// 后三条没有子块。`condExp` 复用 control.hpp 的 makeCondExp（commonExp 去掉二元 Range：
// `:` 归语句块，见 docs/grammar/if.md §1.1）。
//
// ---- 分组属性（parser.hpp 的 StmtAttr，docs/compile.md §5.3）----
//   whileStmt / forStmt / blockStmt   category = 3, head = next = tail = true, tailable = true
//   labelStmt                         category = 3, head = true, next = false,
//                                     tail = false, tailable = false
//   breakStmt / continueStmt          category = 0（不参与分组）
// 三个旗标如何把「标签 + 循环」打成一组（详见 docs/grammar/loop.md §3）：
//   * next = false（label）→ 标签**自成一组**，不能被并进前一个分组；
//   * tail = true（循环）→ 循环**封口**：一组里最多一个循环，后续语句另起分组；
//   * tailable = false（label）→ 标签**不能是分组末条**：`~> L` 后面必须有循环/块，
//     否则 block-category 阶段就报「不允许作为结尾出现」。
// 因此分组恒为 `[label?, loop]`，由 irMakeLoopFromGroup 再组装成 `$IR/loop`。
//
// ---- $IR（两跳，与 if 同构）----
// 第一跳（语句自身的 SyntaxConvert，注册在 commonBlock 之后 → 应用更早）：
//   whileStmt → $IR/loop_while{ $IR/loop_cond{cond}, $IR/loop_body{语句…} }
//   forStmt   → $IR/loop_for{ $IR/loop_var{名}, $IR/loop_iterable{exp}, $IR/loop_body{…} }
//   blockStmt → $IR/loop_block{ $IR/loop_body{…} }
//   labelStmt → $IR/loop_label{名}
//   breakStmt → $IR/break{名?}     continueStmt → $IR/continue{名?}
// 第二跳（builtin/commonBlock 的 subId == 3 分组）→ 展平成
//   $IR/loop(subId: 1=while / 2=for / 3=block) { $IR/loop_label?, $IR/loop_cond?,
//                                               $IR/loop_var?, $IR/loop_iterable?, $IR/loop_body }
//
// break / continue 的**目标解析在代码生成阶段**（mlir_gen.hpp 的 irGenerateBreak /
// irGenerateContinue：需要每函数独立的循环栈），本文件只做结构与名字提取。

#include "block_category.hpp" // stmtRuleName（报错文案用的规则名）
#include "control.hpp"        // makeCondExp / controlAstParts 的同类实现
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

    // $IR/loop 的 subId：区域种类（docs/grammar/loop.md §2）
    enum class LoopKind : size_t
    {
        While = 1, // 先校验条件，为真则执行体，回到条件
        For = 2,   // 迭代协议循环（docs/grammar/iter.md）
        Block = 3, // 一次性块区域（等价 do ... while(0)）
    };

    // 一条循环类语句的解析结果（模板化以同时提供 const / 非 const 视图）
    template <typename Node>
    struct LoopStmtInfoT
    {
        std::u8string kind;    // whileStmt / forStmt / blockStmt / labelStmt / breakStmt / continueStmt
        bool hasCond = false;  // while 条件 / for 迭代对象表达式
        Node *cond = nullptr;  // 条件或迭代对象表达式子树
        Node *body = nullptr;  // 语句体子块（builtin/commonBlock）
        std::u8string name;    // for 的迭代变量名 / label·break·continue 的标签名
        Tokenizer::CodePosition namePosition; // 名字 token 的源码位置
    };

    using LoopStmtInfo = LoopStmtInfoT<const AST>;

    // ---- 结构提取 ----

    inline bool loopIsRule(const AST &node, const std::u8string_view set, const std::u8string_view name)
    {
        return std::u8string_view(std::get<0>(node.rule)) == set &&
               std::u8string_view(std::get<1>(node.rule)) == name;
    }

    // 子树内全部 token 文本（深度优先、源码顺序）。label / for / break / continue 的
    // 名字都取「第 2 个 token」，用统一的取法比逐层拆 SeqNode / RepeatNode 稳。
    inline void loopCollectTokens(const AST &node, std::vector<std::u8string> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(std::get<TokenStream::Token>(sub).data);
            else if (std::holds_alternative<AST>(sub))
                loopCollectTokens(std::get<AST>(sub), out);
        }
    }

    inline std::vector<std::u8string> loopTokens(const AST &node)
    {
        std::vector<std::u8string> out;
        loopCollectTokens(node, out);
        return out;
    }

    inline void loopCollectTokenNodes(const AST &node, std::vector<const TokenStream::Token *> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(&std::get<TokenStream::Token>(sub));
            else if (std::holds_alternative<AST>(sub))
                loopCollectTokenNodes(std::get<AST>(sub), out);
        }
    }

    // 语句 → 结构信息。非循环类语句 / 结构不完整 → nullopt。
    //   * 语句体 = 唯一一个 rule 为 builtin/commonBlock 的 AST 子节点（前三条语句）；
    //   * rootNode 结果 = 第一个非子块 AST 子节点；
    //   * 条件 / 迭代对象 = rootNode 结果里最后一个（也是唯一一个）AST 子节点；
    //   * 名字 = 子树 token 序列的第 2 项（label / for / break / continue）。
    template <typename Node>
    inline std::optional<LoopStmtInfoT<Node>> loopInfoOf(Node &stmt)
    {
        if (std::get<0>(stmt.rule) != BUILTIN_RULE_SET)
            return std::nullopt;
        const std::u8string &ruleName = std::get<1>(stmt.rule);
        const bool isWhile = ruleName == u8"whileStmt";
        const bool isFor = ruleName == u8"forStmt";
        const bool isBlock = ruleName == u8"blockStmt";
        const bool isLabel = ruleName == u8"labelStmt";
        const bool isBreak = ruleName == u8"breakStmt";
        const bool isContinue = ruleName == u8"continueStmt";
        if (!isWhile && !isFor && !isBlock && !isLabel && !isBreak && !isContinue)
            return std::nullopt;

        LoopStmtInfoT<Node> info;
        info.kind = ruleName;

        Node *root = nullptr;
        for (Node *part : controlAstParts(stmt))
        {
            if (loopIsRule(*part, BUILTIN_RULE_SET, u8"commonBlock"))
                info.body = part;
            else if (root == nullptr)
                root = part;
        }
        // block 的 rootNode 是**单个关键字 token**（不是 SeqNode）→ 没有 AST 子节点，
        // 其余五条语句的 rootNode 结果都是 AST（SeqNode / RepeatNode 容器）。
        if (!isBlock && root == nullptr)
            return std::nullopt;

        const std::vector<std::u8string> tokens = loopTokens(stmt);
        if (isLabel || isFor || isBreak || isContinue)
        {
            if (tokens.size() < 2 && !isBreak && !isContinue)
                return std::nullopt; // label / for 必须有名字
            std::vector<const TokenStream::Token *> tokenNodes;
            loopCollectTokenNodes(stmt, tokenNodes);
            if (tokens.size() >= 2 && tokenNodes.size() >= 2)
            {
                info.name = tokenNodes[1]->data;
                info.namePosition = tokenNodes[1]->position;
            }
        }
        if (isLabel || isBreak || isContinue)
            return info; // 无子块、无条件
        if (info.body == nullptr)
            return std::nullopt; // 缺语句体
        if (isBlock)
            return info; // block 无条件
        // while / for：条件（或迭代对象）是 rootNode 结果里唯一的 AST 子节点
        Node *expr = nullptr;
        for (Node *part : controlAstParts(*root))
            expr = part; // 取最后一个
        if (expr == nullptr)
            return std::nullopt;
        info.hasCond = true;
        info.cond = expr;
        return info;
    }

    inline std::optional<LoopStmtInfo> loopStmtInfo(const AST &stmt)
    {
        return loopInfoOf(stmt);
    }

    // 规则名 → 报错用的关键字
    inline std::string loopKeywordOf(const AST &stmt)
    {
        const std::u8string &name = std::get<1>(stmt.rule);
        if (name == u8"whileStmt")
            return "while";
        if (name == u8"forStmt")
            return "for";
        if (name == u8"blockStmt")
            return "block";
        if (name == u8"labelStmt")
            return "~>（标签）";
        if (name == u8"breakStmt")
            return "break";
        return "continue";
    }

    [[noreturn]] inline void loopThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position, loopKeywordOf(stmt) + " 语句结构非法");
    }

    // ---- $IR 节点构造 ----

    // 单 token（名字）载荷节点：$IR/loop_var / $IR/loop_label / $IR/break / $IR/continue
    inline AST loopMakeNameNode(const std::u8string_view ruleName, const AST &from,
                                const std::u8string &name, const Tokenizer::CodePosition &position)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), std::u8string(ruleName)};
        node.subId = 0;
        node.filename = from.filename;
        node.position = position;
        node.subNodes.push_back(TokenStream::Token{
            .type = Tokenizer::TokenType::Word,
            .subtype = IdentifierTokenId,
            .position = position,
            .data = name,
        });
        return node;
    }

    // 包一层表达式的载荷节点：$IR/loop_cond / $IR/loop_iterable。
    // 表达式仍属 builtin 规则集，代码生成经 irLowerExp 直接降级；VarLike / ref 组件
    // 在此规整（与 var.hpp / control.hpp 同一套 helper）。
    inline AST loopMakeExprNode(const std::u8string_view ruleName, const AST &from, AST expression)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), std::u8string(ruleName)};
        node.subId = 0;
        node.filename = expression.filename;
        node.position = expression.position;
        expression.parent = nullptr; // 父链由后续 linkParents 重建
        normalizeCommonExpVarLike(expression);
        normalizeRefExp(expression);
        node.subNodes.push_back(std::move(expression));
        return node;
    }

    // 语句体子块 → $IR/loop_body（子块包装层被**展平**：体语句保持原规则名，
    // 由后续 SyntaxConvert 轮次各自降级）
    inline AST loopMakeBodyNode(const AST &body)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), u8"loop_body"};
        node.subId = 0;
        node.filename = body.filename;
        node.position = body.position;
        for (const auto &sub : body.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue; // 子块里只有语句 AST（token 不会出现）
            AST stmt = std::get<AST>(sub);
            stmt.parent = nullptr; // 父链由后续 linkParents 重建
            node.subNodes.push_back(std::move(stmt));
        }
        return node;
    }

    // ---- $IR 形状访问器（mlir_exp / mlir_gen / 本文件共用）----

    inline size_t irLoopKindOf(const AST &loop)
    {
        return loop.subId;
    }

    inline const AST *irLoopPartOf(const AST &loop, const std::u8string_view ruleName)
    {
        for (const auto &sub : loop.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (loopIsRule(part, IR_RULE_SET, ruleName))
                return &part;
        }
        return nullptr;
    }

    inline const AST *irLoopCondOf(const AST &loop)
    {
        const AST *cond = irLoopPartOf(loop, u8"loop_cond");
        if (cond == nullptr)
            return nullptr;
        for (const auto &sub : cond->subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    inline const AST *irLoopIterableOf(const AST &loop)
    {
        const AST *expr = irLoopPartOf(loop, u8"loop_iterable");
        if (expr == nullptr)
            return nullptr;
        for (const auto &sub : expr->subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // $IR/loop_var / $IR/loop_label / $IR/break / $IR/continue 的名字（无名字 → 空串）
    inline std::u8string irLoopNameOf(const AST &node, const std::u8string_view ruleName)
    {
        const AST *part = loopIsRule(node, IR_RULE_SET, ruleName) ? &node : irLoopPartOf(node, ruleName);
        if (part == nullptr)
            return {};
        const std::vector<std::u8string> tokens = loopTokens(*part);
        return tokens.empty() ? std::u8string{} : tokens.front();
    }

    inline std::u8string irLoopVarNameOf(const AST &loop)
    {
        return irLoopNameOf(loop, u8"loop_var");
    }

    inline std::u8string irLoopLabelNameOf(const AST &loop)
    {
        return irLoopNameOf(loop, u8"loop_label");
    }

    inline const AST &irLoopBodyOf(const AST &loop)
    {
        const AST *body = irLoopPartOf(loop, u8"loop_body");
        if (body == nullptr)
            throw error(*loop.filename, loop.position, "generateIR：$IR/loop 缺少 $IR/loop_body 子节点");
        return *body;
    }

    // 分组 block → $IR/loop（compile.hpp 的 builtin/commonBlock syntaxConvert 调用）。
    // 分组 [label?, loop] 在此**展平**：$IR/loop 直接承载 label / cond / var / iterable /
    // body 五个载荷子节点（与 $IR/if 的展平同款，docs/grammar/loop.md §2）。
    inline AST irMakeLoopFromGroup(const AST &group)
    {
        const AST *label = nullptr;
        const AST *body = nullptr;
        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (loopIsRule(part, IR_RULE_SET, u8"loop_label"))
            {
                if (label != nullptr || body != nullptr)
                    throw error(*part.filename, part.position,
                                "循环标签必须紧接在 while / for / block 之前（docs/grammar/loop.md §3）");
                label = &part;
            }
            else if (loopIsRule(part, IR_RULE_SET, u8"loop_while") ||
                     loopIsRule(part, IR_RULE_SET, u8"loop_for") ||
                     loopIsRule(part, IR_RULE_SET, u8"loop_block"))
            {
                if (body != nullptr)
                    throw error(*part.filename, part.position,
                                "分组 block（category = " + std::to_string(group.subId) +
                                    "）只能承载一个循环/块区域（docs/grammar/loop.md §3）");
                body = &part;
            }
            else
            {
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载循环/块区域（docs/grammar/loop.md §3），实际为：" +
                                stmtRuleName(part.rule));
            }
        }
        if (body == nullptr)
            throw error(*group.filename, group.position,
                        "循环标签必须应用在 while / for / block 区域上（docs/grammar/loop.md §3）");

        AST loop;
        loop.rule = RuleKey{std::u8string(IR_RULE_SET), u8"loop"};
        const std::u8string &kindName = std::get<1>(body->rule);
        loop.subId = kindName == u8"loop_while" ? static_cast<decltype(loop.subId)>(LoopKind::While)
                    : kindName == u8"loop_for" ? static_cast<decltype(loop.subId)>(LoopKind::For)
                                                : static_cast<decltype(loop.subId)>(LoopKind::Block);
        loop.filename = group.filename;
        loop.position = group.position;
        if (label != nullptr)
        {
            AST moved = *label;
            moved.parent = nullptr;
            loop.subNodes.push_back(std::move(moved));
        }
        for (const auto &sub : body->subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            AST moved = std::get<AST>(sub);
            moved.parent = nullptr; // 父链由后续 linkParents 重建
            loop.subNodes.push_back(std::move(moved));
        }
        return loop;
    }

    // ---- for 的迭代变量与语句体同块重名检查（SemanticCheck 阶段）----
    // `VarRegister` 的兄弟查重只比较 letStmt / constStmt，for 的迭代变量不在其中，
    // 故这里补一条：体里直接定义的 let / const / for 变量不得与迭代变量同名。
    inline void loopCheckForVarShadow(const AST &stmt, const AST &body, const std::u8string &name)
    {
        for (const auto &sub : body.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &child = std::get<AST>(sub);
            if (std::get<0>(child.rule) != BUILTIN_RULE_SET)
                continue;
            const std::u8string &ruleName = std::get<1>(child.rule);
            if (ruleName != u8"letStmt" && ruleName != u8"constStmt" && ruleName != u8"forStmt")
                continue;
            const std::vector<std::u8string> tokens = loopTokens(child);
            if (tokens.size() < 2)
                continue;
            if (tokens[1] != name)
                continue;
            throw error(*child.filename, child.position,
                        "变量名在当前词法作用域中已定义：" + std::string(name.begin(), name.end()) +
                            "（for 的迭代变量在语句体内可见，docs/grammar/loop.md §5）");
        }
        (void)stmt;
    }

    // ---- 装配入口（compile.hpp ctor 与 test/grammar_test_util.hpp 双点同步）----

    inline void initLoopStmt(BlockRule::Ptr &commonBlock,
                             const Expression::Ptr &commonExp,
                             std::shared_ptr<std::set<std::u8string>> &keywords,
                             std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"while");
        keywords->insert(u8"for");
        keywords->insert(u8"in");
        keywords->insert(u8"block");
        keywords->insert(u8"break");
        keywords->insert(u8"continue");
        // 条件 / 迭代对象表达式：commonExp 去掉 Range（`:` 归语句块，见 makeCondExp）
        const Expression::Ptr condExp = makeCondExp(commonExp);

        // macro stmt whileStmt commonBlock Keyword("while") + condExp
        auto whileRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"whileStmt"},
            3,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"while"},
                condExp,
            }},
            commonBlock);
        whileRule->attr = StmtAttr{3, /*head=*/true, /*next=*/true, /*tail=*/true, /*tailable=*/true};

        // macro stmt forStmt commonBlock Keyword("for") + Identifier() + Keyword("in") + condExp
        auto forRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"forStmt"},
            3,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"for"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"in"},
                condExp,
            }},
            commonBlock);
        forRule->attr = StmtAttr{3, /*head=*/true, /*next=*/true, /*tail=*/true, /*tailable=*/true};

        // macro stmt blockStmt commonBlock Keyword("block")
        auto blockRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"blockStmt"},
            3,
            TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"block"},
            commonBlock);
        blockRule->attr = StmtAttr{3, /*head=*/true, /*next=*/true, /*tail=*/true, /*tailable=*/true};

        // macro stmt labelStmt None Symbol("~>") + Identifier()
        // 无子块；tailable = false → 必须贴在一个循环/块区域上（分组末条不允许是标签）
        auto labelRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"labelStmt"},
            3,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"~>"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            }},
            nullptr);
        labelRule->attr = StmtAttr{3, /*head=*/true, /*next=*/false, /*tail=*/false, /*tailable=*/false};

        // macro stmt breakStmt None Keyword("break") + Identifier()(0, 1)
        auto breakRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"breakStmt"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"break"},
                RepeatNode{TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId}, 0, 1},
            }},
            nullptr);

        // macro stmt continueStmt None Keyword("continue") + Identifier()(0, 1)
        auto continueRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"continueStmt"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"continue"},
                RepeatNode{TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId}, 0, 1},
            }},
            nullptr);

        for (const auto &rule : {whileRule, forRule, blockRule, labelRule, breakRule, continueRule})
            commonBlock->subRules.push_back(rule);

        // ---- SemanticCheck：结构校验 + for 迭代变量同块重名 ----
        auto loopSemanticCheck = [](CompileContext &, AST &node) {
            auto info = loopInfoOf(node);
            if (!info.has_value())
                loopThrowBadShape(node);
            if (info->kind == u8"forStmt")
                loopCheckForVarShadow(node, *info->body, info->name);
        };

        // ---- SyntaxConvert：语句 → $IR 载荷节点 ----
        auto loopSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            // 在整条语句的拷贝上取材：体块语句要原样搬进 $IR/loop_body
            AST work = node;
            work.parent = nullptr;
            auto info = loopInfoOf(work);
            if (!info.has_value())
                loopThrowBadShape(work);

            if (info->kind == u8"labelStmt")
                return {loopMakeNameNode(u8"loop_label", work, info->name, info->namePosition)};
            if (info->kind == u8"breakStmt")
                return {loopMakeNameNode(u8"break", work, info->name, info->namePosition)};
            if (info->kind == u8"continueStmt")
                return {loopMakeNameNode(u8"continue", work, info->name, info->namePosition)};

            AST payload;
            payload.filename = work.filename;
            payload.position = work.position;
            payload.subId = 0;
            if (info->kind == u8"whileStmt")
            {
                payload.rule = RuleKey{std::u8string(IR_RULE_SET), u8"loop_while"};
                payload.subNodes.push_back(loopMakeExprNode(u8"loop_cond", work, std::move(*info->cond)));
            }
            else if (info->kind == u8"forStmt")
            {
                payload.rule = RuleKey{std::u8string(IR_RULE_SET), u8"loop_for"};
                payload.subNodes.push_back(
                    loopMakeNameNode(u8"loop_var", work, info->name, info->namePosition));
                payload.subNodes.push_back(loopMakeExprNode(u8"loop_iterable", work, std::move(*info->cond)));
            }
            else
            {
                payload.rule = RuleKey{std::u8string(IR_RULE_SET), u8"loop_block"};
            }
            payload.subNodes.push_back(loopMakeBodyNode(*info->body));
            return {std::move(payload)};
        };

        for (const auto &rule : {whileRule, forRule, blockRule, labelRule, breakRule, continueRule})
            transforms.push_back(TransformRule{
                rule->rule,
                loopSemanticCheck,
                std::nullopt,
                std::nullopt,
                std::nullopt,
                loopSyntaxConvert,
            });
    }
} // namespace biuc

#endif // BIUC_LOOP_HPP
