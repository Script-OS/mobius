// 单元测试：commonExp 一般表达式文法（CommonExp.* 用例组，15 个用例）
//
// 测试基准（oracle）：
//   docs/grammar/exp.md（commonExp 一般表达式文法全文：14 层运算符优先级表、
//     原子、词形保留字、列表文法与已知解析限制；§8 实现与测试基准）
//   docs/grammar/tokenizer.md（§3.1 终结符定义：keyword 词表含 not/is/and/xor/or/await 与 Self/self；完整 35 词见该节）
//   docs/grammar/parser.md（§5 StmtRule / §6 BlockRule / §8 顶层装配）
//
// 本组用例原为 test/macro_test.cpp 文末的 CommonExp.* 用例组，本轮拆分独立成
// 文件（TEST_CASE 名与 tag `[CommonExp]` 逐字未变，catch_discover_tests 注册的
// ctest 用例名不变）。共享装配/解析辅助 makeStream / makeTok / makeStandardBlock /
// parseAll / parseError / collectTokenStream / subAst / subToken / ruleOf 见
// test/grammar_test_util.hpp；CommonExp 专用 expAstOf（顶层表达式解析）与 isExp
// （CommonExpId 子规则断言）定义于本文件匿名命名空间。
// parser 引擎本身（节点组合子、表达式、块/语句规则，自包含迷你文法）的单元测试见
// test/parser_test.cpp。
//
// 所有输入统一带尾随换行（与 tokenizer 测试同一约定）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；std::u8string /
// char8_t 字符串的打印特化见 test/catch2_u8string_maker.hpp。

#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"

#include <format>
#include <string>
#include <vector>

#include "grammar_test_util.hpp"

using namespace biuc;

namespace
{

    // 顶层表达式解析：单行文本 → expression-stmt → 返回表达式节点（语句 AST 的唯一
    // 子节点；表达式节点的 rule = builtin/expression-stmt——VarLike 的括号/函数类型
    // 例外：直接返回内层 SeqNode（rule 空、subId 0），见 CommonExp_SubExp 注释）
    AST expAstOf(const std::string &expText)
    {
        auto ast = parseAll(std::format("{}\n", expText));
        REQUIRE(ruleOf(ast) == "builtin/commonBlock");
        REQUIRE(ast.subNodes.size() == 1);
        const AST *stmt = subAst(ast, 0);
        REQUIRE(stmt != nullptr);
        REQUIRE(ruleOf(*stmt) == "builtin/expression-stmt");
        REQUIRE(stmt->subNodes.size() == 1);
        const AST *exp = subAst(*stmt, 0);
        REQUIRE(exp != nullptr);
        return *exp;
    }

    // commonExp 表达式节点 subId 断言（CommonExpId 即文法 subId，exp.md 优先级表）
    bool isExp(const AST &ast, CommonExpId id)
    {
        return ast.subId == static_cast<size_t>(id);
    }

} // namespace

// ---------------------------------------------------------------------------
// commonExp 一般表达式文法测试组（用例自 test/macro_test.cpp 拆分迁入；oracle:
// docs/grammar/exp.md；装配见 exp.hpp / compile.hpp ctor / grammar_test_util.hpp
// makeStandardBlock——三处引同一 initCommonExp）
// ---------------------------------------------------------------------------

TEST_CASE("CommonExp_Keywords", "[CommonExp]")
{
    // not/is/and/xor/or/await 与 Self 由 initCommonExp 插入 keywordSet → 词法分类
    // subtype 1（保留字，不可作标识符/成员名；oracle: exp.md §终结符/§4）
    auto toks = collectTokenStream("not is and xor or await Self\n");
    REQUIRE(toks.size() == 9);
    CHECK(toks[0] == "<Word,1@1:1> `not`");
    CHECK(toks[1] == "<Word,1@1:5> `is`");
    CHECK(toks[2] == "<Word,1@1:8> `and`");
    CHECK(toks[3] == "<Word,1@1:12> `xor`");
    CHECK(toks[4] == "<Word,1@1:16> `or`");
    CHECK(toks[5] == "<Word,1@1:19> `await`");
    // Self 与六个词形运算符同为关键字（subtype 1）：只能靠词形区分，故 wordMap 用
    // 精确词形键登记为独立原子（CommonExpId::Self），见 CommonExp_Atoms
    CHECK(toks[6] == "<Word,1@1:25> `Self`");
    CHECK(toks[7] == "<EOL,0@1:29> ``");
    CHECK(toks[8] == "<EndOfFile,0@1:29> ``");
}

