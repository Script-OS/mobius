// 单元测试：LSP 诊断位置/编译器错误解析辅助（biuc::lsp_support）
//
// 测试基准：docs/cli.md §9、src/biuc/lsp_support.hpp
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）。

#include <catch2/catch_all.hpp>

#include "../src/biuc/lsp_support.hpp"

#include <string>

using namespace biuc::lsp_support;

TEST_CASE("LspSupport.ParseCompilerError", "[lsp]")
{
    const auto parsed = parseCompilerError("/tmp/app/demo.biu:3:5: block parse failed.");
    REQUIRE(parsed.has_value());
    CHECK(parsed->file == "/tmp/app/demo.biu");
    CHECK(parsed->line == 3);
    CHECK(parsed->column == 5);
    CHECK(parsed->message == "block parse failed.");

    const auto withColons = parseCompilerError("/tmp/a:1:2/x.biu:12:34: message: with: colons");
    REQUIRE(withColons.has_value());
    CHECK(withColons->file == "/tmp/a:1:2/x.biu");
    CHECK(withColons->line == 12);
    CHECK(withColons->column == 34);
    CHECK(withColons->message == "message: with: colons");

    CHECK_FALSE(parseCompilerError("模块路径无法解析").has_value());
    CHECK_FALSE(parseCompilerError("file.biu:3: bad").has_value());
}

TEST_CASE("LspSupport.Utf16PositionAndRange", "[lsp]")
{
    const std::string source = "line1\nline2\n12345\n";
    const auto position = utf16Position(source, 3, 5);
    REQUIRE(position.has_value());
    CHECK(position->line == 2);
    CHECK(position->character == 4);
    const auto range = diagnosticRange(source, 3, 5);
    REQUIRE(range.has_value());
    CHECK(range->start.line == 2);
    CHECK(range->start.character == 4);
    CHECK(range->end.line == 2);
    CHECK(range->end.character == 5);

    const std::string unicode = "a\xF0\x9F\x99\x82" "b\n"; // a + U+1F642 + b
    const auto atEmoji = utf16Position(unicode, 1, 2);
    REQUIRE(atEmoji.has_value());
    CHECK(atEmoji->line == 0);
    CHECK(atEmoji->character == 1);
    const auto afterText = utf16Position(unicode, 1, 4);
    REQUIRE(afterText.has_value());
    CHECK(afterText->character == 4);
    const auto unicodeRange = diagnosticRange(unicode, 1, 2);
    REQUIRE(unicodeRange.has_value());
    CHECK(unicodeRange->start.character == 1);
    CHECK(unicodeRange->end.character == 4);

    CHECK_FALSE(utf16Position(source, 0, 1).has_value());
    CHECK_FALSE(utf16Position(source, 1, 0).has_value());
    CHECK_FALSE(utf16Position(unicode, 1, 5).has_value());
    CHECK_FALSE(utf16Position(source, 99, 1).has_value());
    CHECK_FALSE(diagnosticRange(source, 99, 1).has_value());

    const auto whole = fullDocumentRange(source);
    CHECK(whole.start.line == 0);
    CHECK(whole.start.character == 0);
    CHECK(whole.end.line == 3);
    CHECK(whole.end.character == 0);
    const auto wholeUnicode = fullDocumentRange(unicode);
    CHECK(wholeUnicode.end.line == 1);
    CHECK(wholeUnicode.end.character == 0);
}

TEST_CASE("LspSupport.Utf16TokenSpan", "[lsp]")
{
    const std::string source = "a\xF0\x9F\x99\x82" "b\n注\n";

    const auto emoji = utf16Span(source, 1, 2, 1); // U+1F642 = 2 UTF-16 code units
    REQUIRE(emoji.has_value());
    CHECK(emoji->position.line == 0);
    CHECK(emoji->position.character == 1);
    CHECK(emoji->length == 2);

    const auto afterEmoji = utf16Span(source, 1, 3, 1); // b
    REQUIRE(afterEmoji.has_value());
    CHECK(afterEmoji->position.character == 3);
    CHECK(afterEmoji->length == 1);

    const auto cjk = utf16Span(source, 2, 1, 1);
    REQUIRE(cjk.has_value());
    CHECK(cjk->position.line == 1);
    CHECK(cjk->position.character == 0);
    CHECK(cjk->length == 1);

    CHECK_FALSE(utf16Span(source, 1, 1, 4).has_value()); // 越过行尾
    CHECK_FALSE(utf16Span(source, 1, 0, 1).has_value());
    CHECK_FALSE(utf16Span(source, 9, 1, 1).has_value());
    CHECK(utf16Span(source, 1, 1, 0).has_value()); // 零长度本身允许
}
