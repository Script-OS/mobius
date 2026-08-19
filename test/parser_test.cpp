// 单元测试：parser 框架引擎（节点组合子 / 表达式 / 块与语句规则）
//
// 测试基准（oracle）：
//   docs/grammar/parser.md
//     §4  节点组合子（TokenNode / SeqNode / SelectNode / RepeatNode，失败复位）
//     §5  StmtRule（rootNode、: + EOL、行尾 EOL、消费不入 AST）
//     §6  BlockRule（多行/单行块、逆序匹配、block parse failed. / unexplained dedent.）
//     §7  Expression（优先级表、Pratt 折叠、单遍无回退）
//     §9  设计决策（表达式确定性单遍 / 块规则逆序匹配）
//     §10 已知问题（unexplained dedent. 触发点）
//
// 本文件只测 parser 引擎本身：全部用例使用自包含的迷你文法
// （makeTestBlock / makeMiniExp），不依赖宏文法头文件与 main.cpp 的
// 顶层装配（宏语句注册 / 内建 pass 等）。宏文法与顶层装配的集成测试
// 见 test/macro_test.cpp（oracle: docs/grammar/macro.md）。
//
// 所有输入统一带尾随换行（与 tokenizer 测试同一约定）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；std::u8string /
// char8_t 字符串的打印特化见 test/catch2_u8string_maker.hpp。

#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"

#include <any>
#include <format>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../src/biuc/tokenizer.hpp"
#include "../src/biuc/parser.hpp"

using namespace biuc;

namespace
{

    std::unique_ptr<std::istream> makeStream(const std::string &text)
    {
        return std::make_unique<std::istringstream>(text);
    }

    Tokenizer makeTok(const std::string &text, const std::string &filename = "test.biu")
    {
        return Tokenizer(filename, makeStream(text), false);
    }

    // AST 子节点访问辅助（ASTSub = variant<monostate, Token, AST>）
    const AST *subAst(const AST &ast, size_t i)
    {
        if (i >= ast.subNodes.size())
            return nullptr;
        return std::holds_alternative<AST>(ast.subNodes[i]) ? &std::get<AST>(ast.subNodes[i]) : nullptr;
    }

    const TokenStream::Token *subToken(const AST &ast, size_t i)
    {
        if (i >= ast.subNodes.size())
            return nullptr;
        return std::holds_alternative<TokenStream::Token>(ast.subNodes[i]) ? &std::get<TokenStream::Token>(ast.subNodes[i]) : nullptr;
    }

    std::string ruleOf(const AST &ast)
    {
        return std::format("{}/{}", std::string(std::get<0>(ast.rule).begin(), std::get<0>(ast.rule).end()),
                           std::string(std::get<1>(ast.rule).begin(), std::get<1>(ast.rule).end()));
    }

    // 只含一条自定义语句规则的块（组合子测试用）。
    // keywordWords 非空时以其初始化关键词子类型（TokenNode 子类型匹配测试用）
    AST parseWithStmt(const std::string &text, const std::any &rootNode, const std::u8string &ruleName = u8"custom",
                      const std::set<std::u8string> *keywordWords = nullptr)
    {
        auto tok = makeTok(text);
        TokenStream stream(std::move(tok));
        auto keywords = std::make_shared<std::set<std::u8string>>();
        if (keywordWords != nullptr)
            *keywords = *keywordWords;
        initStandardTokenStream(stream, keywords);
        auto block = std::make_shared<BlockRule>(BlockRule{});
        block->rule = {u8"test", u8"customBlock"};
        block->subRules.push_back(std::make_shared<StmtRule>(RuleKey{u8"test", ruleName}, 0, rootNode, nullptr));
        return block->parse(stream, 0);
    }

