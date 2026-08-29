// 单元测试：宏文法 + 顶层装配集成（CompileContext 式装配）
//
// 测试基准（oracle）：
//   docs/grammar/macro.md
//     §2    语句文法（macro_block / macro_block_add / macro_stmt / macro_import，匹配序）
//     §2.6  宏表达式文法（优先级表与 MacroExpId）
//     §2.7  原子词形（Keyword("...") / Identifier() / Identifier("...")）
//     §2.8  macro_import 语句（builtin/macro_import）
//     §3.1  demo.biu 实测 token 流与 AST
//     §3.2  已知问题与限制
//   docs/grammar/tokenizer.md（§3.1 终结符定义：keyword = macro/pass/import 词表；
//     block/stmt/None/inf 为 subtype-0 标识符）
//   docs/grammar/parser.md（§5 StmtRule / §6 BlockRule / §8 顶层装配 / §10.1）
//
// 本文件只测宏文法与顶层装配的集成行为（断言 builtin/* 规则键、MacroExpId、
// 关键字/标识符子类型等）。parser 引擎本身（节点组合子、表达式、块/语句规则，
// 自包含迷你文法）的单元测试见 test/parser_test.cpp。
//
// 所有输入统一带尾随换行（与 tokenizer 测试同一约定）。
// 装配 helper 复刻 CompileContext（compile.hpp）构造的内置环境装配（oracle: parser.md §8 / macro.md §3.3）。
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
#include "../src/biuc/macro.hpp"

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

    // 复刻 CompileContext（compile.hpp）构造的内置环境装配：commonBlock
    // （expression-stmt + pass + 宏规则；装配细节见 docs/grammar/parser.md §8 与
    // docs/grammar/macro.md §3.3；关键词谓词按值捕获 keywords，故解析期间须保持
    // 集合存活）
    BlockRule::Ptr makeStandardBlock(std::shared_ptr<std::set<std::u8string>> &keywords)
    {
        auto commonExp = std::make_shared<Expression>();
        auto expStmt = std::make_shared<StmtRule>(RuleKey{u8"builtin", u8"expression-stmt"}, 0, commonExp, nullptr);
        auto commonBlock = std::make_shared<BlockRule>(BlockRule{expStmt});
        commonBlock->rule = {u8"builtin", u8"commonBlock"};

        keywords->insert(u8"pass");
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"builtin", u8"pass"},
            0,
            TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"pass"},
            nullptr));

        // initMacrosStmt 现同时注册四条宏语句规则的语义检查 TransformRule（见 macro.hpp）；
        // 文法测试不消费 transforms，本地建空表传入即可。
        std::vector<TransformRule> transforms;
        initMacrosStmt(commonBlock, keywords, transforms);
        return commonBlock;
    }

    // 完整解析：文本 → Tokenizer → TokenStream → 标准装配 → BlockRule::parse(0)
    AST parseAll(const std::string &text, const std::string &filename = "test.biu")
    {
        auto tok = makeTok(text, filename);
        TokenStream stream(std::move(tok));
        auto keywords = std::make_shared<std::set<std::u8string>>();
        initStandardTokenStream(stream, keywords);
        auto block = makeStandardBlock(keywords);
        return block->parse(stream, 0);
    }

    // 解析直至抛错，返回 what()；未抛错返回 "<no exception>"
    std::string parseError(const std::string &text, const std::string &filename = "test.biu")
    {
        try
        {
            parseAll(text, filename);
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    // 完整 token 流（标准装配后逐个 next()，TokenStream::debug() 格式）
    std::vector<std::string> collectTokenStream(const std::string &text, const std::string &filename = "test.biu")
    {
        auto tok = makeTok(text, filename);
        TokenStream stream(std::move(tok));
        auto keywords = std::make_shared<std::set<std::u8string>>();
        initStandardTokenStream(stream, keywords);
        // 复刻 CompileContext 装配：插入 pass/macro/import 关键字（影响词法分类 subtype），
        // 否则 demo.biu 的 macro/pass 不会以 keyword（subtype 1）出现
        makeStandardBlock(keywords);
        std::vector<std::string> out;
        for (;;)
        {
            auto tk = stream.next();
            out.push_back(tk.debug());
            if (tk.type == Tokenizer::TokenType::EndOfFile)
                break;
        }
        return out;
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

    // 解析 "macro stmt t None <exp>"，取根 SeqNode 的第 5 个子节点（macro_exp 节点）
    AST macroExpOf(const std::string &expText)
    {
        auto ast = parseAll(std::format("macro stmt t None {}\n", expText));
        const AST *stmt = subAst(ast, 0);
        REQUIRE(stmt != nullptr);
        const AST *root = subAst(*stmt, 0);
        REQUIRE(root != nullptr);
        const AST *exp = subAst(*root, 4);
        REQUIRE(exp != nullptr);
        return *exp;
    }

} // namespace

// ---------------------------------------------------------------------------
// demo.biu 集成（oracle: macro.md §3.1 实测 token 流与 AST）
// ---------------------------------------------------------------------------

TEST_CASE("Macro_DemoBiu.FullTokenStreamAndAst", "[Macro_DemoBiu]")
{
    const std::string demo =
        "macro block demo\n"
        "macro stmt dbgStmt None Keyword(\"debugger\")\n";

    // 完整 token 流（macro.md §3.1，14 个 token；无 `:`、无子块行）
    CHECK(collectTokenStream(demo, "demo.biu") == std::vector<std::string>({
                                                        "<Word,1@1:1> `macro`",
                                                        "<Word,0@1:7> `block`",
                                                        "<Word,0@1:13> `demo`",
                                                        "<EOL,0@1:17> ``",
                                                        "<Word,1@2:1> `macro`",
                                                        "<Word,0@2:7> `stmt`",
                                                        "<Word,0@2:12> `dbgStmt`",
                                                        "<Word,0@2:20> `None`",
                                                        "<Word,0@2:25> `Keyword`",
                                                        "<Symbol,0@2:32> `(`",
                                                        "<Str,0@2:33> `\"debugger\"`",
                                                        "<Symbol,0@2:43> `)`",
                                                        "<EOL,0@2:44> ``",
                                                        "<EndOfFile,0@2:44> ``",
                                                    }));

    // 完整 AST（macro.md §3.1 树全文，逐字符等值）
    auto ast = parseAll(demo, "demo.biu");
    CHECK(ast.debug() ==
          R"(builtin/commonBlock<0> at demo.biu:1:1 [
  builtin/macro_block<0> at demo.biu:1:1 [
    /<0> at demo.biu:1:1 [
      <Word,1@1:1> `macro`
      <Word,0@1:7> `block`
      <Word,0@1:13> `demo`
    ]
  ]
  builtin/macro_stmt<0> at demo.biu:2:1 [
    /<0> at demo.biu:2:1 [
      <Word,1@2:1> `macro`
      <Word,0@2:7> `stmt`
      <Word,0@2:12> `dbgStmt`
      <Word,0@2:20> `None`
      builtin/macro_exp<4> at demo.biu:2:32 [
        builtin/macro_exp<0> at demo.biu:2:25 [
          <Word,0@2:25> `Keyword`
        ]
        /<0> at demo.biu:2:32 [
          <Symbol,0@2:32> `(`
          /<0> at demo.biu:2:33 [
            <Str,0@2:33> `"debugger"`
          ]
          <Symbol,0@2:43> `)`
        ]
      ]
    ]
  ]
]
)");

    // 结构性断言（独立于全文文本）：无 `:`、无子块（macro_stmt 仅含根 SeqNode）
    const AST *stmt = subAst(ast, 1);
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "builtin/macro_stmt");
    REQUIRE(stmt->subNodes.size() == 1); // 仅根 SeqNode；`:` 与子块已从文法移除
}