TEST_CASE("CommonExp_SelfKeyword", "[CommonExp]")
{
    // 小写 self 与大写 Self 都是保留关键字原子，但语义分离：self 读取函数对象
    // receiver，Self 构造当前类型占位符。
    auto toks = collectTokenStream("self Self\n");
    REQUIRE(toks.size() == 4);
    CHECK(toks[0] == "<Word,1@1:1> `self`");
    CHECK(toks[1] == "<Word,1@1:6> `Self`");
    CHECK(toks[2] == "<EOL,0@1:10> ``");
    CHECK(toks[3] == "<EndOfFile,0@1:10> ``");

    auto selfValue = expAstOf("self");
    CHECK(isExp(selfValue, CommonExpId::SelfReceiver));
    REQUIRE(selfValue.subNodes.size() == 1);
    CHECK(subToken(selfValue, 0)->data == u8"self");
    CHECK(subToken(selfValue, 0)->subtype == KeywordTokenId);

    auto selfType = expAstOf("Self");
    CHECK(isExp(selfType, CommonExpId::Self));
    CHECK(subToken(selfType, 0)->data == u8"Self");

    // 保留字不能当参数名、局部变量名、成员名或具名实参名。
    CHECK(parseError("def f(self: Int) -> Any:\n    return self\n") != "<no exception>");
    CHECK(parseError("let self: Any = None\n") != "<no exception>");
    CHECK(parseError("a.self\n") != "<no exception>");
    CHECK(parseError("f(self = 1)\n") != "<no exception>");
}

TEST_CASE("CommonExp_Atoms", "[CommonExp]")
{
    auto var = expAstOf("foo");
    CHECK(isExp(var, CommonExpId::Var));
    REQUIRE(var.subNodes.size() == 1);
    CHECK(subToken(var, 0)->data == u8"foo");
    CHECK(subToken(var, 0)->subtype == IdentifierTokenId);

    auto int_ = expAstOf("123");
    CHECK(isExp(int_, CommonExpId::Int));
    CHECK(subToken(int_, 0)->data == u8"123");

    // Str：单引号/双引号均可（StrRE，tokenizer.md §词法）
    auto str = expAstOf("\"s\"");
    CHECK(isExp(str, CommonExpId::Str));
    CHECK(subToken(str, 0)->data == u8"\"s\"");
    auto str2 = expAstOf("'s'");
    CHECK(isExp(str2, CommonExpId::Str));
    CHECK(subToken(str2, 0)->data == u8"'s'");

    // Float：独立 TokenType::Float 原子（与 Int 同层）
    auto flt = expAstOf("1.5");
    CHECK(isExp(flt, CommonExpId::Float));
    REQUIRE(flt.subNodes.size() == 1);
    CHECK(subToken(flt, 0)->data == u8"1.5");
    CHECK(subToken(flt, 0)->subtype == 0);
    auto mixed = expAstOf("1 + 1.5");
    CHECK(isExp(mixed, CommonExpId::Add));
    CHECK(isExp(*subAst(mixed, 0), CommonExpId::Int));
    CHECK(isExp(*subAst(mixed, 1), CommonExpId::Float));
    auto negFloat = expAstOf("-1.5");
    CHECK(isExp(negFloat, CommonExpId::Neg));
    CHECK(isExp(*subAst(negFloat, 0), CommonExpId::Float));

    // Self：关键字原子（wordMap 用精确词形键登记，token 子类型为 KeywordTokenId）→
    // CommonExpId::Self；含义 = 构造表示「当前类型」的无名 TypeVar（exp.md §4，
    // 语义化属后续轮次）
    auto self = expAstOf("Self");
    CHECK(isExp(self, CommonExpId::Self));
    REQUIRE(self.subNodes.size() == 1);
    CHECK(subToken(self, 0)->data == u8"Self");
    CHECK(subToken(self, 0)->subtype == KeywordTokenId);

    // 原子可作任意操作数：1 + Self → Add(Int, Self)（与 Var/Int/Str 同层同级）
    auto selfAdd = expAstOf("1 + Self");
    CHECK(isExp(selfAdd, CommonExpId::Add));
    CHECK(isExp(*subAst(selfAdd, 0), CommonExpId::Int));
    CHECK(isExp(*subAst(selfAdd, 1), CommonExpId::Self));
}

TEST_CASE("CommonExp_SubExp", "[CommonExp]")
{
    // VarLike 不建 wrapper：`( expr )` 直接得到内层 SeqNode（rule 空、subId 0），
    // 子节点 = `(` + 表达式 + `)`（与 Macro_Exp.SubExp 同引擎行为）
    auto ast = expAstOf("(a + b)");
    CHECK(ast.subId == 0);
    REQUIRE(ast.subNodes.size() == 3);
    CHECK(subToken(ast, 0)->data == u8"(");
    const AST *inner = subAst(ast, 1);
    REQUIRE(inner != nullptr);
    CHECK(isExp(*inner, CommonExpId::Add));
    CHECK(subToken(ast, 2)->data == u8")");
}