    std::string parseErrorWithStmt(const std::string &text, const std::any &rootNode,
                                   const std::set<std::u8string> *keywordWords = nullptr)
    {
        try
        {
            parseWithStmt(text, rootNode, u8"custom", keywordWords);
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    // 迷你表达式（引擎测试用，不入宏文法）：
    //   0 级：VarLike `( exp )`（subId 5）、Binary `*`（1）、PostUnary `()`（2）、PreUnary `~`（3）
    //   1 级：Binary `+`（4）
    //   原子：Word subtype 0 → subId 10
    //   （PreUnary 用 `~`：`!` 不在 tokenizer 的单字符符号集中，只有 `!=`）
    Expression::Ptr makeMiniExp()
    {
        auto exp = std::make_shared<Expression>();
        exp->rule = {u8"test", u8"mini_exp"};
        exp->wordTypes.insert(Tokenizer::TokenType::Word);
        exp->wordMap[std::make_pair(Tokenizer::TokenType::Word, IdentifierTokenId)] = 10;
        exp->opTable = {
            {
                Expression::OpDesc{
                    .type = Expression::OpType::VarLike,
                    .subId = 5,
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                        exp,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = 1,
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"*"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = 2,
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PreUnary,
                    .subId = 3,
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"~"},
                },
            },
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = 4,
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"+"},
                },
            },
        };
        return exp;
    }

    // 迷你表达式解析：文本 → 标准 TokenStream → Expression::parse
    std::optional<AST> parseMini(const std::string &text, TokenStream **outStream = nullptr)
    {
        auto tok = makeTok(text);
        auto stream = std::make_unique<TokenStream>(std::move(tok));
        auto keywords = std::make_shared<std::set<std::u8string>>();
        initStandardTokenStream(*stream, keywords);
        if (outStream != nullptr)
            *outStream = stream.get();
        return makeMiniExp()->parse(*stream);
    }

    // 自定义语句块（parser 引擎测试专用；不依赖宏文法/main.cpp 装配）。
    // 注册序 = 文档序，BlockRule 逆序匹配 → 后注册者优先尝试：
    //   1. test/fooSub：rootNode = Word "foo"，subBlock = 本块（递归子块）
    //   2. test/foo   ：rootNode = Word "foo"，无子块
    //   3. test/xy    ：rootNode = SeqNode{Word"x", Word"y"}
    //   4. test/x     ：rootNode = Word "x"
    // 无 expression-stmt（空表达式）规则 → 未知词直接 block parse failed.
    BlockRule::Ptr makeTestBlock()
    {
        auto block = std::make_shared<BlockRule>(BlockRule{});
        block->rule = {u8"test", u8"customBlock"};
        auto fooNode = TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"foo"};
        block->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"test", u8"fooSub"}, 0, fooNode, block));
        block->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"test", u8"foo"}, 0, fooNode, nullptr));
        block->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"test", u8"xy"}, 0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"x"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"y"},
            }},
            nullptr));
        block->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"test", u8"x"}, 0,
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"x"},
            nullptr));
        return block;
    }

    // 自定义块完整解析：文本 → TokenStream → 子类型注册 → makeTestBlock()->parse(0)
    AST parseTest(const std::string &text)
    {
        auto tok = makeTok(text);
        TokenStream stream(std::move(tok));
        auto keywords = std::make_shared<std::set<std::u8string>>();
        initStandardTokenStream(stream, keywords);
        return makeTestBlock()->parse(stream, 0);
    }

    std::string parseTestError(const std::string &text)
    {
        try
        {
            parseTest(text);
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

} // namespace

// ---------------------------------------------------------------------------
// §4 节点组合子（oracle: parser.md §4）
// ---------------------------------------------------------------------------

TEST_CASE("Parser_Combinators.SelectResetAfterPartialMatch", "[Parser_Combinators]")
{
    // SelectNode 第一个分支（foo 后须 `(`）消费 foo 后失败复位，改试第二分支
    std::any root = SeqNode{{
        SelectNode{{
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"foo"},
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
            }},
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"foo"},
        }},
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"bar"},
    }};
    auto ast = parseWithStmt("foo bar\n", root);
    const AST *stmt = subAst(ast, 0); // 语句 AST
    REQUIRE(stmt != nullptr);
    const AST *seq = subAst(*stmt, 0); // 根 SeqNode
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 2);
    CHECK(subToken(*seq, 0)->data == u8"foo");
    CHECK(subToken(*seq, 1)->data == u8"bar");
}

TEST_CASE("Parser_Combinators.TokenNodeSpecValue", "[Parser_Combinators]")
{
    // specValue 精确限制：匹配 "foo" 不匹配 "bar"
    std::any root = TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"foo"};
    auto ast = parseWithStmt("foo\n", root);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "test/custom");
    CHECK(parseErrorWithStmt("bar\n", root) == "test.biu:1:1: block parse failed.");
}

TEST_CASE("Parser_Combinators.TokenNodeWildcardValue", "[Parser_Combinators]")
{
    // 无 specValue = 值通配：仅按类型+子类型匹配任意词（与 TokenNodeSpecValue 互补）
    std::any root = TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId};
    auto ast = parseWithStmt("anything\n", root);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    const TokenStream::Token *t = subToken(*stmt, 0);
    REQUIRE(t != nullptr);
    CHECK(t->data == u8"anything");
    CHECK(t->subtype == IdentifierTokenId);
}