// 解析前完整 dump token 后再 reset(0) 重解析（CompileContext（compile.hpp）的驱动流程），AST 应一致
TEST_CASE("Macro_DemoBiu.ParseAfterFullTokenDump", "[Macro_DemoBiu]")
{
    const std::string demo =
        "macro block demo\n"
        "macro stmt dbgStmt None Keyword(\"debugger\")\n";

    auto tok = makeTok(demo, "demo.biu");
    TokenStream stream(std::move(tok));
    auto keywords = std::make_shared<std::set<std::u8string>>();
    initStandardTokenStream(stream, keywords);
    auto block = makeStandardBlock(keywords);

    for (;;)
    {
        auto tk = stream.next();
        if (tk.type == Tokenizer::TokenType::EndOfFile)
            break;
    }
    stream.reset(0);
    auto ast = block->parse(stream, 0);
    CHECK(ruleOf(ast) == "builtin/commonBlock");
    CHECK(ast.subNodes.size() == 2);
}

// ---------------------------------------------------------------------------
// §6/§10.1 BlockRule（oracle: parser.md §6、§10.1；macro.md §2）
// ---------------------------------------------------------------------------

TEST_CASE("Macro_Block.MultiLineAtLevelZero", "[Macro_Block]")
{
    auto ast = parseAll("macro block demo\nmacro block demo\n");
    REQUIRE(ast.subNodes.size() == 2);
    CHECK(ruleOf(*subAst(ast, 0)) == "builtin/macro_block");
    CHECK(ruleOf(*subAst(ast, 1)) == "builtin/macro_block");
}