TEST_CASE("CommonExp_Precedence", "[CommonExp]")
{
    // `*`(层3) 紧于 `+`(层4)：1 + 2 * 3 → Add(1, Mul(2,3))
    auto p1 = expAstOf("1 + 2 * 3");
    CHECK(isExp(p1, CommonExpId::Add));
    CHECK(isExp(*subAst(p1, 0), CommonExpId::Int));
    const AST *rhs1 = subAst(p1, 1);
    REQUIRE(rhs1 != nullptr);
    CHECK(isExp(*rhs1, CommonExpId::Mul));

    auto p2 = expAstOf("2 * 3 + 1");
    CHECK(isExp(p2, CommonExpId::Add));
    CHECK(isExp(*subAst(p2, 0), CommonExpId::Mul));
    CHECK(isExp(*subAst(p2, 1), CommonExpId::Int));

    // 括号（层0 SubExp）改变结合：(1 + 2) * 3 → Mul(SubExp(Add), 3)
    auto p3 = expAstOf("(1 + 2) * 3");
    CHECK(isExp(p3, CommonExpId::Mul));
    const AST *lhs3 = subAst(p3, 0);
    REQUIRE(lhs3 != nullptr);
    REQUIRE(lhs3->subNodes.size() == 3);
    CHECK(subToken(*lhs3, 0)->data == u8"(");
    CHECK(isExp(*subAst(*lhs3, 1), CommonExpId::Add));
    CHECK(subToken(*lhs3, 2)->data == u8")");

    // 同层 Binary 左结合：a - b - c → Sub(Sub(a,b), c)
    auto p4 = expAstOf("a - b - c");
    CHECK(isExp(p4, CommonExpId::Sub));
    CHECK(isExp(*subAst(p4, 0), CommonExpId::Sub));
    CHECK(isExp(*subAst(p4, 1), CommonExpId::Var));

    // 移位(层5) 紧于 位或(层8)：a << 1 | b → Or(ShiftLeft(a,1), b)
    auto p5 = expAstOf("a << 1 | b");
    CHECK(isExp(p5, CommonExpId::BitOr));
    CHECK(isExp(*subAst(p5, 0), CommonExpId::ShiftLeft));
    CHECK(isExp(*subAst(p5, 1), CommonExpId::Var));

    // 位与(层6) 紧于 位或(层8)：a & b | c → Or(And(a,b), c)
    auto p6 = expAstOf("a & b | c");
    CHECK(isExp(p6, CommonExpId::BitOr));
    CHECK(isExp(*subAst(p6, 0), CommonExpId::BitAnd));
    CHECK(isExp(*subAst(p6, 1), CommonExpId::Var));

    // 层11 三逻辑符同优先级 → 左结合：a or b and c → And(Or(a,b), c)
    auto p7 = expAstOf("a or b and c");
    CHECK(isExp(p7, CommonExpId::And));
    CHECK(isExp(*subAst(p7, 0), CommonExpId::Or));
    CHECK(isExp(*subAst(p7, 1), CommonExpId::Var));

    // 比较(层10) 同层左结合：a == b == c → EQ(EQ(a,b), c)
    auto p8 = expAstOf("a == b == c");
    CHECK(isExp(p8, CommonExpId::EQ));
    CHECK(isExp(*subAst(p8, 0), CommonExpId::EQ));
    CHECK(isExp(*subAst(p8, 1), CommonExpId::Var));

    // 比较(层10) 紧于 逻辑(层11)：a == b and c → And(EQ(a,b), c)
    auto p9 = expAstOf("a == b and c");
    CHECK(isExp(p9, CommonExpId::And));
    CHECK(isExp(*subAst(p9, 0), CommonExpId::EQ));
    CHECK(isExp(*subAst(p9, 1), CommonExpId::Var));

    // Range(层13) 最松、左结合：a : b : c → Range(Range(a,b), c)
    auto p10 = expAstOf("a : b : c");
    CHECK(isExp(p10, CommonExpId::Range));
    CHECK(isExp(*subAst(p10, 0), CommonExpId::Range));
    CHECK(isExp(*subAst(p10, 1), CommonExpId::Var));
}

TEST_CASE("CommonExp_Member", "[CommonExp]")
{
    auto ast = expAstOf("a.b");
    CHECK(isExp(ast, CommonExpId::Member));
    CHECK(isExp(*subAst(ast, 0), CommonExpId::Var)); // 基 a
    const AST *seq = subAst(ast, 1);                 // `.` + 标识符（子规则 SeqNode）
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 2);
    CHECK(subToken(*seq, 0)->data == u8".");
    CHECK(subToken(*seq, 1)->data == u8"b");

    // 链式：a.b.c → Member(Member(a,b), c)
    auto chain = expAstOf("a.b.c");
    CHECK(isExp(chain, CommonExpId::Member));
    CHECK(isExp(*subAst(chain, 0), CommonExpId::Member));
    const AST *seq2 = subAst(chain, 1);
    REQUIRE(seq2 != nullptr);
    CHECK(subToken(*seq2, 1)->data == u8"c");
}