TEST_CASE("Parser_Combinators.TokenNodeTypeMismatch", "[Parser_Combinators]")
{
    // token 类型参与匹配：Symbol 节点不匹配 Word 词
    std::any root = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("};
    CHECK(parseErrorWithStmt("foo\n", root) == "test.biu:1:1: block parse failed.");
    auto ast = parseWithStmt("(\n", root);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    const TokenStream::Token *t = subToken(*stmt, 0);
    REQUIRE(t != nullptr);
    CHECK(t->data == u8"(");
    CHECK(t->type == Tokenizer::TokenType::Symbol);
}

TEST_CASE("Parser_Combinators.TokenNodeSubtypeMismatch", "[Parser_Combinators]")
{
    // 子类型参与匹配：注册 "foo" 为关键词（subtype 1）
    std::set<std::u8string> kws{u8"foo"};

    // foo 是关键词（subtype 1）：要求 Keyword 的节点命中
    auto ok = parseWithStmt("foo\n", TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"foo"}, u8"kw", &kws);
    const AST *stmtOk = subAst(ok, 0);
    REQUIRE(stmtOk != nullptr);
    CHECK(subToken(*stmtOk, 0)->subtype == KeywordTokenId);

    // 同一 "foo" token 但节点要求 subtype 0（Identifier）→ 不匹配
    CHECK(parseErrorWithStmt("foo\n", TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"foo"}, &kws) ==
          "test.biu:1:1: block parse failed.");

    // bar 非关键词（subtype 0）：要求 Keyword 的节点不匹配
    CHECK(parseErrorWithStmt("bar\n", TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"bar"}, &kws) ==
          "test.biu:1:1: block parse failed.");
}

TEST_CASE("Parser_Combinators.SeqNodeMatch", "[Parser_Combinators]")
{
    // 顺序敏感：按序消费，全部元素命中才成功
    std::any root = SeqNode{{
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"a"},
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"b"},
    }};
    auto ast = parseWithStmt("a b\n", root);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    const AST *seq = subAst(*stmt, 0);
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 2);
    CHECK(subToken(*seq, 0)->data == u8"a");
    CHECK(subToken(*seq, 1)->data == u8"b");
    // 顺序颠倒 → 失败
    CHECK(parseErrorWithStmt("b a\n", root) == "test.biu:1:1: block parse failed.");
}

TEST_CASE("Parser_Combinators.SeqNodePartialFailureResets", "[Parser_Combinators]")
{
    // 中途失败：第一元素命中、第二元素不匹配 → 整体失败并复位 token 流
    auto tok = makeTok("a c\n");
    TokenStream stream(std::move(tok));
    auto keywords = std::make_shared<std::set<std::u8string>>();
    initStandardTokenStream(stream, keywords);
    std::any root = SeqNode{{
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"a"},
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"b"},
    }};
    auto block = std::make_shared<BlockRule>(BlockRule{});
    block->rule = {u8"test", u8"customBlock"};
    block->subRules.push_back(std::make_shared<StmtRule>(
        RuleKey{u8"test", u8"custom"}, 0, root, nullptr));

    int before = stream.getPos();
    CHECK_FALSE(block->subRules[0]->parse(stream, 0).has_value());
    CHECK(stream.getPos() == before);     // 复位到起点
    CHECK(stream.next().data == u8"a");   // 首 token 可再次消费
}

TEST_CASE("Parser_Combinators.SelectFirstBranchWins", "[Parser_Combinators]")
{
    // 第一分支命中后不再试第二分支（第一分支是第二分支的前缀）
    std::any root = SelectNode{{
        SeqNode{{
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"a"},
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"b"},
        }},
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"a"},
    }};
    auto ast = parseWithStmt("a b\n", root);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    const AST *sel = subAst(*stmt, 0); // 胜出分支的解析结果（SeqNode AST）
    REQUIRE(sel != nullptr);
    REQUIRE(sel->subNodes.size() == 2);
    CHECK(subToken(*sel, 0)->data == u8"a");
    CHECK(subToken(*sel, 1)->data == u8"b");
}

