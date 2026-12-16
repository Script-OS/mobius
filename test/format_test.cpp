// 单元测试：原始 AST 注释保留与源代码格式化器
#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>

#include "../src/biuc/compile.hpp"
#include "../src/biuc/format.hpp"

using namespace biuc;

namespace
{
    CompileContext makeCtx(const std::string &text)
    {
        return CompileContext(TokenStream(Tokenizer("test.biu", std::make_unique<std::istringstream>(text), false)));
    }

    std::string u8str(const std::u8string &value)
    {
        return std::string(value.begin(), value.end());
    }

    std::vector<std::pair<Tokenizer::TokenType, std::u8string>> tokenSequence(const std::string &source)
    {
        Tokenizer tokenizer("test.biu", std::make_unique<std::istringstream>(source), false);
        std::vector<std::pair<Tokenizer::TokenType, std::u8string>> result;
        while (true)
        {
            auto token = tokenizer.next();
            if (token.type == Tokenizer::TokenType::EndOfFile)
                break;
            result.emplace_back(token.type, token.data);
        }
        return result;
    }
} // namespace

TEST_CASE("CommentPreservation.DefaultOff", "[format][comments]")
{
    CompileContext ctx = makeCtx("# top\nlet x: Any = 1 # trailing\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    CHECK(ast->comments.empty());
}

TEST_CASE("CommentPreservation.AllComments", "[format][comments]")
{
    const std::string source =
        "# top\n"
        "let x: Any = 1 # trailing\n"
        "if True: # block\n"
        "    pass\n"
        "# tail\n";
    CompileContext ctx = makeCtx(source);
    auto ast = ctx.parseTopLevel(true);
    REQUIRE(ast.has_value());
    REQUIRE(ast->comments.size() == 4);
    CHECK(u8str(ast->comments[0].text) == "# top");
    CHECK(ast->comments[0].position.row == 1);
    CHECK_FALSE(ast->comments[0].trailing);
    CHECK(u8str(ast->comments[1].text) == "# trailing");
    CHECK(ast->comments[1].position.row == 2);
    CHECK(ast->comments[1].trailing);
    CHECK(u8str(ast->comments[2].text) == "# block");
    CHECK(ast->comments[2].position.row == 3);
    CHECK(ast->comments[2].trailing);
    CHECK(u8str(ast->comments[3].text) == "# tail");
    CHECK(ast->comments[3].position.row == 5);
    CHECK_FALSE(ast->comments[3].trailing);
}

TEST_CASE("CommentPreservation.HeaderCompilerComments", "[format][comments]")
{
    const std::string source =
        "#biu:macro ROOT.helper\n"
        "#! /usr/bin/env biu\n"
        "pass\n";
    CompileContext ctx = makeCtx(source);
    auto ast = ctx.parseTopLevel(true);
    REQUIRE(ast.has_value());
    REQUIRE(ast->comments.size() == 2);
    CHECK(u8str(ast->comments[0].text) == "#biu:macro ROOT.helper");
    CHECK(u8str(ast->comments[1].text) == "#! /usr/bin/env biu");
    CHECK_FALSE(ast->comments[0].trailing);
    CHECK_FALSE(ast->comments[1].trailing);
    CHECK(ast->comments[0].position.row == 1);
    CHECK(ast->comments[1].position.row == 2);
}

TEST_CASE("CommentPreservation.ParseError", "[format][comments]")
{
    CompileContext ctx = makeCtx("let x =\n");
    CHECK_THROWS_AS(ctx.parseTopLevel(true), std::runtime_error);
}

TEST_CASE("CommentPreservation.AstShapeUnchanged", "[format][comments]")
{
    const std::string source = "# top\nlet x: Any = 1 # trailing\n";
    CompileContext off = makeCtx(source);
    CompileContext on = makeCtx(source);
    auto astOff = off.parseTopLevel(false);
    auto astOn = on.parseTopLevel(true);
    REQUIRE(astOff.has_value());
    REQUIRE(astOn.has_value());
    CHECK(astOff->debug() == astOn->debug());
    CHECK_FALSE(astOn->comments.empty());
}

TEST_CASE("Format.BasicSpacing", "[format]")
{
    std::string formatted = biuc::formatSource("test.biu", "let x: Any=1\nif True:\n    let y:Any=2\n");
    CHECK(formatted == "let x: Any = 1\nif True:\n    let y: Any = 2\n");
}

TEST_CASE("Format.BlankLines", "[format]")
{
    std::string formatted = biuc::formatSource("test.biu", "\n\nlet x: Any = 1\n\n\nlet y: Any = 2\n\n");
    CHECK(formatted == "let x: Any = 1\n\nlet y: Any = 2\n");
}

TEST_CASE("Format.Comments", "[format]")
{
    const std::string source =
        "# top\n"
        "let x: Any=1 # trailing\n"
        "if True: # block\n"
        "    pass\n"
        "# tail\n";
    std::string formatted = biuc::formatSource("test.biu", source);
    CHECK(formatted ==
          "# top\n"
          "let x: Any = 1 # trailing\n"
          "if True: # block\n"
          "    pass\n"
          "# tail\n");
}

TEST_CASE("Format.NoAutomaticBlankLine", "[format]")
{
    const std::string source =
        "def a() -> Any:\n"
        "    pass\n"
        "def b() -> Any:\n"
        "    pass\n";
    std::string formatted = biuc::formatSource("test.biu", source);
    CHECK(formatted == source);
}

TEST_CASE("Format.InternalBlankLinesInBlock", "[format]")
{
    const std::string source =
        "def f() -> Any:\n"
        "    let x: Any = 1\n"
        "\n"
        "\n"
        "    pass\n";
    CHECK(biuc::formatSource("test.biu", source) ==
          "def f() -> Any:\n"
          "    let x: Any = 1\n"
          "\n"
          "    pass\n");
}

TEST_CASE("Format.HeaderCompilerComments", "[format]")
{
    const std::string source =
        "#biu:macro ROOT.helper\n"
        "#! /usr/bin/env biu\n"
        "let x:Any=1\n";
    CHECK(biuc::formatSource("test.biu", source) ==
          "#biu:macro ROOT.helper\n"
          "#! /usr/bin/env biu\n"
          "let x: Any = 1\n");
}

TEST_CASE("Format.CommentsOnly", "[format]")
{
    const std::string source = "\n# one\n\n\n# two\n\n";
    CHECK(biuc::formatSource("test.biu", source) == "# one\n\n# two\n");
}

TEST_CASE("Format.TopLevelCommentsAndNoAutoBlank", "[format]")
{
    const std::string source =
        "# head\n"
        "def a() -> Any:\n"
        "    pass\n"
        "# between\n"
        "def b() -> Any:\n"
        "    pass\n"
        "# tail\n";
    const std::string expected =
        "# head\n"
        "def a() -> Any:\n"
        "    pass\n"
        "# between\n"
        "def b() -> Any:\n"
        "    pass\n"
        "# tail\n";
    CHECK(biuc::formatSource("test.biu", source) == expected);
}

TEST_CASE("Format.SyntaxErrorThrows", "[format]")
{
    CHECK_THROWS_AS(biuc::formatSource("test.biu", "let x =\n"), std::runtime_error);
}

TEST_CASE("Format.SemanticErrorsIgnored", "[format]")
{
    const std::string source = "import missing.module\npass\n";
    CHECK(biuc::formatSource("test.biu", source) == source);
}

TEST_CASE("Format.GrammarCorpusRoundTrip", "[format][corpus]")
{
    namespace fs = std::filesystem;
    fs::path root = fs::path(MOBIUS_SOURCE_DIR) / "grammar_test";
    REQUIRE(fs::is_directory(root));
    size_t count = 0;
    for (const auto &entry : fs::recursive_directory_iterator(root))
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".biu")
            continue;
        ++count;
        INFO("file: " << entry.path().string());
        std::ifstream in(entry.path());
        REQUIRE(in.good());
        std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string formatted = biuc::formatSource(entry.path().string(), source);
        std::string twice = biuc::formatSource(entry.path().string(), formatted);
        CHECK(twice == formatted);
        CHECK(tokenSequence(formatted) == tokenSequence(source));
        // 输出必须是可解析的 `.biu` 源文件。
        CHECK_NOTHROW(biuc::formatSource(entry.path().string(), formatted));
    }
    CHECK(count > 0);
}