TEST_CASE("CommonExp_FuncCall", "[CommonExp]")
{
    // 空参 f()：列表 = SelectNode 空分支（空 SeqNode，零子节点）
    auto empty = expAstOf("f()");
    CHECK(isExp(empty, CommonExpId::FuncCall));
    CHECK(isExp(*subAst(empty, 0), CommonExpId::Var)); // 基 f
    const AST *seq = subAst(empty, 1);                 // `(` <列表> `)`
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 3);
    CHECK(subToken(*seq, 0)->data == u8"(");
    const AST *list = subAst(*seq, 1);
    REQUIRE(list != nullptr);
    CHECK(list->subNodes.empty()); // 空列表分支
    CHECK(subToken(*seq, 2)->data == u8")");

    // 嵌套调用 f(g(x))：参数为 plain 表达式
    auto nest = expAstOf("f(g(x))");
    CHECK(isExp(nest, CommonExpId::FuncCall));
    const AST *listN = subAst(*subAst(nest, 1), 1);
    REQUIRE(listN != nullptr);
    REQUIRE(listN->subNodes.size() == 3); // [首项, 分隔重复(空), 尾逗号(空)]
    const AST *itemN = subAst(*listN, 0);
    REQUIRE(itemN != nullptr);
    CHECK(isExp(*itemN, CommonExpId::FuncCall)); // 首项 = 纯 plain 表达式（无逗号包装）

    // namedValue：f(a, b = 1,)（named 与 plain 混排 + 尾逗号）
    auto ast = expAstOf("f(a, b = 1,)");
    CHECK(isExp(ast, CommonExpId::FuncCall));
    const AST *list2 = subAst(*subAst(ast, 1), 1);
    REQUIRE(list2 != nullptr);
    REQUIRE(list2->subNodes.size() == 3); // [a, 分隔(b = 1), 尾逗号]

    // 首项 = 纯 plain 表达式（分隔符挂后一元素，不进首项）
    const AST *item0 = subAst(*list2, 0);
    REQUIRE(item0 != nullptr);
    CHECK(isExp(*item0, CommonExpId::Var)); // a

    // 分隔重复 (',' 项)*：唯一子节点 = SeqNode{',' , named(b = 1)}
    const AST *sepRep = subAst(*list2, 1);
    REQUIRE(sepRep != nullptr);
    REQUIRE(sepRep->subNodes.size() == 1);
    const AST *sepChild = subAst(*sepRep, 0);
    REQUIRE(sepChild != nullptr);
    REQUIRE(sepChild->subNodes.size() == 2);
    CHECK(subToken(*sepChild, 0)->data == u8","); // 分隔逗号保留在 AST
    const AST *named = subAst(*sepChild, 1);      // named 分支 = SeqNode{标识符, '=', 表达式}
    REQUIRE(named != nullptr);
    REQUIRE(named->subNodes.size() == 3);
    CHECK(subToken(*named, 0)->data == u8"b");
    CHECK(subToken(*named, 1)->data == u8"=");
    CHECK(isExp(*subAst(*named, 2), CommonExpId::Int)); // 1

    // 尾逗号（独立可选 ',' 节点，仅列表末尾）：逗号 token 保留
    const AST *trail = subAst(*list2, 2);
    REQUIRE(trail != nullptr);
    REQUIRE(trail->subNodes.size() == 1);
    CHECK(subToken(*trail, 0)->data == u8",");

    // 三元素 + 尾逗号 f(a, b, c,)：分隔符恰 2 个（挂在 b、c 前）、尾逗号恰 1 个——
    // 中间分隔逗号不缺失、不被吞（token 全部保留于 AST）
    auto ast3 = expAstOf("f(a, b, c,)");
    CHECK(isExp(ast3, CommonExpId::FuncCall));
    const AST *list3 = subAst(*subAst(ast3, 1), 1);
    REQUIRE(list3 != nullptr);
    REQUIRE(list3->subNodes.size() == 3);
    const AST *sepRep3 = subAst(*list3, 1);
    REQUIRE(sepRep3 != nullptr);
    REQUIRE(sepRep3->subNodes.size() == 2);
    CHECK(subToken(*subAst(*sepRep3, 0), 0)->data == u8",");
    CHECK(subToken(*subAst(*sepRep3, 1), 0)->data == u8",");
    const AST *trail3 = subAst(*list3, 2);
    REQUIRE(trail3 != nullptr);
    REQUIRE(trail3->subNodes.size() == 1);
    CHECK(subToken(*trail3, 0)->data == u8",");
}