TEST_CASE("Macro_Block.ReverseOrderMatching", "[Macro_Block]")
{
    // 匹配序：macro_stmt > macro_block_add > macro_block > pass > expression-stmt
    // （parseAll 返回顶层块 AST，语句规则在 subNodes[0]）
    auto astPass = parseAll("pass\n");
    const AST *stmtPass = subAst(astPass, 0);
    REQUIRE(stmtPass != nullptr);
    CHECK(ruleOf(*stmtPass) == "builtin/pass");
    // macro block demo：先试 macro_block_add 因缺 `+` 失败复位，再匹配 macro_block
    auto astBlock = parseAll("macro block demo\n");
    const AST *stmtBlock = subAst(astBlock, 0);
    REQUIRE(stmtBlock != nullptr);
    CHECK(ruleOf(*stmtBlock) == "builtin/macro_block");
    auto astAdd = parseAll("macro block a.b + c.d\n");
    const AST *stmtAdd = subAst(astAdd, 0);
    REQUIRE(stmtAdd != nullptr);
    CHECK(ruleOf(*stmtAdd) == "builtin/macro_block_add");
}

TEST_CASE("Macro_Block.BlockParseFailed", "[Macro_Block]")
{
    // expression-stmt 的空表达式永不匹配 → 裸词/裸数字报 block parse failed.（parser.md §8）
    CHECK(parseError("foo\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("123\n") == "test.biu:1:1: block parse failed.");
    // 根节点匹配后行尾必须是 EOL（macro_block 缺 EOL）
    CHECK(parseError("macro block demo foo\n") == "test.biu:1:1: block parse failed.");
}

// ---------------------------------------------------------------------------
// §5 StmtRule 与 §2 宏语句规则（oracle: parser.md §5、macro.md §2）
// ---------------------------------------------------------------------------

TEST_CASE("Macro_Stmt.MacroBlockShape", "[Macro_Stmt]")
{
    auto ast = parseAll("macro block demo\n");
    const AST *stmt = subAst(ast, 0); // 语句 AST（macro_block）
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "builtin/macro_block");
    CHECK(stmt->subId == 0);
    const AST *root = subAst(*stmt, 0); // 根 SeqNode
    REQUIRE(root != nullptr);
    REQUIRE(root->subNodes.size() == 3);
    const TokenStream::Token *t0 = subToken(*root, 0);
    REQUIRE(t0 != nullptr);
    CHECK(t0->data == u8"macro");
    CHECK(t0->subtype == KeywordTokenId); // macro 是关键词（subtype 1）
    CHECK(t0->position.row == 1);
    CHECK(t0->position.col == 1);
    const TokenStream::Token *t1 = subToken(*root, 1);
    CHECK(t1->data == u8"block");
    CHECK(t1->subtype == IdentifierTokenId); // block 按文本匹配的标识符（subtype 0）
    CHECK(t1->position.col == 7);
    const TokenStream::Token *t2 = subToken(*root, 2);
    CHECK(t2->data == u8"demo");
    CHECK(t2->position.col == 13);
}

TEST_CASE("Macro_Stmt.MacroBlockAddShape", "[Macro_Stmt]")
{
    auto ast = parseAll("macro block a.b + c.d\n");
    const AST *stmt = subAst(ast, 0); // 语句 AST（macro_block_add）
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "builtin/macro_block_add");
    const AST *root = subAst(*stmt, 0); // 根 SeqNode
    REQUIRE(root != nullptr);
    REQUIRE(root->subNodes.size() == 5); // macro block <qname> + <qname>
    CHECK(subToken(*root, 0)->data == u8"macro");
    CHECK(subToken(*root, 1)->data == u8"block");

    // qualified_name = RepeatNode{ id . } + id（0..n 次）
    const AST *q1 = subAst(*root, 2);
    REQUIRE(q1 != nullptr);
    REQUIRE(q1->subNodes.size() == 2);
    const AST *rep1 = subAst(*q1, 0);
    REQUIRE(rep1 != nullptr);
    const AST *seg1 = subAst(*rep1, 0);
    REQUIRE(seg1 != nullptr);
    REQUIRE(seg1->subNodes.size() == 2);
    CHECK(subToken(*seg1, 0)->data == u8"a");
    CHECK(subToken(*seg1, 1)->data == u8".");
    CHECK(subToken(*q1, 1)->data == u8"b");

    CHECK(subToken(*root, 3)->data == u8"+");

    const AST *q2 = subAst(*root, 4);
    REQUIRE(q2 != nullptr);
    const AST *rep2 = subAst(*q2, 0);
    REQUIRE(rep2 != nullptr);
    const AST *seg2 = subAst(*rep2, 0);
    REQUIRE(seg2 != nullptr);
    CHECK(subToken(*seg2, 0)->data == u8"c");
    CHECK(subToken(*q2, 1)->data == u8"d");
}

