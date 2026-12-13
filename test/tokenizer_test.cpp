// 单元测试：Tokenizer / TokenStream（Catch2 v3）
//
// 测试基准（oracle）：docs/grammar/tokenizer.md
//   §2  token 流示例（4 行数字片段）
//   §3  Word 子类型系统
//   §4  终结符正则与规则顺序（负向前瞻）
//   §5  缩进处理（blankUnit / Indent / Dedent / wrong indent / 多级跳变）
//   §6  注释（注释以 EOL 返回，data 为注释原文）
//   §7  REPL 模式（replEOF / 缩进回退到 0）
//   §8  错误格式（filename:row:col: reason）
//
// 所有输入统一带尾随换行（规避"末行无换行时行号从 0 计"的实现怪癖，
// 该怪癖仅由 Tokenizer_LastLineNoNewline 用例单独覆盖）。

#include <catch2/catch_all.hpp>

#include <format>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../src/biuc/tokenizer.hpp"

using namespace biuc;

namespace
{

    std::unique_ptr<std::istream> makeStream(const std::string &text)
    {
        return std::make_unique<std::istringstream>(text);
    }

    Tokenizer makeTok(const std::string &text, bool repl = false, const std::string &filename = "test.biu")
    {
        return Tokenizer(filename, makeStream(text), repl);
    }

    std::string typeName(Tokenizer::TokenType t)
    {
        static const std::map<Tokenizer::TokenType, std::string> names{
            {Tokenizer::TokenType::EndOfFile, "EndOfFile"},
            {Tokenizer::TokenType::Indent, "Indent"},
            {Tokenizer::TokenType::Dedent, "Dedent"},
            {Tokenizer::TokenType::EOL, "EOL"},
            {Tokenizer::TokenType::Symbol, "Symbol"},
            {Tokenizer::TokenType::Word, "Word"},
            {Tokenizer::TokenType::Str, "Str"},
            {Tokenizer::TokenType::Int, "Int"},
            {Tokenizer::TokenType::Float, "Float"},
        };
        return names.at(t);
    }

    // 与文档调试输出格式一致（原始 Tokenizer 无子类型，恒为 0）
    std::string fmt(const Tokenizer::Token &tk)
    {
        return std::format("<{},0@{}:{}> `{}`", typeName(tk.type), tk.position.row, tk.position.col,
                           std::string(tk.data.begin(), tk.data.end()));
    }

    std::vector<std::string> collect(Tokenizer &tok)
    {
        std::vector<std::string> out;
        for (;;)
        {
            auto tk = tok.next();
            out.push_back(fmt(tk));
            if (tk.type == Tokenizer::TokenType::EndOfFile)
                break;
        }
        return out;
    }