TEST_CASE("CommonExp_Index", "[CommonExp]")
{
    auto ast = expAstOf("a[1, 2]");
    CHECK(isExp(ast, CommonExpId::Index));
    const AST *seq = subAst(ast, 1); // `[` <plain 列表> `]`
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 3);
    CHECK(subToken(*seq, 0)->data == u8"[");
    const AST *list = subAst(*seq, 1);
    REQUIRE(list != nullptr);
    REQUIRE(list->subNodes.size() == 3); // [1, 分隔(2), 尾逗号(空)]
    const AST *i0 = subAst(*list, 0);
    REQUIRE(i0 != nullptr);
    CHECK(isExp(*i0, CommonExpId::Int)); // 首项 = 裸 plain 表达式
    const AST *sepRep = subAst(*list, 1);
    REQUIRE(sepRep != nullptr);
    REQUIRE(sepRep->subNodes.size() == 1);
    const AST *sepChild = subAst(*sepRep, 0);
    REQUIRE(sepChild != nullptr);
    REQUIRE(sepChild->subNodes.size() == 2);
    CHECK(subToken(*sepChild, 0)->data == u8","); // 分隔逗号保留在 AST
    CHECK(isExp(*subAst(*sepChild, 1), CommonExpId::Int)); // 2
    CHECK(subToken(*seq, 2)->data == u8"]");

    // 空下标 a[] 现为解析失败（Index 下标列表不允许为空、无 SelectNode 空分支）→
    // 失败锁定见 CommonExp_InvalidForms。此处锁定尾逗号仍合法：a[1, 2,]
    auto tail = expAstOf("a[1, 2,]");
    CHECK(isExp(tail, CommonExpId::Index));
    const AST *seqT = subAst(tail, 1);
    REQUIRE(seqT != nullptr);
    REQUIRE(seqT->subNodes.size() == 3);
    const AST *listT = subAst(*seqT, 1);
    REQUIRE(listT != nullptr);
    REQUIRE(listT->subNodes.size() == 3); // [1, 分隔(2), 尾逗号]
    const AST *sepRepT = subAst(*listT, 1);
    REQUIRE(sepRepT != nullptr);
    REQUIRE(sepRepT->subNodes.size() == 1); // 分隔符恰 1 个（挂 2 前）
    const AST *trailT = subAst(*listT, 2);
    REQUIRE(trailT != nullptr);
    REQUIRE(trailT->subNodes.size() == 1); // 尾逗号恰 1 个
    CHECK(subToken(*trailT, 0)->data == u8",");
    CHECK(subToken(*seqT, 2)->data == u8"]");
}

TEST_CASE("CommonExp_TypeSpec", "[CommonExp]")
{
    // latestValue 的 `{` 命中层1 TypeSpec（与层0 FuncType 的前缀身份由 latestValue 消歧）
    auto ast = expAstOf("x{y = 1}");
    CHECK(isExp(ast, CommonExpId::TypeSpec));
    const AST *seq = subAst(ast, 1);
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 3);
    CHECK(subToken(*seq, 0)->data == u8"{");
    const AST *list = subAst(*seq, 1);
    REQUIRE(list != nullptr);
    REQUIRE(list->subNodes.size() == 3); // [named(y = 1), 分隔重复(空), 尾逗号(空)]
    const AST *named = subAst(*list, 0); // 首项 = 裸 namedValue（无逗号包装）
    REQUIRE(named != nullptr);
    REQUIRE(named->subNodes.size() == 3);
    CHECK(subToken(*named, 0)->data == u8"y");
    CHECK(subToken(*named, 1)->data == u8"=");
    CHECK(isExp(*subAst(*named, 2), CommonExpId::Int));
    CHECK(subToken(*seq, 2)->data == u8"}");

    // plain 特化参数（named 分支先试失败后回退）：x{1}
    auto plain = expAstOf("x{1}");
    CHECK(isExp(plain, CommonExpId::TypeSpec));
    const AST *listP = subAst(*subAst(plain, 1), 1);
    REQUIRE(listP != nullptr);
    REQUIRE(listP->subNodes.size() == 3); // [1, 分隔重复(空), 尾逗号(空)]
    const AST *itemP = subAst(*listP, 0);
    REQUIRE(itemP != nullptr);
    CHECK(isExp(*itemP, CommonExpId::Int)); // 首项 = 裸 plain 表达式

    // 空特化 x{}（SelectNode 空列表分支）
    auto empty = expAstOf("x{}");
    CHECK(isExp(empty, CommonExpId::TypeSpec));
    const AST *repE = subAst(*subAst(empty, 1), 1);
    REQUIRE(repE != nullptr);
    CHECK(repE->subNodes.empty());
}