TEST_CASE("Parser_Combinators.SelectAllBranchesFailResets", "[Parser_Combinators]")
{
    std::any root = SelectNode{{
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"x"},
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"y"},
    }};
    CHECK(parseErrorWithStmt("z\n", root) == "test.biu:1:1: block parse failed.");

    // 全分支失败后 token 流复位
    auto tok = makeTok("z\n");
    TokenStream stream(std::move(tok));
    auto keywords = std::make_shared<std::set<std::u8string>>();
    initStandardTokenStream(stream, keywords);
    auto block = std::make_shared<BlockRule>(BlockRule{});
    block->rule = {u8"test", u8"customBlock"};
    block->subRules.push_back(std::make_shared<StmtRule>(
        RuleKey{u8"test", u8"custom"}, 0, root, nullptr));

    int before = stream.getPos();
    CHECK_FALSE(block->subRules[0]->parse(stream, 0).has_value());
    CHECK(stream.getPos() == before);
    CHECK(stream.next().data == u8"z");
}

TEST_CASE("Parser_Combinators.RepeatMinMax", "[Parser_Combinators]")
{
    std::any rep = RepeatNode{TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId}, 1, 2};
    auto ast1 = parseWithStmt("a\n", rep); // 1 个：在 [1,2] 内，成功
    CHECK(ast1.subNodes.size() == 1);
    auto ast2 = parseWithStmt("a b\n", rep); // 2 个：达到 max，成功
    CHECK(ast2.subNodes.size() == 1);
    // 3 个：Repeat 只消费 2 个，随后的 EOL 检查遇 `c` → 整条规则失败
    CHECK(parseErrorWithStmt("a b c\n", rep) == "test.biu:1:1: block parse failed.");
    // 0 个：低于 min → 语句失败；但空行本身不产生 token → 空块无错
    auto astEmpty = parseWithStmt("\n", rep);
    CHECK(astEmpty.subNodes.empty());
}

TEST_CASE("Parser_Combinators.RepeatNpos", "[Parser_Combinators]")
{
    std::any repN = RepeatNode{TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId}, 0, std::string::npos};
    auto ast = parseWithStmt("a b c\n", repN);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    const AST *rep = subAst(*stmt, 0);
    REQUIRE(rep != nullptr);
    REQUIRE(rep->subNodes.size() == 3);
    CHECK(subToken(*rep, 0)->data == u8"a");
    CHECK(subToken(*rep, 2)->data == u8"c");
}

TEST_CASE("Parser_Combinators.RepeatMinZeroMatchesZero", "[Parser_Combinators]")
{
    // min=0 允许零次匹配，序列中的后续元素继续消费。
    // 内层节点要求 Keyword（空关键词集下无 token 具 subtype 1）→ 对 "x" 必零次匹配；
    // 贪婪语义下若内层节点能匹配 "x" 则会先消费它，序列即失败（见 RepeatNpos 的贪婪验证）。
    std::any root = SeqNode{{
        RepeatNode{TokenNode{Tokenizer::TokenType::Word, KeywordTokenId}, 0, std::string::npos},
        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"x"},
    }};
    auto ast = parseWithStmt("x\n", root);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    const AST *seq = subAst(*stmt, 0);
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 2);
    const AST *rep = subAst(*seq, 0);
    REQUIRE(rep != nullptr);
    CHECK(rep->subNodes.empty()); // 零次匹配 → 无子节点
    CHECK(subToken(*seq, 1)->data == u8"x");
}

TEST_CASE("Parser_Combinators.FailedParseRestoresStream", "[Parser_Combinators]")
{
    auto tok = makeTok("foo bar\n");
    TokenStream stream(std::move(tok));
    auto keywords = std::make_shared<std::set<std::u8string>>();
    initStandardTokenStream(stream, keywords);
    auto block = std::make_shared<BlockRule>(BlockRule{});
    block->rule = {u8"test", u8"customBlock"};
    // 规则需要 `foo` 后紧跟 `(`，输入为 `bar` → 失败
    block->subRules.push_back(std::make_shared<StmtRule>(
        RuleKey{u8"test", u8"custom"}, 0,
        SeqNode{{
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId, u8"foo"},
            TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
        }},
        nullptr));

    int before = stream.getPos();
    CHECK_FALSE(block->subRules[0]->parse(stream, 0).has_value());
    CHECK(stream.getPos() == before); // 失败后 token 流复位到起点
    CHECK(stream.next().data == u8"foo");
}

// ---------------------------------------------------------------------------
// §7/§9.1 Expression 引擎（oracle: parser.md §7、§9.1；迷你文法）
// ---------------------------------------------------------------------------

