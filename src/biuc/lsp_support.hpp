// LSP 诊断位置与编译器错误解析辅助（biu ls 与测试共用）
#ifndef BIUC_LSP_SUPPORT_HPP
#define BIUC_LSP_SUPPORT_HPP

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <lsp/types.h>

namespace biuc::lsp_support
{
    struct CompilerError
    {
        std::filesystem::path file;
        int line = 0;   // compiler 1-based row
        int column = 0; // compiler 1-based code-point column
        std::string message;
    };

    // 解析编译器常见的 `file:row:col: message` 文本；无法解析时返回 nullopt。
    std::optional<CompilerError> parseCompilerError(std::string_view text);

    // 规范化文档路径（绝对路径 + weakly_canonical；失败时回退 lexical）。
    std::filesystem::path normalizePath(const std::filesystem::path &path);

    // 将编译器 1-based row/column（column 按 Unicode code point 计数）转换为 LSP
    // 0-based Position（column 按 UTF-16 code unit 计数）。row/column 越界时返回 nullopt。
    std::optional<lsp::Position> utf16Position(std::string_view text, int row, int column);

    // 一个 token 的 LSP 起点 + UTF-16 code-unit 长度。row/column 与 codePointLength
    // 均按 compiler 的 code-point 坐标系；超出行界或 column 非法时返回 nullopt。
    struct Utf16Span
    {
        lsp::Position position;
        lsp::Uint length = 0;
    };
    std::optional<Utf16Span> utf16Span(std::string_view text, int row, int column,
                                       std::size_t codePointLength);

    // 从同一行错误位置到行尾的 LSP Range；row/column 越界时返回 nullopt。
    std::optional<lsp::Range> diagnosticRange(std::string_view text, int row, int column);

    // 整文档替换范围：(0,0) 到末行末列（按 UTF-16 计算）。
    lsp::Range fullDocumentRange(std::string_view text);
} // namespace biuc::lsp_support

#endif // BIUC_LSP_SUPPORT_HPP