TEST_CASE("CommonExp_FuncType", "[CommonExp]")
{
    // FuncType（层0 VarLike）：`{` 在 !latestValue 命中；VarLike 不建 wrapper →
    // 子规则 SeqNode 直接为根（rule 空、subId 0）
    auto ast = expAstOf("{a, b -> c}");
    CHECK(ast.subId == 0);
    REQUIRE(ast.subNodes.size() == 5); // { <列表> -> <返回> }
    CHECK(subToken(ast, 0)->data == u8"{");
    const AST *list = subAst(ast, 1);
    REQUIRE(list != nullptr);
    REQUIRE(list->subNodes.size() == 3); // [a, 分隔(b), 尾逗号(空)]
    const AST *p0 = subAst(*list, 0);
    REQUIRE(p0 != nullptr);
    CHECK(isExp(*p0, CommonExpId::Var)); // 首项 = 裸 plain 表达式
    const AST *sepRep = subAst(*list, 1);
    REQUIRE(sepRep != nullptr);
    REQUIRE(sepRep->subNodes.size() == 1);
    const AST *sepChild = subAst(*sepRep, 0);
    REQUIRE(sepChild != nullptr);
    REQUIRE(sepChild->subNodes.size() == 2);
    CHECK(subToken(*sepChild, 0)->data == u8","); // 分隔逗号保留在 AST
    CHECK(isExp(*subAst(*sepChild, 1), CommonExpId::Var)); // b
    CHECK(subToken(ast, 2)->data == u8"->");
    CHECK(isExp(*subAst(ast, 3), CommonExpId::Var)); // 返回 c
    CHECK(subToken(ast, 4)->data == u8"}");

    // 空参数列表 { -> c }：SelectNode 空列表分支
    auto empty = expAstOf("{ -> c}");
    const AST *repE = subAst(empty, 1);
    REQUIRE(repE != nullptr);
    CHECK(repE->subNodes.empty());

    // 尾逗号 {a, -> b}：参数仅 a，尾逗号在列表末尾的独立 ',' 节点
    auto tail = expAstOf("{a, -> b}");
    const AST *listT = subAst(tail, 1);
    REQUIRE(listT != nullptr);
    REQUIRE(listT->subNodes.size() == 3); // [a, 分隔重复(空), 尾逗号]
    const AST *itemT = subAst(*listT, 0);
    REQUIRE(itemT != nullptr);
    CHECK(isExp(*itemT, CommonExpId::Var)); // a
    const AST *trailT = subAst(*listT, 2);
    REQUIRE(trailT != nullptr);
    REQUIRE(trailT->subNodes.size() == 1);
    CHECK(subToken(*trailT, 0)->data == u8",");

    // `-` 与 `->` 是不同 token（tokenizer 单 token）：参数可为前缀表达式 {-a -> b}
    auto negParam = expAstOf("{-a -> b}");
    const AST *listN = subAst(negParam, 1);
    REQUIRE(listN != nullptr);
    REQUIRE(listN->subNodes.size() == 3); // [Neg(a), 分隔重复(空), 尾逗号(空)]
    const AST *itemN = subAst(*listN, 0);
    REQUIRE(itemN != nullptr);
    CHECK(isExp(*itemN, CommonExpId::Neg));

    // `{` 前缀身份 vs 后缀身份的对照用例（TypeSpec 见 CommonExp_TypeSpec）
    auto brace = expAstOf("{1 -> 2}");
    CHECK(brace.subId == 0);
}

TEST_CASE("CommonExp_PreUnary", "[CommonExp]")
{
    // 层2 前缀：Neg / LogicNot / BitNot
    auto neg = expAstOf("-a");
    CHECK(isExp(neg, CommonExpId::Neg));
    CHECK(isExp(*subAst(neg, 0), CommonExpId::Var));

    auto lnot = expAstOf("not a");
    CHECK(isExp(lnot, CommonExpId::LogicNot));
    CHECK(isExp(*subAst(lnot, 0), CommonExpId::Var));

    auto bnot = expAstOf("~a");
    CHECK(isExp(bnot, CommonExpId::BitNot));
    CHECK(isExp(*subAst(bnot, 0), CommonExpId::Var));

    // -x.y → Neg(Member(x, .y))：前缀命中后成员后缀仍可作用
    auto member = expAstOf("-x.y");
    CHECK(isExp(member, CommonExpId::Neg));
    const AST *m = subAst(member, 0);
    REQUIRE(m != nullptr);
    CHECK(isExp(*m, CommonExpId::Member));

    // 前缀作二元操作数：a * -b / a - -b / -a - b
    auto p1 = expAstOf("a * -b");
    CHECK(isExp(p1, CommonExpId::Mul));
    CHECK(isExp(*subAst(p1, 1), CommonExpId::Neg));

    auto p2 = expAstOf("a - -b");
    CHECK(isExp(p2, CommonExpId::Sub));
    CHECK(isExp(*subAst(p2, 1), CommonExpId::Neg));

    auto p3 = expAstOf("-a - b");
    CHECK(isExp(p3, CommonExpId::Sub));
    CHECK(isExp(*subAst(p3, 0), CommonExpId::Neg));
}