TEST_CASE("Parser_Expression.BinaryLeftAssoc", "[Parser_Expression]")
{
    auto ast = parseMini("a * b * c\n");
    REQUIRE(ast.has_value());
    CHECK(ast->subId == 1); // `*`
    // 左结合：*(*(a,b), c)
    const AST *left = subAst(*ast, 0);
    REQUIRE(left != nullptr);
    CHECK(left->subId == 1);
    CHECK(subAst(*left, 0)->subId == 10);
    CHECK(subAst(*left, 1)->subId == 10);
    const AST *right = subAst(*ast, 1);
    REQUIRE(right != nullptr);
    CHECK(right->subId == 10);
}

TEST_CASE("Parser_Expression.Precedence", "[Parser_Expression]")
{
    auto ast = parseMini("a + b * c\n");
    REQUIRE(ast.has_value());
    CHECK(ast->subId == 4); // `+`（1 级）优先级低于 `*`（0 级）
    const AST *left = subAst(*ast, 0);
    REQUIRE(left != nullptr);
    CHECK(left->subId == 10);
    const AST *right = subAst(*ast, 1);
    REQUIRE(right != nullptr);
    CHECK(right->subId == 1); // 右子为 *(b,c)
}

TEST_CASE("Parser_Expression.PostUnary", "[Parser_Expression]")
{
    auto ast = parseMini("a()\n");
    REQUIRE(ast.has_value());
    CHECK(ast->subId == 2); // PostUnary `()`
    REQUIRE(ast->subNodes.size() == 2);
    CHECK(subAst(*ast, 0)->subId == 10);
    CHECK(subAst(*ast, 1)->subNodes.size() == 2); // `(` + `)` 的 SeqNode
}

TEST_CASE("Parser_Expression.PreUnary", "[Parser_Expression]")
{
    auto ast = parseMini("~a\n");
    REQUIRE(ast.has_value());
    CHECK(ast->subId == 3); // PreUnary `~`
    REQUIRE(ast->subNodes.size() == 1);
    CHECK(subAst(*ast, 0)->subId == 10);
}

TEST_CASE("Parser_Expression.SubExp", "[Parser_Expression]")
{
    // VarLike 不建 wrapper（parser.cpp 直接把 parseNode 结果入栈）：
    // `( a )` 得到内层 SeqNode（rule 空、subId 默认 0），子节点 = `(` + 表达式 + `)`
    auto ast = parseMini("( a )\n");
    REQUIRE(ast.has_value());
    CHECK(ast->subId == 0);
    REQUIRE(ast->subNodes.size() == 3);
    CHECK(subToken(*ast, 0)->data == u8"(");
    CHECK(subAst(*ast, 1)->subId == 10);
    CHECK(subToken(*ast, 2)->data == u8")");

    auto nested = parseMini("( a * b )\n");
    REQUIRE(nested.has_value());
    CHECK(nested->subId == 0);
    CHECK(subAst(*nested, 1)->subId == 1);
}

TEST_CASE("Parser_Expression.FailureResetsStream", "[Parser_Expression]")
{
    // `a +`：二元缺右操作数 → 折叠失败 → nullopt，token 流复位到表达式起点
    TokenStream *stream1 = nullptr;
    CHECK_FALSE(parseMini("a +\n", &stream1).has_value());
    REQUIRE(stream1 != nullptr);
    CHECK(stream1->getPos() == 0);
    CHECK(stream1->next().data == u8"a");

    // `a b`：两个原子无运算符 → 收尾 symbolStack 非 1 → nullopt + 复位
    TokenStream *stream2 = nullptr;
    CHECK_FALSE(parseMini("a b\n", &stream2).has_value());
    REQUIRE(stream2 != nullptr);
    CHECK(stream2->getPos() == 0);
}

// ---------------------------------------------------------------------------
// §6/§10.1 BlockRule（oracle: parser.md §6、§10.1；自定义文法）
// ---------------------------------------------------------------------------

TEST_CASE("Parser_Block.MultiLineAtLevelZero", "[Parser_Block]")
{
    // level 0 → 多行块：逐语句解析直到 EOF（逆序匹配 → 先试 foo）
    auto ast = parseTest("foo\nfoo\n");
    REQUIRE(ast.subNodes.size() == 2);
    CHECK(ruleOf(*subAst(ast, 0)) == "test/foo");
    CHECK(ruleOf(*subAst(ast, 1)) == "test/foo");
}

