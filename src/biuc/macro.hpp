#include "parser.hpp"

namespace biuc
{
    enum class MacroExpId : size_t
    {
        Identifier,
        Str,
        Int,
        SubExp,
        Def,
        Repeat,
        Member,
        Seq,
        Select,
    };

    inline void initMacrosStmt(const BlockRule::Ptr &commonBlock, std::shared_ptr<std::set<std::u8string>> &keywordSet)
    {
        keywordSet->insert(u8"macro");
        Expression::Ptr ruleExp = std::make_shared<Expression>();
        ruleExp->rule = RuleKey{u8"builtin", u8"macro_exp"};
        ruleExp->wordTypes.insert(Tokenizer::TokenType::Word);
        ruleExp->wordTypes.insert(Tokenizer::TokenType::Str);
        ruleExp->wordTypes.insert(Tokenizer::TokenType::Int);
        ruleExp->wordMap[std::make_pair(Tokenizer::TokenType::Word, IdentifierTokenId)] = static_cast<size_t>(MacroExpId::Identifier);
        ruleExp->wordMap[std::make_pair(Tokenizer::TokenType::Str, 0)] = static_cast<size_t>(MacroExpId::Str);
        ruleExp->wordMap[std::make_pair(Tokenizer::TokenType::Int, 0)] = static_cast<size_t>(MacroExpId::Int);
        ruleExp->opTable = {
            {
                Expression::OpDesc{
                    .type = Expression::OpType::VarLike,
                    .subId = static_cast<size_t>(MacroExpId::SubExp),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                        ruleExp,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
                    }},
                },
            },
            {
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = static_cast<size_t>(MacroExpId::Def),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                        RepeatNode{
                            TokenNode{Tokenizer::TokenType::Str, 0},
                            0, 1},
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = static_cast<size_t>(MacroExpId::Repeat),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                        TokenNode{Tokenizer::TokenType::Int, 0},
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                        SelectNode{{
                            TokenNode{Tokenizer::TokenType::Int, 0},
                            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"inf"},
                        }},
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = static_cast<size_t>(MacroExpId::Member),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"."},
                        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                    }},
                },
            },
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(MacroExpId::Seq),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"+"},
                },
            },
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(MacroExpId::Select),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"|"},
                },
            },
        };

        std::vector<StmtRule::Ptr> result;
        // Keyword("macro") + Identifier("block") + Identifier()
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"builtin", u8"macro_block"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"macro"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"block"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            }},
            nullptr));

        // (Identifier() + Symbol(".")){0, inf} + Identifier()
        auto qualifiedName = SeqNode{{
            RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8"."},
                }},
                0, std::string::npos},
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
        }};

        // Keyword("macro") + Identifier("block") + qualifiedName + Symbol("+") + qualifiedName
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey(u8"builtin", u8"macro_block_add"),
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"macro"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"block"},
                qualifiedName,
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"+"},
                qualifiedName,
            }},
            nullptr));

        // Keyword("macro") + Identifier("stmt") + Identifier() + (qualifiedName | None) + ruleExp
        // 无 `:`、无子块：根节点匹配后直接以行尾 EOL 结束
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey(u8"builtin", u8"macro_stmt"),
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"macro"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"stmt"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                SelectNode{{
                    TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"None"},
                    qualifiedName,
                }},
                ruleExp,
            }},
            nullptr));
    }
}