TEST_CASE("CommonExp_AwaitAndRange", "[CommonExp]")
{
    // await（层12 PreUnary）：await f() → Await(FuncCall(f))
    auto af = expAstOf("await f()");
    CHECK(isExp(af, CommonExpId::Await));
    const AST *fc = subAst(af, 0);
    REQUIRE(fc != nullptr);
    CHECK(isExp(*fc, CommonExpId::FuncCall));

    // await 比二元（层3-11）松：await a + b → Await(Add(a,b))
    auto ab = expAstOf("await a + b");
    CHECK(isExp(ab, CommonExpId::Await));
    CHECK(isExp(*subAst(ab, 0), CommonExpId::Add));

    // await 作为二元右操作数：a + await b → Add(a, Await(b))
    auto ra = expAstOf("a + await b");
    CHECK(isExp(ra, CommonExpId::Add));
    CHECK(isExp(*subAst(ra, 0), CommonExpId::Var));
    const AST *raRight = subAst(ra, 1);
    REQUIRE(raRight != nullptr);
    CHECK(isExp(*raRight, CommonExpId::Await));
    CHECK(isExp(*subAst(*raRight, 0), CommonExpId::Var));

    // 保持 await 的低优先级关联：右侧后续的 + 仍属于 await 的操作数。
    auto chain = expAstOf("a + await b + c");
    CHECK(isExp(chain, CommonExpId::Add));
    const AST *chainRight = subAst(chain, 1);
    REQUIRE(chainRight != nullptr);
    CHECK(isExp(*chainRight, CommonExpId::Await));
    CHECK(isExp(*subAst(*chainRight, 0), CommonExpId::Add));

    // 前缀可嵌套（await 比 not 松）：await not a → Await(LogicNot(a))
    auto an = expAstOf("await not a");
    CHECK(isExp(an, CommonExpId::Await));
    CHECK(isExp(*subAst(an, 0), CommonExpId::LogicNot));

    // Range（层13 最松，构造 builtin.Range）：a : b → Range(a,b)
    auto r = expAstOf("a : b");
    CHECK(isExp(r, CommonExpId::Range));
    CHECK(isExp(*subAst(r, 0), CommonExpId::Var));
    CHECK(isExp(*subAst(r, 1), CommonExpId::Var));

    // 仅层13 比 await 松：a : await b → Range(a, Await(b))
    auto rw = expAstOf("a : await b");
    CHECK(isExp(rw, CommonExpId::Range));
    CHECK(isExp(*subAst(rw, 1), CommonExpId::Await));
}

TEST_CASE("CommonExp_ComparisonAndIs", "[CommonExp]")
{
    // 层9/10 比较符与 is（data 匹配，tokenizer 保证 <=/>=/==/!= 单 token）
    CHECK(isExp(expAstOf("a < b"), CommonExpId::LT));
    CHECK(isExp(expAstOf("a <= b"), CommonExpId::LE));
    CHECK(isExp(expAstOf("a > b"), CommonExpId::GT));
    CHECK(isExp(expAstOf("a >= b"), CommonExpId::GE));
    CHECK(isExp(expAstOf("a == b"), CommonExpId::EQ));
    CHECK(isExp(expAstOf("a != b"), CommonExpId::NEQ));
    auto is = expAstOf("a is b");
    CHECK(isExp(is, CommonExpId::Is));
    CHECK(isExp(*subAst(is, 0), CommonExpId::Var));
    CHECK(isExp(*subAst(is, 1), CommonExpId::Var));
}

TEST_CASE("CommonExp_ChainedPostfix", "[CommonExp]")
{
    // 链式后缀 f(x)[0].y → Member(Index(FuncCall(f, x), 0), .y)
    auto ast = expAstOf("f(x)[0].y");
    CHECK(isExp(ast, CommonExpId::Member));
    const AST *idx = subAst(ast, 0);
    REQUIRE(idx != nullptr);
    CHECK(isExp(*idx, CommonExpId::Index));
    const AST *call = subAst(*idx, 0);
    REQUIRE(call != nullptr);
    CHECK(isExp(*call, CommonExpId::FuncCall));
}