TEST_CASE("Parser_Block.SingleLineBlockLevelOne", "[Parser_Block]")
{
    // fooSub 子块（level 1、首 token 非 Indent）按单行块只解析一条语句
    auto ast = parseTest("foo:\nfoo\n");
    REQUIRE(ast.subNodes.size() == 1);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "test/fooSub");
    REQUIRE(stmt->subNodes.size() == 2); // root Token + 子块
    const AST *subBlock = subAst(*stmt, 1);
    REQUIRE(subBlock != nullptr);
    CHECK(ruleOf(*subBlock) == "test/customBlock");
    CHECK(subBlock->position.row == 2); // 子块 position = 首 token（foo@2:1）
    CHECK(subBlock->position.col == 1);
    REQUIRE(subBlock->subNodes.size() == 1);
    CHECK(ruleOf(*subAst(*subBlock, 0)) == "test/foo");
}

TEST_CASE("Parser_Block.ReverseOrderMatching", "[Parser_Block]")
{
    // 后注册者优先：x 先试匹配后 EOL 检查遇 `y` 失败复位，回退 xy
    auto astXY = parseTest("x y\n");
    const AST *stmtXY = subAst(astXY, 0);
    REQUIRE(stmtXY != nullptr);
    CHECK(ruleOf(*stmtXY) == "test/xy");
    // x 单独一行：后注册的 x 直接命中
    auto astX = parseTest("x\n");
    const AST *stmtX = subAst(astX, 0);
    REQUIRE(stmtX != nullptr);
    CHECK(ruleOf(*stmtX) == "test/x");
}

TEST_CASE("Parser_Block.BlockParseFailed", "[Parser_Block]")
{
    // 无 expression-stmt（空表达式）规则 → 未知词/残缺行直接 block parse failed.
    CHECK(parseTestError("zoo\n") == "test.biu:1:1: block parse failed.");
    // foo 匹配后行尾必须是 EOL（遇 `zoo` 失败）；fooSub 又缺 `:`
    CHECK(parseTestError("foo zoo\n") == "test.biu:1:1: block parse failed.");
}

TEST_CASE("Parser_Block.UnexplainedDedent", "[Parser_Block]")
{
    // parser.md §10.1：子块内再嵌套子块后直接回到 0 缩进 → 非多行块遇 Dedent
    CHECK(parseTestError("foo:\n    foo:\nz\n") ==
          "test.biu:3:1: unexplained dedent.");
}

TEST_CASE("Parser_Block.EmptySubBlockOnlyAtEof", "[Parser_Block]")
{
    auto ast = parseTest("foo:\n");
    REQUIRE(ast.subNodes.size() == 1);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    REQUIRE(stmt->subNodes.size() == 2);
    const AST *subBlock = subAst(*stmt, 1);
    REQUIRE(subBlock != nullptr);
    CHECK(ruleOf(*subBlock) == "test/customBlock");
    // 空子块 position = 子块首 token（EndOfFile）；tokenizer 将 EOF 记录在末行
    // 行尾（与 EOL 同位），故为 1:5 而非 2:1（`foo:` 的 `:` 在 1:4）
    CHECK(subBlock->position.row == 1);
    CHECK(subBlock->position.col == 5);
    CHECK(subBlock->subNodes.empty());
}

// ---------------------------------------------------------------------------
// §5 StmtRule（oracle: parser.md §5；自定义文法）
// ---------------------------------------------------------------------------

TEST_CASE("Parser_Stmt.ColonEolRequired", "[Parser_Stmt]")
{
    // 有子块的语句（fooSub）：根节点后必须紧跟 `:`；`:` 后必须紧跟 EOL
    CHECK(parseTestError("foo pass\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseTestError("foo: pass\n") == "test.biu:1:1: block parse failed.");
}

TEST_CASE("Parser_Stmt.ColonEolConsumedNotInAst", "[Parser_Stmt]")
{
    auto ast = parseTest("foo:\n");
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    // 根节点（TokenNode）结果作为原始 Token 存于 subNodes[0]；`:` 与 EOL 被消费不入 AST
    REQUIRE(stmt->subNodes.size() == 2);
    const TokenStream::Token *rootTok = subToken(*stmt, 0);
    REQUIRE(rootTok != nullptr);
    CHECK(rootTok->data == u8"foo");
    const AST *subBlock = subAst(*stmt, 1);
    REQUIRE(subBlock != nullptr);
    CHECK(ruleOf(*subBlock) == "test/customBlock");
}
