// 单元测试：宏文法 + 顶层装配集成（CompileContext 式装配）
//
// 测试基准（oracle）：
//   docs/grammar/macro.md
//     §2    语句文法（macro_block / macro_block_add / macro_stmt，匹配序）
//     §2.6  宏表达式文法（优先级表与 MacroExpId）
//     §2.7  原子词形（Keyword("...") / Identifier() / Identifier("...")）
//     §3.1  demo.biu 实测 token 流与 AST
//     §3.2  已知问题与限制
//   docs/grammar/tokenizer.md（§3.1 终结符定义：keyword 词表 = macro/pass/import +
//     not/is/and/xor/or/await + Self；block/stmt/None/inf 为 subtype-0 标识符）
//   docs/grammar/parser.md（§5 StmtRule / §6 BlockRule / §8 顶层装配 / §10.1）
//
// 本文件测试宏文法与顶层装配的集成行为（断言 builtin/* 规则键、MacroExpId、
// 关键字/标识符子类型等；Macro_Block.ExpressionStmt 亦断言表达式语句产生的
// commonExp 节点 subId = CommonExpId）。commonExp 一般表达式文法的专项测试
// （CommonExp.* 用例组，14 个用例）已拆分至 test/common_exp_test.cpp。
// 共享装配/解析辅助 makeStream / makeTok / makeStandardBlock / parseAll /
// parseError / collectTokenStream / subAst / subToken / ruleOf 见
// test/grammar_test_util.hpp；本文件保留宏专用辅助 macroExpOf。
// parser 引擎本身（节点组合子、表达式、块/语句规则，自包含迷你文法）的单元测试见
// test/parser_test.cpp。
//
// 所有输入统一带尾随换行（与 tokenizer 测试同一约定）。
// 装配 helper 复刻 CompileContext（compile.hpp）构造的内置环境装配（oracle: parser.md §8 / macro.md §3.3）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；std::u8string /
// char8_t 字符串的打印特化见 test/catch2_u8string_maker.hpp。

#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"

#include <format>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "grammar_test_util.hpp"

using namespace biuc;

namespace
{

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
                                                        "<Word,1@1:7> `block`",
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
      <Word,1@1:7> `block`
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
    // commonExp 装配后（docs/grammar/exp.md），裸标识符/数字/字符串单行已可解析为
    // expression-stmt（见 Macro_Block.ExpressionStmt），此处仅保留真正失败的句子：
    // 根节点匹配后行尾必须是 EOL（macro_block 匹配后缺 EOL）
    CHECK(parseError("macro block demo foo\n") == "test.biu:1:1: block parse failed.");
    // 词形运算符关键字不可作表达式原子
    CHECK(parseError("not\n") == "test.biu:1:1: block parse failed.");
    // 前缀缺操作数（fold 需要 ≥2 元素）
    CHECK(parseError("-\n") == "test.biu:1:1: block parse failed.");
}

TEST_CASE("Macro_Block.ExpressionStmt", "[Macro_Block]")
{
    // expression-stmt 从「空表达式占位」（此前 foo/123 报 block parse failed.，
    // parser.md §8）转为可用：commonExp 已装配（docs/grammar/exp.md、exp.hpp）
    auto astFoo = parseAll("foo\n");
    CHECK(ruleOf(astFoo) == "builtin/commonBlock");
    REQUIRE(astFoo.subNodes.size() == 1);
    const AST *stmtFoo = subAst(astFoo, 0);
    REQUIRE(stmtFoo != nullptr);
    CHECK(ruleOf(*stmtFoo) == "builtin/expression-stmt");
    REQUIRE(stmtFoo->subNodes.size() == 1); // 表达式语句仅含表达式节点（无子块槽）
    const AST *expFoo = subAst(*stmtFoo, 0);
    REQUIRE(expFoo != nullptr);
    CHECK(expFoo->subId == static_cast<size_t>(CommonExpId::Var));
    REQUIRE(expFoo->subNodes.size() == 1);
    CHECK(subToken(*expFoo, 0)->data == u8"foo");

    auto astNum = parseAll("123\n");
    const AST *stmtNum = subAst(astNum, 0);
    REQUIRE(stmtNum != nullptr);
    CHECK(ruleOf(*stmtNum) == "builtin/expression-stmt");
    const AST *expNum = subAst(*stmtNum, 0);
    REQUIRE(expNum != nullptr);
    CHECK(expNum->subId == static_cast<size_t>(CommonExpId::Int));

    auto astStr = parseAll("\"s\"\n");
    const AST *expStr = subAst(*subAst(astStr, 0), 0);
    REQUIRE(expStr != nullptr);
    CHECK(expStr->subId == static_cast<size_t>(CommonExpId::Str));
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
    // block 是关键字词形（docs/grammar/loop.md §1 把 block 注册为关键字；
    // macro.md 的 `macro block` 因此按 Keyword("block") 匹配，subtype = 1）
    CHECK(t1->subtype == KeywordTokenId);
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
// import 关键字（oracle: macro.md §2 原子词形 Keyword("import")；保留字，宏引入
// 改由编译器注释 #biu:macro 触发，见 docs/compile.md §6.4 / test/compile_test.cpp）
// ---------------------------------------------------------------------------

TEST_CASE("Macro_Import.ImportIsKeyword", "[Macro_Import]")
{
    // import 已注册为关键字（initMacrosStmt 词表 macro/pass/import，oracle: macro.md §2；
    // import 为将来 import 语句预留的保留字，docs/compile.md §6.1）
    // → 词法分类为 subtype 1（KeywordTokenId），与 block 等普通标识符（subtype 0）不同。
    auto toks = collectTokenStream("import\n");
    REQUIRE(toks.size() == 3);
    CHECK(toks[0] == "<Word,1@1:1> `import`");
    CHECK(toks[1] == "<EOL,0@1:7> ``");
    CHECK(toks[2] == "<EndOfFile,0@1:7> ``");

    // block 同样是关键字（docs/grammar/loop.md §1 的 blockStmt 把它注册为关键字）
    auto toks2 = collectTokenStream("block\n");
    REQUIRE(toks2.size() == 3);
    CHECK(toks2[0] == "<Word,1@1:1> `block`");
}

// ---------------------------------------------------------------------------
// commonExp 一般表达式文法（CommonExp.* 用例组，14 个用例）已拆分为独立文件
// test/common_exp_test.cpp（连同 CommonExp 专用辅助 expAstOf / isExp 一并迁出）。
// 共享装配/解析辅助 makeStream / makeTok / makeStandardBlock / parseAll /
// parseError / collectTokenStream / subAst / subToken / ruleOf 见
// test/grammar_test_util.hpp（宏用例与 CommonExp 用例共用）。
// ---------------------------------------------------------------------------