TEST_CASE("Macro_Stmt.MacroStmtCategories", "[Macro_Stmt]")
{
    auto noneAst = parseAll("macro stmt t None x\n");
    const AST *rootNone = subAst(*subAst(noneAst, 0), 0);
    REQUIRE(rootNone != nullptr);
    const TokenStream::Token *cat = subToken(*rootNone, 3);
    REQUIRE(cat != nullptr);
    CHECK(cat->data == u8"None");
    CHECK(cat->subtype == IdentifierTokenId);

    auto qnameAst = parseAll("macro stmt t A.B x\n");
    const AST *rootQ = subAst(*subAst(qnameAst, 0), 0);
    REQUIRE(rootQ != nullptr);
    const AST *qname = subAst(*rootQ, 3);
    REQUIRE(qname != nullptr);
    CHECK(qname->subNodes.size() == 2); // qualified_name 包装（A. + B）
}

TEST_CASE("Macro_Stmt.MacroStmtNoColonNoSubBlock", "[Macro_Stmt]")
{
    // macro_stmt 无 `:`、无子块：根节点匹配后直接以行尾 EOL 结束（macro.md §2）
    auto ast = parseAll("macro stmt t None x\n");
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "builtin/macro_stmt");
    // 语句 AST 仅含根 SeqNode（无 `:` 消费、无子块节点）
    REQUIRE(stmt->subNodes.size() == 1);
    const AST *root = subAst(*stmt, 0);
    REQUIRE(root != nullptr);
    // 根 SeqNode 恰含 5 个节点（macro/stmt/t/None/macro_exp），无尾随 `:`
    REQUIRE(root->subNodes.size() == 5);
    CHECK(subToken(*root, 4) == nullptr); // 第 5 个是 AST（macro_exp），不是 Token
    CHECK(ruleOf(*subAst(*root, 4)) == "builtin/macro_exp");
}

TEST_CASE("Macro_Stmt.MacroStmtEolRequired", "[Macro_Stmt]")
{
    // macro_stmt 根节点后必须直接是行尾 EOL（无 `:` 槽位）
    CHECK(parseError("macro stmt t None x pass\n") == "test.biu:1:1: block parse failed.");
    // 旧式 `:` 语法已移除：`:` 使行尾 EOL 检查落空
    CHECK(parseError("macro stmt t None x:\n") == "test.biu:1:1: block parse failed.");
}

// ---------------------------------------------------------------------------
// §2.6 宏表达式（oracle: macro.md §2.6；经 macro_stmt 集成）
// ---------------------------------------------------------------------------