TEST_CASE("CommonExp_InvalidForms", "[CommonExp]")
{
    // 1) await 作为右操作数由专门规则解析（CommonExp_AwaitAndRange）；缺操作数或
    //    与前缀/运算符组合不完整时仍整体失败。
    CHECK(parseError("a + await\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("a + await + b\n") == "test.biu:1:1: block parse failed.");
    // 2) 连续前缀无操作数介入（fold 需 ≥2 元素）→ 需括号 not (not a)
    CHECK(parseError("not not a\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("- -a\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("~~a\n") == "test.biu:1:1: block parse failed.");
    // 3) 二元缺右操作数 / 前缀缺操作数
    CHECK(parseError("a +\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("a is\n") == "test.biu:1:1: block parse failed.");
    // 4) Index 无 named（纯 plain）：a[x = 1] 的 plain 表达式在 `=` 处截断 → `]` 落空
    CHECK(parseError("a[x = 1]\n") == "test.biu:1:1: block parse failed.");
    // 5) namedValue 的 named 分支要求裸标识符：f((x) = 1) 两分支均失败
    CHECK(parseError("f((x) = 1)\n") == "test.biu:1:1: block parse failed.");
    // 6) FuncType 不能作后缀：x{1 -> 2} 的 `{` 在 latestValue 走层1 TypeSpec（无
    //    `->` 槽）→ 特化列表在 `->` 处落空
    CHECK(parseError("x{1 -> 2}\n") == "test.biu:1:1: block parse failed.");
    // 7) 词形运算符与关键字原子 Self 是保留字（subtype 1）：不可作标识符 / 成员名 /
    //    具名实参名（Self 只能作为独立原子出现）
    CHECK(parseError("not\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("a.not\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("a.is\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("a.Self\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("f(Self = 1)\n") == "test.biu:1:1: block parse failed.");
    // 8) 列表项间分隔逗号必需、尾逗号仅限列表末尾（exp.md §已知限制 列表分隔符）：
    //    分隔符挂「后一元素」，缺分隔符时外层闭合符落空 → 整体失败（不再被静默
    //    接受为多元素列表）；`f(a, b,)`/`{a, -> b}` 等合法尾逗号不受影响
    CHECK(parseError("f(a b)\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("f(a, b c)\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("a[1 2]\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("x{a b}\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("{a b -> c}\n") == "test.biu:1:1: block parse failed.");
    //    双分隔符同样拒绝（项不能以逗号开头）：f(a,, b)
    CHECK(parseError("f(a,, b)\n") == "test.biu:1:1: block parse failed.");
    // 9) Index 下标列表不允许为空（exp.md §5 层1 Index / §7.6）：a[] 无首项 → 非空核心
    //    失败、外层 `]` 落空 → Index 整体解析失败（f()/x{}/{ -> c} 等其余三类空列表仍合法）
    CHECK(parseError("a[]\n") == "test.biu:1:1: block parse failed.");
}


TEST_CASE("CommonExp_ListDictLiterals", "[CommonExp]")
{
    auto list0 = expAstOf("[]");
    CHECK(list0.subId == 0); // VarLike 原始形态，normalize 后才是 ListLiteral
    REQUIRE(subToken(list0, 0) != nullptr);
    CHECK(subToken(list0, 0)->data == u8"[");
    auto list2 = expAstOf("[1, 2,]");
    CHECK(list2.subId == 0);
    REQUIRE(subToken(list2, 0) != nullptr);
    CHECK(subToken(list2, 0)->data == u8"[");

    auto dict2 = expAstOf("{1: 'a', 2: 'b',}");
    CHECK(dict2.subId == 0);
    REQUIRE(subToken(dict2, 0) != nullptr);
    CHECK(subToken(dict2, 0)->data == u8"{");

    auto set1 = expAstOf("{1}");
    CHECK(set1.subId == 0);
    REQUIRE(subToken(set1, 0) != nullptr);
    CHECK(subToken(set1, 0)->data == u8"{");
    auto set2 = expAstOf("{1, 2,}");
    CHECK(set2.subId == 0);

    auto dict1 = expAstOf("{1: 2}");
    CHECK(dict1.subId == 0);
    auto func = expAstOf("{1 -> 2}");
    CHECK(func.subId == 0);
    bool funcArrow = false;
    for (const auto &sub : func.subNodes)
        if (std::holds_alternative<TokenStream::Token>(sub) &&
            std::get<TokenStream::Token>(sub).data == u8"->")
            funcArrow = true;
    CHECK(funcArrow);
    CHECK(isExp(expAstOf("C{Int}"), CommonExpId::TypeSpec));
    CHECK(isExp(expAstOf("a[1]"), CommonExpId::Index));
    auto nested = expAstOf("[[1], {2: 3}]");
    CHECK(nested.subId == 0);
    REQUIRE(subToken(nested, 0) != nullptr);
    CHECK(subToken(nested, 0)->data == u8"[");

    CHECK(parseError("[,]\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("[1,,2]\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("[1 2]\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("{}\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("{1:}\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("{1:2,,3:4}\n") == "test.biu:1:1: block parse failed.");
}



TEST_CASE("CommonExp_SetLiteralNormalization", "[CommonExp]")
{
    auto set1 = expAstOf("{1}");
    normalizeCommonExpVarLike(set1);
    CHECK(isExp(set1, CommonExpId::SetLiteral));

    auto set2 = expAstOf("{1, 2,}");
    normalizeCommonExpVarLike(set2);
    CHECK(isExp(set2, CommonExpId::SetLiteral));

    auto dict = expAstOf("{1: 2}");
    normalizeCommonExpVarLike(dict);
    CHECK(isExp(dict, CommonExpId::DictLiteral));

    auto func = expAstOf("{1 -> 2}");
    normalizeCommonExpVarLike(func);
    CHECK(isExp(func, CommonExpId::FuncType));

    auto nested = expAstOf("{{1}, {2: 3}, [{4}]}");
    normalizeCommonExpVarLike(nested);
    CHECK(isExp(nested, CommonExpId::SetLiteral));

    CHECK(parseError("{}\n") == "test.biu:1:1: block parse failed.");
    CHECK(parseError("{a:b,c}\n") == "test.biu:1:1: block parse failed.");
}
