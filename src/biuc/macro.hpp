#include "parser.hpp"
#include "transform.hpp"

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

    inline void initMacrosStmt(const BlockRule::Ptr &commonBlock,
                               std::shared_ptr<std::set<std::u8string>> &keywordSet,
                               std::vector<TransformRule> &transforms)
    {
        keywordSet->insert(u8"macro");
        keywordSet->insert(u8"import"); // macro-import 关键字（docs/grammar/macro.md §2.8；Keyword("import") 要求 import 为 keyword）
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

        // Keyword("macro") + Keyword("import") + qualified_name（macro-import，docs/grammar/macro.md §2.8）
        // 规则键 (builtin, macro_import)；qualified_name 的包名段合法性由解析层覆盖（见 §2.8），
        // 语义检查（下文注册的回调）仅校验根 block 放置，不再登记
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"builtin", u8"macro_import"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"macro"},
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"import"},
                qualifiedName,
            }},
            nullptr));

        // 内置 macro 语句的语义检查规则（docs/compile.md §5、docs/grammar/macro.md §2.8）：
        // 四条语句规则各注册一条 TransformRule，语义检查阶段回调仅校验根 block 放置。
        // macro 注册不在语义检查阶段进行——注册操作编译进模块的 macro 入口函数
        //（biu_module$macro$*，docs/runtime/layout.md §6.2），运行期经调用上下文的
        // call_ctx.compilerCtx 指针访问当前编译器上下文（docs/runtime/call.md §3）。
        // 包名段合法性（标识符/非关键字）由解析层覆盖：关键字恒为 subtype-1
        //（KeywordTokenId）、qualified_name 只消费 subtype-0 标识符，非法段在解析期
        // 即失败（block parse failed.），语义层不再校验。
        auto macroSemanticCheck = [](CompileContext &, AST &node) {
            // 根 block 放置检查：macro 的 parent 必须存在且为根（根的 parent 为 nullptr）。
            if (node.parent == nullptr || node.parent->parent != nullptr)
                throw error(*node.filename, node.position,
                            "macro 语句必须在文件根 block 下（macro 的 parent 节点不得再有 parent）");
        };
        static constexpr std::array<std::u8string_view, 4> macroRuleNames{
            u8"macro_block", u8"macro_block_add", u8"macro_stmt", u8"macro_import"};
        for (const auto &ruleName : macroRuleNames)
        {
            transforms.push_back(TransformRule{
                RuleKey{BUILTIN_RULE_SET, ruleName},
                macroSemanticCheck, std::nullopt, std::nullopt, std::nullopt, std::nullopt});
        }
    }
}