    // 一直读到抛错为止，返回 what()；未抛错返回 "<no exception>"
    std::string captureError(Tokenizer &tok)
    {
        try
        {
            for (;;)
            {
                auto tk = tok.next();
                if (tk.type == Tokenizer::TokenType::EndOfFile)
                    return "<no exception>";
            }
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    std::shared_ptr<std::set<std::u8string>> standardKeywords()
    {
        auto kw = std::make_shared<std::set<std::u8string>>();
        kw->insert(u8"macro");
        kw->insert(u8"pass");
        return kw;
    }

} // namespace

// ---------------------------------------------------------------------------
// §2  token 流示例
// ---------------------------------------------------------------------------

TEST_CASE("Tokenizer_DocExampleTokenStream.FourLineNumberSample", "[Tokenizer_DocExampleTokenStream]")
{
    auto tok = makeTok("123\n1_000\n3.14\n__foo\n");
    CHECK(collect(tok) == std::vector<std::string>({
                              "<Int,0@1:1> `123`",
                              "<EOL,0@1:4> ``",
                              "<Int,0@2:1> `1_000`",
                              "<EOL,0@2:6> ``",
                              "<Float,0@3:1> `3.14`",
                              "<EOL,0@3:5> ``",
                              "<Word,0@4:1> `__foo`",
                              "<EOL,0@4:6> ``",
                              "<EndOfFile,0@4:6> ``",
                          }));
}

// ---------------------------------------------------------------------------
// §4  符号 / 字符串 / 整数
// ---------------------------------------------------------------------------

TEST_CASE("Tokenizer_MultiCharSymbols.MultiAndSingle", "[Tokenizer_MultiCharSymbols]")
{
    auto multi = makeTok("-> ~> <= >= == !=\n");
    CHECK(collect(multi) == std::vector<std::string>({
                                "<Symbol,0@1:1> `->`",
                                "<Symbol,0@1:4> `~>`",
                                "<Symbol,0@1:7> `<=`",
                                "<Symbol,0@1:10> `>=`",
                                "<Symbol,0@1:13> `==`",
                                "<Symbol,0@1:16> `!=`",
                                "<EOL,0@1:18> ``",
                                "<EndOfFile,0@1:18> ``",
                            }));

    auto single = makeTok("()[]{},.+-*/%~&|^:@=\n");
    auto tokens = collect(single);
    REQUIRE(tokens.size() == 22); // 20 个单字符符号 + EOL + EndOfFile
    for (size_t i = 0; i < 20; ++i)
        CHECK(tokens[i] == std::format("<Symbol,0@1:{}> `{}`", i + 1, std::string(1, "()[]{},.+-*/%~&|^:@="[i])));
    CHECK(tokens[20] == "<EOL,0@1:21> ``");
    CHECK(tokens[21] == "<EndOfFile,0@1:21> ``");
}

TEST_CASE("Tokenizer_StringLiterals.BasicAndEscapes", "[Tokenizer_StringLiterals]")
{
    auto basic = makeTok("'hello'\n\"world\"\n");
    CHECK(collect(basic) == std::vector<std::string>({
                                "<Str,0@1:1> `'hello'`",
                                "<EOL,0@1:8> ``",
                                "<Str,0@2:1> `\"world\"`",
                                "<EOL,0@2:8> ``",
                                "<EndOfFile,0@2:8> ``",
                            }));

    // 转义序列原样保留在 data 中：\n \t \x41 \u0041
    auto esc = makeTok("'a\\n\\t\\x41\\u0041'\n");
    CHECK(collect(esc) == std::vector<std::string>({
                              "<Str,0@1:1> `'a\\n\\t\\x41\\u0041'`",
                              "<EOL,0@1:18> ``",
                              "<EndOfFile,0@1:18> ``",
                          }));

    // 未闭合字符串：无法匹配任何规则 → can't parse
    auto bad = makeTok("'abc\n");
    CHECK(captureError(bad) == "test.biu:1:1: can't parse token here.");
}

TEST_CASE("Tokenizer_FloatRules.ValidAndInvalid", "[Tokenizer_FloatRules]")
{
    // 合法：整数/小数/省略一侧/指数/分隔符
    for (const char *text : {"1.5", "1.", ".5", "1e3", "1E-3", "1.5e10", "1_000.5", "1e1_0"})
    {
        INFO("text: " << text);
        auto toks = collect(*std::make_unique<Tokenizer>(makeTok(std::string(text) + "\n")));
        REQUIRE(toks.size() >= 2);
        CHECK(toks.front().find("<Float,0@1:1> `" + std::string(text) + "`") == 0);
    }

    // 非 Float：Int 仍为 Int；其它不产生覆盖全串的 Float
    auto intTok = makeTok("1 1_000\n");
    auto ints = collect(intTok);
    CHECK(ints[0] == "<Int,0@1:1> `1`");
    CHECK(ints[1] == "<Int,0@1:3> `1_000`");
    auto hasFullFloat = [](const std::string &text) {
        auto tok = makeTok(text + "\n");
        try
        {
            const auto toks = collect(tok);
            for (const auto &line : toks)
                if (line.find("<Float,0@1:1> `" + text + "`") != std::string::npos)
                    return true;
        }
        catch (const std::exception &)
        {
            return false; // 词法错误本身也满足「不产生覆盖全串的 Float」
        }
        return false;
    };
    for (const char *text : {"1.5x", "1e+3", "01.5"})
    {
        INFO("text: " << text);
        CHECK_FALSE(hasFullFloat(text));
    }

    // 成员访问边界：1.5 + .foo
    auto member = collect(*std::make_unique<Tokenizer>(makeTok("1.5.foo\n")));
    CHECK(member[0] == "<Float,0@1:1> `1.5`");
    CHECK(member[1] == "<Symbol,0@1:4> `.`");
    CHECK(member[2] == "<Word,0@1:5> `foo`");
}

TEST_CASE("Tokenizer_IntRules.Lookahead", "[Tokenizer_IntRules]")
{
    auto zero = makeTok("0\n");
    CHECK(collect(zero).front() == "<Int,0@1:1> `0`");

    auto sep = makeTok("1_000\n");
    CHECK(collect(sep).front() == "<Int,0@1:1> `1_000`");

    // 负向前瞻：后随字母/下划线/数字则不作为 Int 匹配
    auto bad123 = makeTok("123abc\n");
    CHECK(captureError(bad123) == "test.biu:1:1: can't parse token here.");
    auto bad0123 = makeTok("0123\n");
    CHECK(captureError(bad0123) == "test.biu:1:1: can't parse token here.");
    auto bad1_ = makeTok("1_\n");
    CHECK(captureError(bad1_) == "test.biu:1:1: can't parse token here.");
}

// ---------------------------------------------------------------------------
// §6  注释
// ---------------------------------------------------------------------------

TEST_CASE("Tokenizer_CommentTrailing.CommentReturnsAsEol", "[Tokenizer_CommentTrailing]")
{
    auto tok = makeTok("macro block demo # trailing comment\n");
    CHECK(collect(tok) == std::vector<std::string>({
                              "<Word,0@1:1> `macro`",
                              "<Word,0@1:7> `block`",
                              "<Word,0@1:13> `demo`",
                              "<EOL,0@1:18> `# trailing comment`",
                              "<EndOfFile,0@1:18> ``",
                          }));
}

TEST_CASE("Tokenizer_CommentFullLineAndBlank.FullLineCommentAndEmptyLines", "[Tokenizer_CommentFullLineAndBlank]")
{
    auto full = makeTok("# hello\n");
    CHECK(collect(full) == std::vector<std::string>({
                               "<EOL,0@1:1> `# hello`",
                               "<EndOfFile,0@1:1> ``",
                           }));

    // 空行不产生任何 token
    auto empty = makeTok("a\n\nb\n");
    CHECK(collect(empty) == std::vector<std::string>({
                                "<Word,0@1:1> `a`",
                                "<EOL,0@1:2> ``",
                                "<Word,0@3:1> `b`",
                                "<EOL,0@3:2> ``",
                                "<EndOfFile,0@3:2> ``",
                            }));

    // 纯空白行同样跳过
    auto blank = makeTok("a\n   \nb\n");
    CHECK(collect(blank) == std::vector<std::string>({
                                "<Word,0@1:1> `a`",
                                "<EOL,0@1:2> ``",
                                "<Word,0@3:1> `b`",
                                "<EOL,0@3:2> ``",
                                "<EndOfFile,0@3:2> ``",
                            }));
}

// ---------------------------------------------------------------------------
// §5  缩进处理
// ---------------------------------------------------------------------------

TEST_CASE("Tokenizer_IndentBasic.BlankUnitFromFirstIndentedLine", "[Tokenizer_IndentBasic]")
{
    auto tok = makeTok("a\n    b\n");
    CHECK(collect(tok) == std::vector<std::string>({
                              "<Word,0@1:1> `a`",
                              "<EOL,0@1:2> ``",
                              "<Indent,0@2:5> ``",
                              "<Word,0@2:5> `b`",
                              "<EOL,0@2:6> ``",
                              "<Dedent,0@2:6> ``",
                              "<EndOfFile,0@2:6> ``",
                          }));
}

TEST_CASE("Tokenizer_IndentSameLevel.NoIndentChange", "[Tokenizer_IndentSameLevel]")
{
    auto tok = makeTok("a\nb\n");
    CHECK(collect(tok) == std::vector<std::string>({
                              "<Word,0@1:1> `a`",
                              "<EOL,0@1:2> ``",
                              "<Word,0@2:1> `b`",
                              "<EOL,0@2:2> ``",
                              "<EndOfFile,0@2:2> ``",
                          }));
}

TEST_CASE("Tokenizer_DedentCached.MultiLevelDedentTokens", "[Tokenizer_DedentCached]")
{
    // 缩进到 2 级后一次回退到 0 级 → 产出 2 个 Dedent（dedentCached 逐条吐出）
    auto tok = makeTok("    a\n        b\nc\n");
    CHECK(collect(tok) == std::vector<std::string>({
                              "<Indent,0@1:5> ``",
                              "<Word,0@1:5> `a`",
                              "<EOL,0@1:6> ``",
                              "<Indent,0@2:9> ``",
                              "<Word,0@2:9> `b`",
                              "<EOL,0@2:10> ``",
                              "<Dedent,0@3:1> ``",
                              "<Dedent,0@3:1> ``",
                              "<Word,0@3:1> `c`",
                              "<EOL,0@3:2> ``",
                              "<EndOfFile,0@3:2> ``",
                          }));
}

TEST_CASE("Tokenizer_IndentWrongUnit.ThrowsWrongIndent", "[Tokenizer_IndentWrongUnit]")
{
    // blankUnit=3（首行 3 空格），第二行 4 空格非整数倍
    auto tok = makeTok("   a\n    b\n");
    CHECK(captureError(tok) == "test.biu:2:1: wrong indent.");
}

TEST_CASE("Tokenizer_IndentMultiJump.ThrowsMoreThanOneIndent", "[Tokenizer_IndentMultiJump]")
{
    // blankUnit=4，第二行一次跳变 3 级（12 空格）> indent+1
    auto tok = makeTok("    a\n            b\n");
    CHECK(captureError(tok) == "test.biu:2:1: more than one indent in once.");
}

// ---------------------------------------------------------------------------
// §7  REPL 模式
// ---------------------------------------------------------------------------

TEST_CASE("Tokenizer_ReplEOF.EmptyLineEndsRepl", "[Tokenizer_ReplEOF]")
{
    auto tok = makeTok("123\n\n", /*repl=*/true);
    CHECK(collect(tok) == std::vector<std::string>({
                              "<Int,0@1:1> `123`",
                              "<EOL,0@1:4> ``",
                              "<EndOfFile,0@2:1> ``",
                          }));
    CHECK(tok.replEOF);
}

TEST_CASE("Tokenizer_ReplIndentDedent.EmptyLineDedentsToZero", "[Tokenizer_ReplIndentDedent]")
{
    auto tok = makeTok("    a\n\n", /*repl=*/true);
    CHECK(collect(tok) == std::vector<std::string>({
                              "<Indent,0@1:5> ``",
                              "<Word,0@1:5> `a`",
                              "<EOL,0@1:6> ``",
                              "<Dedent,0@2:1> ``",
                              "<EndOfFile,0@2:1> ``",
                          }));
    CHECK(tok.replEOF);
}

// ---------------------------------------------------------------------------
// 边界与健壮性
// ---------------------------------------------------------------------------

TEST_CASE("Tokenizer_EmptyFile.SingleEndOfFile", "[Tokenizer_EmptyFile]")
{
    auto tok = makeTok("");
    CHECK(collect(tok) == std::vector<std::string>({"<EndOfFile,0@0:0> ``"}));
}

TEST_CASE("Tokenizer_LastLineNoNewline.LastLineStillTokenized", "[Tokenizer_LastLineNoNewline]")
{
    // 末行无尾随换行：实现中该行行号从上一行延续（位置怪癖），仅断言类型与数据
    auto tok = makeTok("a\nb");
    std::vector<std::string> types;
    for (;;)
    {
        auto tk = tok.next();
        types.push_back(std::format("{}`{}`", typeName(tk.type), std::string(tk.data.begin(), tk.data.end())));
        if (tk.type == Tokenizer::TokenType::EndOfFile)
            break;
    }
    CHECK(types == std::vector<std::string>({
                       "Word`a`",
                       "EOL``",
                       "Word`b`",
                       "EOL``",
                       "EndOfFile``",
                   }));
}

TEST_CASE("Tokenizer_IOError.ThrowsOnBadStream", "[Tokenizer_IOError]")
{
    struct ExplodingStreambuf : std::streambuf
    {
        int_type underflow() override { throw std::runtime_error("simulated I/O failure"); }
    };
    ExplodingStreambuf buf;
    auto stream = std::make_unique<std::istream>(&buf);
    Tokenizer tok("test.biu", std::move(stream), false);
    CHECK(captureError(tok) == "I/O error while reading");
}

// ---------------------------------------------------------------------------
// §3  TokenStream：子类型 / 缓存重置 / 错误 / 调试格式
// ---------------------------------------------------------------------------

TEST_CASE("TokenStream_Subtypes.KeywordVsIdentifier", "[TokenStream_Subtypes]")
{
    TokenStream ts(makeTok("macro pass foo bar_macro\n"));
    initStandardTokenStream(ts, standardKeywords());

    std::vector<std::string> out;
    for (;;)
    {
        auto tk = ts.next();
        out.push_back(tk.debug());
        if (tk.type == Tokenizer::TokenType::EndOfFile)
            break;
    }
    CHECK(out == std::vector<std::string>({
                     "<Word,1@1:1> `macro`",
                     "<Word,1@1:7> `pass`",
                     "<Word,0@1:12> `foo`",
                     "<Word,0@1:16> `bar_macro`",
                     "<EOL,0@1:25> ``",
                     "<EndOfFile,0@1:25> ``",
                 }));
}

TEST_CASE("TokenStream_IllegalToken.NoSubtypeMatchThrows", "[TokenStream_IllegalToken]")
{
    TokenStream ts(makeTok("foo\n"));
    ts.addSubTypes([](const std::u8string &) { return false; });
    std::string msg;
    try
    {
        ts.next();
    }
    catch (const std::runtime_error &e)
    {
        msg = e.what();
    }
    CHECK(msg == "test.biu:1:1: illegal token.");
}

TEST_CASE("TokenStream_CacheAndReset.BacktrackingReplaysTokens", "[TokenStream_CacheAndReset]")
{
    TokenStream ts(makeTok("foo bar\n"));
    initStandardTokenStream(ts, standardKeywords());

    auto t1 = ts.next();
    auto t2 = ts.next();
    int pos2 = ts.getPos();
    auto t3 = ts.next();

    ts.reset(pos2);
    CHECK(ts.next().debug() == t3.debug());

    ts.reset(1);
    CHECK(ts.next().debug() == t2.debug());

    ts.reset(0);
    CHECK(ts.next().debug() == t1.debug());
}

TEST_CASE("TokenStream_DebugFormat.MatchesDocFormat", "[TokenStream_DebugFormat]")
{
    // tokenizer.md §3 示例格式：`<Word,1@2:1> `macro``
    TokenStream ts(makeTok("x\nmacro\n"));
    initStandardTokenStream(ts, standardKeywords());

    ts.next(); // Word x
    ts.next(); // EOL
    auto macro = ts.next();
    CHECK(macro.debug() == "<Word,1@2:1> `macro`");
}