TEST_CASE("Macro_Exp.Atoms", "[Macro_Exp]")
{
    auto id = macroExpOf("x");
    CHECK(id.subId == 0); // Identifier
    REQUIRE(id.subNodes.size() == 1);
    CHECK(subToken(id, 0)->data == u8"x");
    CHECK(subToken(id, 0)->position.col == 19); // "macro stmt t None " 后第 1 列

    auto str = macroExpOf("\"s\"");
    CHECK(str.subId == 1); // Str
    CHECK(subToken(str, 0)->data == u8"\"s\"");

    auto int_ = macroExpOf("123");
    CHECK(int_.subId == 2); // Int
    CHECK(subToken(int_, 0)->data == u8"123");
}

TEST_CASE("Macro_Exp.SubExp", "[Macro_Exp]")
{
    // VarLike 不建 wrapper：`( x )` 直接得到内层 SeqNode（rule 空、subId 0），
    // 子节点 = `(` + 表达式 + `)`（见 parser_test.cpp Parser_Expression.SubExp 注释）
    auto ast = macroExpOf("( x )");
    CHECK(ast.subId == 0);
    REQUIRE(ast.subNodes.size() == 3);
    CHECK(subToken(ast, 0)->data == u8"(");
    CHECK(subAst(ast, 1)->subId == 0); // 内嵌 Identifier
    CHECK(subToken(ast, 2)->data == u8")");
}

TEST_CASE("Macro_Exp.Def", "[Macro_Exp]")
{
    auto noArg = macroExpOf("x()");
    CHECK(noArg.subId == 4); // Def
    CHECK(subAst(noArg, 0)->subId == 0);
    const AST *seq = subAst(noArg, 1); // `( <str?> )` 子规则 SeqNode
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 3);
    CHECK(subToken(*seq, 0)->data == u8"(");
    CHECK(subAst(*seq, 1)->subNodes.empty()); // RepeatNode{Str,0,1} 空匹配
    CHECK(subToken(*seq, 2)->data == u8")");

    auto withArg = macroExpOf("x(\"dbg\")");
    CHECK(withArg.subId == 4);
    const AST *seq2 = subAst(withArg, 1);
    REQUIRE(seq2 != nullptr);
    const AST *repeat = subAst(*seq2, 1);
    REQUIRE(repeat != nullptr);
    REQUIRE(repeat->subNodes.size() == 1);
    CHECK(subToken(*repeat, 0)->data == u8"\"dbg\"");
}

TEST_CASE("Macro_Exp.Repeat", "[Macro_Exp]")
{
    auto inf = macroExpOf("x(1, inf)");
    CHECK(inf.subId == 5); // Repeat
    const AST *seq = subAst(inf, 1);
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 5); // ( Int , (Int|inf) )
    CHECK(subToken(*seq, 1)->data == u8"1");
    CHECK(subToken(*seq, 3)->data == u8"inf"); // `inf` 是文本为 inf 的标识符
    CHECK(subToken(*seq, 4)->data == u8")");

    auto max = macroExpOf("x(2, 5)");
    CHECK(max.subId == 5);
    CHECK(subToken(*subAst(max, 1), 3)->data == u8"5");
}

TEST_CASE("Macro_Exp.Member", "[Macro_Exp]")
{
    auto ast = macroExpOf("x.y");
    CHECK(ast.subId == 6); // Member
    CHECK(subAst(ast, 0)->subId == 0);
    const AST *seq = subAst(ast, 1); // `.` + identifier
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 2);
    CHECK(subToken(*seq, 0)->data == u8".");
    CHECK(subToken(*seq, 1)->data == u8"y");

    // 链式左结合：a.b.c → Member(Member(a,b), c)
    auto chain = macroExpOf("a.b.c");
    CHECK(chain.subId == 6);
    CHECK(subAst(chain, 0)->subId == 6);

    // 后缀可作用于括号分组： (x).y
    auto grouped = macroExpOf("(x).y");
    CHECK(grouped.subId == 6);
    const AST *lhs = subAst(grouped, 0);
    REQUIRE(lhs != nullptr);
    CHECK(lhs->subId == 0); // `(x)` = 内层 SeqNode（VarLike 不建 wrapper）
    REQUIRE(lhs->subNodes.size() == 3);
    CHECK(subAst(*lhs, 1)->subId == 0); // 内嵌 Identifier x
}

