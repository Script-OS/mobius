#ifndef BIUC_EXCEPTION_HPP
#define BIUC_EXCEPTION_HPP

// 异常处理语句（docs/grammar/exception.md）：
//   macro stmt raiseStmt   None        Keyword("raise") + commonExp
//   macro stmt tryStmt     commonBlock Keyword("try")
//   macro stmt exceptStmt  commonBlock Keyword("except") + (commonExp + (Keyword("as") + Identifier())?)?
//   macro stmt finallyStmt commonBlock Keyword("finally")
//
// category 4：try (except)* (finally)? 由 BlockCategory 打包；try.tailable=false
// 保证至少有一个后续 handler，finally.tail=true 封口。
//
// SyntaxConvert 产物：
//   $IR/raise{ <expr> }
//   $IR/try_body{ <try 语句…> }
//   $IR/except{ $IR/except_type{expr}?, $IR/except_name{token}?, $IR/try_body{…} }
//   $IR/finally{ $IR/try_body{…} }
// 分组 block 由 compile.hpp 的 category 4 分支组装成 $IR/try。

#include "exp.hpp" // normalizeCommonExpVarLike
#include "control.hpp" // makeCondExp（except 的 `:` 是块分隔符）
#include "parser.hpp"
#include "transform.hpp"

#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace biuc
{
    struct CompileContext;
    struct ExceptionStmtInfo
    {
        const AST *body = nullptr;
        const AST *value = nullptr; // raise / except 条件
        const AST *alias = nullptr; // except as 名 token 包裹
        bool hasType = false;
    };

    inline std::vector<const AST *> exceptionAstParts(const AST &node)
    {
        std::vector<const AST *> out;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    inline bool exceptionIsRule(const AST &node, const std::u8string &name)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET && std::get<1>(node.rule) == name;
    }

    // 解析器的可选组 / 单元素重复会留下 rule 为空的包装节点；取实际表达式时剥掉。
    inline const AST *exceptionUnwrap(const AST *node)
    {
        while (node != nullptr && std::get<0>(node->rule).empty() &&
               std::get<1>(node->rule).empty())
        {
            const AST *only = nullptr;
            size_t count = 0;
            for (const auto &sub : node->subNodes)
                if (std::holds_alternative<AST>(sub))
                {
                    only = &std::get<AST>(sub);
                    ++count;
                }
            if (count != 1)
                break;
            node = only;
        }
        return node;
    }

    inline const AST *exceptionRootOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (!exceptionIsRule(part, u8"commonBlock"))
                return &part;
        }
        return nullptr;
    }

    inline const AST *exceptionBodyOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub) && exceptionIsRule(std::get<AST>(sub), u8"commonBlock"))
                return &std::get<AST>(sub);
        return nullptr;
    }

    inline void exceptionCollectParts(const AST *node, std::vector<const AST *> &out)
    {
        if (node == nullptr)
            return;
        size_t astKids = 0;
        for (const auto &sub : node->subNodes)
            if (std::holds_alternative<AST>(sub))
                ++astKids;
        if (std::get<0>(node->rule).empty() && std::get<1>(node->rule).empty() && astKids > 1)
        {
            for (const auto &sub : node->subNodes)
                if (std::holds_alternative<AST>(sub))
                    exceptionCollectParts(&std::get<AST>(sub), out);
            return;
        }
        if (std::get<0>(node->rule).empty() && std::get<1>(node->rule).empty() && astKids == 1)
        {
            for (const auto &sub : node->subNodes)
                if (std::holds_alternative<AST>(sub))
                {
                    exceptionCollectParts(&std::get<AST>(sub), out);
                    return;
                }
        }
        out.push_back(node);
    }

    // except 的可选组：AST 里通常是一个 expression + 可选 alias 组；
    // 通过 token 键 `as` 定位 alias，剩余第一个表达式即类型。
    inline bool exceptionExceptInfo(const AST &stmt, ExceptionStmtInfo *info)
    {
        const AST *root = exceptionRootOf(stmt);
        info->body = exceptionBodyOf(stmt);
        if (info->body == nullptr)
            return false;
        if (root == nullptr)
            return true; // raise/try/finally
        std::vector<const AST *> parts;
        for (const AST *part : exceptionAstParts(*root))
            exceptionCollectParts(part, parts);
        for (const AST *part : parts)
        {
            if (part == nullptr)
                continue;
            bool isAlias = false;
            for (const auto &sub : part->subNodes)
                if (std::holds_alternative<TokenStream::Token>(sub) &&
                    std::get<TokenStream::Token>(sub).data == u8"as")
                {
                    isAlias = true;
                    break;
                }
            if (isAlias)
                info->alias = part;
            else if (info->value == nullptr)
                info->value = part;
        }
        info->hasType = info->value != nullptr;
        return true;
    }

    inline std::optional<ExceptionStmtInfo> exceptionStmtInfo(const AST &stmt)
    {
        if (std::get<0>(stmt.rule) != BUILTIN_RULE_SET)
            return std::nullopt;
        const std::u8string &name = std::get<1>(stmt.rule);
        if (name != u8"raiseStmt" && name != u8"tryStmt" && name != u8"exceptStmt" && name != u8"finallyStmt")
            return std::nullopt;
        ExceptionStmtInfo info;
        if (name == u8"raiseStmt")
        {
            const AST *root = exceptionRootOf(stmt);
            if (root == nullptr)
                return std::nullopt;
            const std::vector<const AST *> parts = exceptionAstParts(*root);
            if (!parts.empty())
                info.value = parts.back();
            if (info.value == nullptr)
                return std::nullopt;
            return info;
        }
        if (!exceptionExceptInfo(stmt, &info))
            return std::nullopt;
        if (name == u8"exceptStmt" && info.value == nullptr && info.alias != nullptr)
            return std::nullopt; // 别名必须跟在表达式之后
        return info;
    }

    [[noreturn]] inline void exceptionThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position,
                    std::string((const char *)(std::get<1>(stmt.rule).data())) + " 语句结构非法");
    }

    inline AST exceptionBodyNode(const AST &body)
    {
        AST out;
        out.rule = RuleKey{std::u8string(IR_RULE_SET), u8"try_body"};
        out.subId = 0;
        out.filename = body.filename;
        out.position = body.position;
        for (const auto &sub : body.subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                AST child = std::get<AST>(sub);
                child.parent = nullptr;
                out.subNodes.push_back(std::move(child));
            }
        return out;
    }

    // ---- $IR 访问器（mlir_gen / peak 共用）----
    inline const AST *irTryBodyOf(const AST &tryNode)
    {
        for (const auto &sub : tryNode.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<1>(std::get<AST>(sub).rule) == u8"try_body")
            {
                const AST *body = &std::get<AST>(sub);
                while (body->subNodes.size() == 1 && std::holds_alternative<AST>(body->subNodes[0]) &&
                       std::get<1>(std::get<AST>(body->subNodes[0]).rule) == u8"try_body")
                    body = &std::get<AST>(body->subNodes[0]);
                return body;
            }
        return nullptr;
    }
    inline std::vector<const AST *> irTryExcepts(const AST &tryNode)
    {
        std::vector<const AST *> out;
        for (const auto &sub : tryNode.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<1>(std::get<AST>(sub).rule) == u8"except")
                out.push_back(&std::get<AST>(sub));
        return out;
    }
    inline const AST *irTryFinally(const AST &tryNode)
    {
        for (const auto &sub : tryNode.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<1>(std::get<AST>(sub).rule) == u8"finally")
                return &std::get<AST>(sub);
        return nullptr;
    }
    inline const AST *irExceptType(const AST &exceptNode)
    {
        for (const auto &sub : exceptNode.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<1>(std::get<AST>(sub).rule) == u8"except_type")
                for (const auto &e : std::get<AST>(sub).subNodes)
                    if (std::holds_alternative<AST>(e))
                    {
                        const AST *type = exceptionUnwrap(&std::get<AST>(e));
                        // 裸 `except:` 的语法占位节点规则集为空（无表达式）；按 Any 处理。
                        if (type != nullptr && std::get<0>(type->rule).empty() &&
                            std::get<1>(type->rule).empty())
                            return nullptr;
                        return type;
                    }
        return nullptr;
    }
    inline const AST *irExceptName(const AST &exceptNode)
    {
        for (const auto &sub : exceptNode.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<1>(std::get<AST>(sub).rule) == u8"except_name")
                return &std::get<AST>(sub);
        return nullptr;
    }
    inline const AST *irExceptBody(const AST &exceptNode)
    {
        for (const auto &sub : exceptNode.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<1>(std::get<AST>(sub).rule) == u8"try_body")
            {
                const AST *body = &std::get<AST>(sub);
                // 防御：包装层只含一个 try_body 时直接取内层。
                while (body->subNodes.size() == 1 && std::holds_alternative<AST>(body->subNodes[0]) &&
                       std::get<1>(std::get<AST>(body->subNodes[0]).rule) == u8"try_body")
                    body = &std::get<AST>(body->subNodes[0]);
                return body;
            }
        return nullptr;
    }
    inline const AST *irFinallyBody(const AST &finallyNode)
    {
        for (const auto &sub : finallyNode.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<1>(std::get<AST>(sub).rule) == u8"try_body")
            {
                const AST *body = &std::get<AST>(sub);
                while (body->subNodes.size() == 1 && std::holds_alternative<AST>(body->subNodes[0]) &&
                       std::get<1>(std::get<AST>(body->subNodes[0]).rule) == u8"try_body")
                    body = &std::get<AST>(body->subNodes[0]);
                return body;
            }
        return nullptr;
    }

    inline AST irMakeTryFromGroup(const AST &group)
    {
        AST tryNode;
        tryNode.rule = RuleKey{std::u8string(IR_RULE_SET), u8"try"};
        tryNode.subId = 0;
        tryNode.filename = group.filename;
        tryNode.position = group.position;
        for (const auto &sub : group.subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                AST child = std::get<AST>(sub);
                child.parent = nullptr;
                tryNode.subNodes.push_back(std::move(child));
            }
        return tryNode;
    }

    inline void initExceptionStmt(BlockRule::Ptr &commonBlock,
                                  const Expression::Ptr &commonExp,
                                  std::shared_ptr<std::set<std::u8string>> &keywords,
                                  std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"raise");
        keywords->insert(u8"try");
        keywords->insert(u8"except");
        keywords->insert(u8"finally");
        keywords->insert(u8"as");

        auto raiseRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"raiseStmt"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"raise"},
                commonExp,
            }},
            nullptr);
        raiseRule->attr = StmtAttr{0, true, true, false, true};

        auto tryRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"tryStmt"},
            4,
            TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"try"},
            commonBlock);
        tryRule->attr = StmtAttr{4, true, false, false, false};

        const Expression::Ptr condExp = makeCondExp(commonExp);
        auto exceptTail = RepeatNode{SeqNode{{
                                        TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"as"},
                                        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                                    }},
                                    0, 1};
        auto exceptOpt = RepeatNode{SeqNode{{condExp, exceptTail}}, 0, 1};
        auto exceptRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"exceptStmt"},
            4,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"except"},
                exceptOpt,
            }},
            commonBlock);
        exceptRule->attr = StmtAttr{4, false, true, false, true};

        auto finallyRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"finallyStmt"},
            4,
            TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"finally"},
            commonBlock);
        finallyRule->attr = StmtAttr{4, false, false, true, true};

        commonBlock->subRules.push_back(raiseRule);
        commonBlock->subRules.push_back(tryRule);
        commonBlock->subRules.push_back(exceptRule);
        commonBlock->subRules.push_back(finallyRule);

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"raiseStmt"},
            [](CompileContext &, AST &node) {
                if (!exceptionStmtInfo(node).has_value())
                    exceptionThrowBadShape(node);
            },
            std::nullopt,
            std::nullopt,
            std::nullopt,
            [](CompileContext &, AST &node) -> std::vector<AST> {
                auto info = exceptionStmtInfo(node);
                if (!info.has_value())
                    exceptionThrowBadShape(node);
                AST out;
                out.rule = RuleKey{std::u8string(IR_RULE_SET), u8"raise"};
                out.filename = node.filename;
                out.position = node.position;
                AST expr = *info->value;
                expr.parent = nullptr;
                normalizeCommonExpVarLike(expr);
                out.subNodes.push_back(std::move(expr));
                return {std::move(out)};
            },
        });

        auto makeBodyConvert = [](const std::u8string &irName) {
            return [irName](CompileContext &, AST &node) -> std::vector<AST> {
                auto info = exceptionStmtInfo(node);
                if (!info.has_value())
                    exceptionThrowBadShape(node);
                AST out;
                out.rule = RuleKey{std::u8string(IR_RULE_SET), irName};
                out.filename = node.filename;
                out.position = node.position;
                if (irName == u8"except")
                {
                    if (info->value != nullptr)
                    {
                        AST typeNode;
                        typeNode.rule = RuleKey{std::u8string(IR_RULE_SET), u8"except_type"};
                        typeNode.filename = info->value->filename;
                        typeNode.position = info->value->position;
                        AST expr = *info->value;
                        expr.parent = nullptr;
                        normalizeCommonExpVarLike(expr);
                        typeNode.subNodes.push_back(std::move(expr));
                        out.subNodes.push_back(std::move(typeNode));
                    }
                    if (info->alias != nullptr)
                    {
                        AST nameNode;
                        nameNode.rule = RuleKey{std::u8string(IR_RULE_SET), u8"except_name"};
                        nameNode.filename = info->alias->filename;
                        nameNode.position = info->alias->position;
                        for (const auto &sub : info->alias->subNodes)
                            if (std::holds_alternative<TokenStream::Token>(sub))
                            {
                                const auto &tok = std::get<TokenStream::Token>(sub);
                                if (tok.type == Tokenizer::TokenType::Word &&
                                    tok.subtype == IdentifierTokenId)
                                    nameNode.subNodes.push_back(tok);
                            }
                        out.subNodes.push_back(std::move(nameNode));
                    }
                    out.subNodes.push_back(exceptionBodyNode(*info->body));
                }
                else
                {
                    out.subNodes.push_back(exceptionBodyNode(*info->body));
                }
                return {std::move(out)};
            };
        };

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"tryStmt"},
            [](CompileContext &, AST &node) {
                if (!exceptionStmtInfo(node).has_value())
                    exceptionThrowBadShape(node);
            },
            std::nullopt,
            std::nullopt,
            std::nullopt,
            makeBodyConvert(u8"try_body"),
        });
        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"exceptStmt"},
            [](CompileContext &, AST &node) {
                if (!exceptionStmtInfo(node).has_value())
                    exceptionThrowBadShape(node);
            },
            std::nullopt,
            std::nullopt,
            std::nullopt,
            makeBodyConvert(u8"except"),
        });
        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"finallyStmt"},
            [](CompileContext &, AST &node) {
                if (!exceptionStmtInfo(node).has_value())
                    exceptionThrowBadShape(node);
            },
            std::nullopt,
            std::nullopt,
            std::nullopt,
            makeBodyConvert(u8"finally"),
        });
    }
} // namespace biuc
#endif // BIUC_EXCEPTION_HPP
