// 可被多处包含（compile.hpp 与 test/grammar_test_util.hpp 均引入）
#ifndef BIUC_MACRO_HPP
#define BIUC_MACRO_HPP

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
        // `macro block` 的 `block` 是**关键字词形**（不是用户标识符）：block 语句
        // （docs/grammar/loop.md §1）把 block 注册为关键字后，这里必须同样按关键字匹配。
        keywordSet->insert(u8"block");
        keywordSet->insert(u8"import"); // import 保留字（为将来 import 语句预留，docs/compile.md §6.1；Keyword("import") 测试要求 import 为 keyword）
        Expression::Ptr ruleExp = std::make_shared<Expression>();
        ruleExp->rule = RuleKey{u8"builtin", u8"macro_exp"};
        ruleExp->wordTypes.insert(Tokenizer::TokenType::Word);
        ruleExp->wordTypes.insert(Tokenizer::TokenType::Str);
        ruleExp->wordTypes.insert(Tokenizer::TokenType::Int);
        ruleExp->wordMap[wordKey(Tokenizer::TokenType::Word, IdentifierTokenId)] = static_cast<size_t>(MacroExpId::Identifier);
        ruleExp->wordMap[wordKey(Tokenizer::TokenType::Str, 0)] = static_cast<size_t>(MacroExpId::Str);
        ruleExp->wordMap[wordKey(Tokenizer::TokenType::Int, 0)] = static_cast<size_t>(MacroExpId::Int);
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
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"block"},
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
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"block"},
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

        // 内置 macro 语句的 transform 规则（docs/compile.md §5、docs/grammar/macro.md §2）：
        // 三条语句规则各注册一条 TransformRule——语义检查阶段回调仅校验根 block 放置；
        // SyntaxConvert 阶段回调把语句转换为 $IR/macro_* 节点，追加到 moduleRoot 的
        // macro 入口 block（子1）下，并返回空数组（stmt 从 init 入口 block 移除 =
        // init 阶段无需要完成的操作）。
        // macro 注册不在编译期进行——注册操作编译进模块的 macro 入口函数
        //（biu_module$macro$*，docs/runtime/layout.md §6.2），运行期经宏入口 args 的
        // biu_native（指向编译器上下文）访问；$IR/macro_* 的运行期注册语义（向编译器
        // 上下文注册 block/stmt 规则）属 AST→MLIR 降级的后续轮次（docs/compile.md §3）。
        // 包名段合法性（标识符/非关键字）由解析层覆盖：关键字恒为 subtype-1
        //（KeywordTokenId）、qualified_name 只消费 subtype-0 标识符，非法段在解析期
        // 即失败（block parse failed.），语义层不再校验。
        auto macroSemanticCheck = [](CompileContext &, AST &node) {
            // 根 block 放置检查：macro 的 parent 必须存在且为根（根的 parent 为 nullptr）。
            if (node.parent == nullptr || node.parent->parent == nullptr || node.parent->parent->rule != RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"})
                throw error(*node.filename, node.position, "macro 语句必须在文件根 block 下");
        };
        // SyntaxConvert 回调：向 moduleRoot 的 macro 入口 AST（子1 = 增补 commonBlock）
        // 追加对应 $IR/macro_* 节点（改 rule、保留原 subNodes 的 token 树），返回空数组。
        // 触发时机：convertNode 后序递归处理文件根 block 时（moduleRoot 子1 被递归处理
        // 之前，追加的 $IR/macro_* 与各 transformer 规则不匹配，原样保留）；随后
        // builtin/commonBlock 转换规则把 moduleRoot 子0/子1 包装为 $IR/func、
        // builtin/moduleRoot 转换规则（均注册于本函数之前，应用逆序最后执行，见
        // compile.hpp ctor）把根 rule 改为 $IR/module 时收齐这些追加。
        auto macroSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            AST irNode = node; // 拷贝：保留原 subNodes（根 SeqNode 包装的 token 树）
            irNode.rule = RuleKey{IR_RULE_SET, std::get<1>(node.rule)}; // 同名单 → $IR/macro_*
            irNode.parent = nullptr;
            // 拷贝子树内部子节点的 parent 仍指向原语句节点（随后被 splice 移除销毁，
            // 悬垂）——用 linkParentsRec 按拷贝子树实际容器重建内部 parent 链。
            linkParentsRec(irNode);
            // node.parent = 文件根 block、node.parent->parent = moduleRoot；子1 = macro 入口 block。
            // 宏规则按注册逆序应用（macro_stmt → macro_block_add → macro_block），push_back
            // 会得到应用序而非源码序——按语句起始位置（row, col）插入，保持与源码一致的
            // 顺序（后续 $IR/macro_* → MLIR 降级将按该顺序生成 macro 入口的注册操作）。
            auto &macroEntry = std::get<AST>(node.parent->parent->subNodes[1]);
            const auto pos = irNode.position;
            auto it = std::find_if(macroEntry.subNodes.begin(), macroEntry.subNodes.end(),
                                   [&pos](const ASTSub &sub) {
                                       return std::holds_alternative<AST>(sub) &&
                                              std::tie(std::get<AST>(sub).position.row, std::get<AST>(sub).position.col) >
                                                  std::tie(pos.row, pos.col);
                                   });
            macroEntry.subNodes.insert(it, std::move(irNode));
            return {}; // 空数组：init 阶段无需要完成的操作
        };
        static constexpr std::array<std::u8string_view, 3> macroRuleNames{
            u8"macro_block", u8"macro_block_add", u8"macro_stmt"};
        for (const auto &ruleName : macroRuleNames)
        {
            transforms.push_back(TransformRule{
                RuleKey{BUILTIN_RULE_SET, ruleName},
                macroSemanticCheck, std::nullopt, std::nullopt, std::nullopt, macroSyntaxConvert});
        }
    }
}

#endif // BIUC_MACRO_HPP