TEST_CASE("Macro_Exp.BinaryAndPrecedence", "[Macro_Exp]")
{
    auto seq = macroExpOf("x + y");
    CHECK(seq.subId == 7); // Seq
    CHECK(subAst(seq, 0)->subId == 0);
    CHECK(subAst(seq, 1)->subId == 0);

    auto sel = macroExpOf("x | y");
    CHECK(sel.subId == 8); // Select

    // `+` 优先级高于 `|`：x + y | z → Select(Seq(x,y), z)
    auto p1 = macroExpOf("x + y | z");
    CHECK(p1.subId == 8);
    CHECK(subAst(p1, 0)->subId == 7);
    CHECK(subAst(p1, 1)->subId == 0);

    // x | y + z → Select(x, Seq(y,z))
    auto p2 = macroExpOf("x | y + z");
    CHECK(p2.subId == 8);
    CHECK(subAst(p2, 0)->subId == 0);
    CHECK(subAst(p2, 1)->subId == 7);

    // 左结合：x + y + z → Seq(Seq(x,y), z)
    auto left = macroExpOf("x + y + z");
    CHECK(left.subId == 7);
    CHECK(subAst(left, 0)->subId == 7);
    CHECK(subAst(left, 1)->subId == 0);
}

TEST_CASE("Macro_Exp.InvalidForms", "[Macro_Exp]")
{
    // 二元缺右操作数
    CHECK(parseError("macro stmt t None x +\n") == "test.biu:1:1: block parse failed.");
    // `x(2)`：Def 与 Repeat 均失败，`(` 无其他匹配 → 表达式只消费 x，随后行尾 EOL 检查落空
    CHECK(parseError("macro stmt t None x(2)\n") == "test.biu:1:1: block parse failed.");
    // 表达式处出现关键字（subtype 1，如 macro/pass）：Identifier 原子只认 (Word, 0) → 匹配失败
    // （`block`/`stmt` 是 subtype-0 标识符，可作原子，故不在此列）
    CHECK(parseError("macro stmt t None macro\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("macro stmt t None pass\n") == "test.biu:1:1: block parse failed.");
}

// ---------------------------------------------------------------------------
// macro_import 语句（oracle: macro.md §2.8 原子词形 Keyword("import") + qualified_name）
// ---------------------------------------------------------------------------

TEST_CASE("Macro_Import.ImportIsKeyword", "[Macro_Import]")
{
    // import 已注册为关键字（initMacrosStmt 词表 macro/pass/import，oracle: macro.md §2.8）
    // → 词法分类为 subtype 1（KeywordTokenId），与 block 等普通标识符（subtype 0）不同。
    auto toks = collectTokenStream("import\n");
    REQUIRE(toks.size() == 3);
    CHECK(toks[0] == "<Word,1@1:1> `import`");
    CHECK(toks[1] == "<EOL,0@1:7> ``");
    CHECK(toks[2] == "<EndOfFile,0@1:7> ``");

    // block 不受影响：仍为 subtype-0 标识符
    auto toks2 = collectTokenStream("block\n");
    REQUIRE(toks2.size() == 3);
    CHECK(toks2[0] == "<Word,0@1:1> `block`");
}

TEST_CASE("Macro_Import.SingleSegmentAst", "[Macro_Import]")
{
    // macro import lib.vec（oracle: macro.md §2.8）：qualified_name 为共享派生规则（§2.2），
    // 形如 (Identifier() + ".")(0, inf) + Identifier()。
    auto ast = parseAll("macro import lib.vec\n");
    CHECK(ruleOf(ast) == "builtin/commonBlock");
    REQUIRE(ast.subNodes.size() == 1);

    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "builtin/macro_import");
    CHECK(stmt->subId == 0);
    CHECK(stmt->position.row == 1);
    CHECK(stmt->position.col == 1);

    const AST *root = subAst(*stmt, 0);
    REQUIRE(root != nullptr);
    REQUIRE(root->subNodes.size() == 3);
    // Keyword("macro")：关键字 token，具体值 macro
    const auto *macroTok = subToken(*root, 0);
    REQUIRE(macroTok != nullptr);
    CHECK(macroTok->type == Tokenizer::TokenType::Word);
    CHECK(macroTok->subtype == KeywordTokenId);
    CHECK(std::string(macroTok->data.begin(), macroTok->data.end()) == "macro");
    CHECK(macroTok->position.row == 1);
    CHECK(macroTok->position.col == 1);
    // Keyword("import")：关键字 token，具体值 import
    const auto *importTok = subToken(*root, 1);
    REQUIRE(importTok != nullptr);
    CHECK(importTok->type == Tokenizer::TokenType::Word);
    CHECK(importTok->subtype == KeywordTokenId);
    CHECK(std::string(importTok->data.begin(), importTok->data.end()) == "import");
    CHECK(importTok->position.row == 1);
    CHECK(importTok->position.col == 7);

    // qualified_name：RepeatNode{(Identifier() + ".")(0,inf)} + Identifier()
    const AST *qname = subAst(*root, 2);
    REQUIRE(qname != nullptr);
    REQUIRE(qname->subNodes.size() == 2);
    const AST *repeat = subAst(*qname, 0);
    REQUIRE(repeat != nullptr);
    REQUIRE(repeat->subNodes.size() == 1); // 1 次迭代：lib.
    const AST *seg = subAst(*repeat, 0);
    REQUIRE(seg != nullptr);
    REQUIRE(seg->subNodes.size() == 2);
    const auto *libTok = subToken(*seg, 0);
    REQUIRE(libTok != nullptr);
    CHECK(libTok->subtype == IdentifierTokenId);
    CHECK(std::string(libTok->data.begin(), libTok->data.end()) == "lib");
    CHECK(libTok->position.row == 1);
    CHECK(libTok->position.col == 14);
    const auto *dotTok = subToken(*seg, 1);
    REQUIRE(dotTok != nullptr);
    CHECK(dotTok->type == Tokenizer::TokenType::Symbol);
    CHECK(std::string(dotTok->data.begin(), dotTok->data.end()) == ".");
    CHECK(dotTok->position.row == 1);
    CHECK(dotTok->position.col == 17);
    const auto *vecTok = subToken(*qname, 1);
    REQUIRE(vecTok != nullptr);
    CHECK(vecTok->subtype == IdentifierTokenId);
    CHECK(std::string(vecTok->data.begin(), vecTok->data.end()) == "vec");
    CHECK(vecTok->position.row == 1);
    CHECK(vecTok->position.col == 18);
}

TEST_CASE("Macro_Import.MultiSegment", "[Macro_Import]")
{
    // 多段限定名 a.b.c：RepeatNode 迭代 2 次（a. b.）+ 尾段 c
    auto ast = parseAll("macro import a.b.c\n");
    REQUIRE(ast.subNodes.size() == 1);
    const AST *stmt = subAst(ast, 0);
    REQUIRE(stmt != nullptr);
    CHECK(ruleOf(*stmt) == "builtin/macro_import");
    const AST *root = subAst(*stmt, 0);
    REQUIRE(root != nullptr);
    const AST *qname = subAst(*root, 2);
    REQUIRE(qname != nullptr);
    REQUIRE(qname->subNodes.size() == 2);
    const AST *repeat = subAst(*qname, 0);
    REQUIRE(repeat != nullptr);
    REQUIRE(repeat->subNodes.size() == 2);
    const auto *cTok = subToken(*qname, 1);
    REQUIRE(cTok != nullptr);
    CHECK(std::string(cTok->data.begin(), cTok->data.end()) == "c");
}

TEST_CASE("Macro_Import.KeywordSegmentFailsAtParse", "[Macro_Import]")
{
    // oracle: macro.md §2.8 —— 关键字段包名在解析期即失败：关键字（macro/pass/import）
    // 恒为 subtype-1（KeywordTokenId），qualified_name 只消费 subtype-0 标识符，
    // 关键字段作包名段时解析失败 → block parse failed.。此即「编译时无法正确识别时
    // 的潜在报错覆盖」——语义检查阶段不再显式校验关键字（compile.hpp 构造器 macroSemanticCheck）。
    CHECK(parseError("macro import lib.import\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("macro import lib.pass\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("macro import lib.macro\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("macro import import\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("macro import pass\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("macro import macro\n") == "test.biu:1:1: block parse failed.");
}
