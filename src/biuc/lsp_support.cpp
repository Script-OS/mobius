// LSP 诊断位置与编译器错误解析实现
#include "lsp_support.hpp"

#include <algorithm>
#include <cstdint>
#include <regex>
#include <vector>

namespace biuc::lsp_support
{
namespace
{
    // UTF-8 序列推进：返回下一个 code point 的字节数；非法序列按单字节处理。
    std::size_t utf8Advance(std::string_view text, std::size_t offset, char32_t &codepoint)
    {
        if (offset >= text.size())
            return 0;
        const auto first = static_cast<unsigned char>(text[offset]);
        if (first < 0x80)
        {
            codepoint = first;
            return 1;
        }
        auto need = [&](std::size_t n, unsigned char min, unsigned char max) -> bool {
            return n <= text.size() - offset && static_cast<unsigned char>(text[offset]) >= min &&
                   static_cast<unsigned char>(text[offset]) <= max;
        };
        if (need(2, 0xC2, 0xDF))
        {
            codepoint = (static_cast<char32_t>(first & 0x1F) << 6) |
                        static_cast<unsigned char>(text[offset + 1]);
            return 2;
        }
        if (need(3, 0xE0, 0xEF))
        {
            const auto second = static_cast<unsigned char>(text[offset + 1]);
            if ((first == 0xE0 && second < 0xA0) || (first == 0xED && second >= 0xA0))
            {
                codepoint = first;
                return 1;
            }
            codepoint = (static_cast<char32_t>(first & 0x0F) << 12) |
                        (static_cast<char32_t>(second & 0x3F) << 6) |
                        static_cast<unsigned char>(text[offset + 2]);
            return 3;
        }
        if (need(4, 0xF0, 0xF4))
        {
            const auto second = static_cast<unsigned char>(text[offset + 1]);
            if ((first == 0xF0 && second < 0x90) || (first == 0xF4 && second >= 0x90))
            {
                codepoint = first;
                return 1;
            }
            codepoint = (static_cast<char32_t>(first & 0x07) << 18) |
                        (static_cast<char32_t>(second & 0x3F) << 12) |
                        (static_cast<char32_t>(static_cast<unsigned char>(text[offset + 2]) & 0x3F) << 6) |
                        static_cast<unsigned char>(text[offset + 3]);
            return 4;
        }
        codepoint = first;
        return 1;
    }

    std::size_t utf16Units(char32_t cp)
    {
        return cp > 0xFFFF ? 2 : 1;
    }

    // 返回从行首到第 codepointCount 个 code point 结束处的 UTF-16 长度；count = 0 表示
    // 行首，count = 行总 code point 数表示行尾。
    std::size_t utf16UnitsAt(std::string_view line, std::size_t codepointCount)
    {
        std::size_t offset = 0;
        std::size_t count = 0;
        std::size_t units = 0;
        while (count < codepointCount)
        {
            char32_t cp = 0;
            const auto n = utf8Advance(line, offset, cp);
            if (n == 0)
                break;
            offset += n;
            units += utf16Units(cp);
            ++count;
        }
        return units;
    }

    std::size_t codepointCount(std::string_view line)
    {
        std::size_t offset = 0;
        std::size_t count = 0;
        while (offset < line.size())
        {
            char32_t cp = 0;
            const auto n = utf8Advance(line, offset, cp);
            if (n == 0)
                break;
            offset += n;
            ++count;
        }
        return count;
    }

    // 1-based row 的文本视图（不包括行尾 \n / \r）；越界返回 nullopt。
    std::optional<std::string_view> lineView(std::string_view text, int row)
    {
        if (row < 1)
            return std::nullopt;
        std::size_t start = 0;
        for (int current = 1; current < row; ++current)
        {
            const auto nl = text.find('\n', start);
            if (nl == std::string_view::npos)
                return std::nullopt;
            start = nl + 1;
        }
        auto end = text.find('\n', start);
        if (end == std::string_view::npos)
            end = text.size();
        auto line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        return line;
    }

    std::size_t lineCount(std::string_view text)
    {
        return static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n')) + 1;
    }
} // namespace

std::optional<CompilerError> parseCompilerError(std::string_view text)
{
    // 手动解析 `<file>:<row>:<col>: <message>`，避免把消息内的数字/冒号误当位置。
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != ':')
            continue;
        std::size_t p = i + 1;
        const auto readNumber = [&](int &out) -> bool {
            const auto begin = p;
            while (p < text.size() && text[p] >= '0' && text[p] <= '9')
                ++p;
            if (p == begin)
                return false;
            try
            {
                out = std::stoi(std::string(text.substr(begin, p - begin)));
            }
            catch (...)
            {
                return false;
            }
            return true;
        };
        int row = 0;
        int col = 0;
        if (!readNumber(row) || p >= text.size() || text[p] != ':' || !++p || !readNumber(col) ||
            p + 1 >= text.size() || text[p] != ':' || text[p + 1] != ' ')
            continue;
        CompilerError result;
        result.file = std::filesystem::path(std::string(text.substr(0, i)));
        result.line = row;
        result.column = col;
        result.message = std::string(text.substr(p + 2));
        return result;
    }
    return std::nullopt;
}

std::filesystem::path normalizePath(const std::filesystem::path &path)
{
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(path, ec);
    if (ec)
        return path.lexically_normal();
    const auto canonical = std::filesystem::weakly_canonical(absolute, ec);
    if (ec)
        return absolute.lexically_normal();
    return canonical;
}

std::optional<lsp::Position> utf16Position(std::string_view text, int row, int column)
{
    const auto line = lineView(text, row);
    if (!line || column < 1)
        return std::nullopt;
    const auto points = codepointCount(*line);
    if (static_cast<std::size_t>(column - 1) > points)
        return std::nullopt;
    return lsp::Position{
        .line = static_cast<lsp::Uint>(row - 1),
        .character = static_cast<lsp::Uint>(utf16UnitsAt(*line, static_cast<std::size_t>(column - 1))),
    };
}

std::optional<Utf16Span> utf16Span(std::string_view text, int row, int column,
                                   std::size_t codePointLength)
{
    const auto line = lineView(text, row);
    if (!line || column < 1)
        return std::nullopt;
    const std::size_t start = static_cast<std::size_t>(column - 1);
    const std::size_t points = codepointCount(*line);
    if (start > points || codePointLength > points - start)
        return std::nullopt;
    const std::size_t end = start + codePointLength;
    return Utf16Span{
        .position = lsp::Position{
            .line = static_cast<lsp::Uint>(row - 1),
            .character = static_cast<lsp::Uint>(utf16UnitsAt(*line, start)),
        },
        .length = static_cast<lsp::Uint>(utf16UnitsAt(*line, end) - utf16UnitsAt(*line, start)),
    };
}

std::optional<lsp::Range> diagnosticRange(std::string_view text, int row, int column)
{
    const auto start = utf16Position(text, row, column);
    const auto line = lineView(text, row);
    if (!start || !line)
        return std::nullopt;
    return lsp::Range{
        .start = *start,
        .end = lsp::Position{
            .line = static_cast<lsp::Uint>(row - 1),
            .character = static_cast<lsp::Uint>(utf16UnitsAt(*line, codepointCount(*line))),
        },
    };
}

lsp::Range fullDocumentRange(std::string_view text)
{
    const auto lines = lineCount(text);
    const auto lastRow = static_cast<int>(lines);
    const auto lastLine = lineView(text, lastRow);
    return lsp::Range{
        .start = lsp::Position{.line = 0, .character = 0},
        .end = lsp::Position{
            .line = static_cast<lsp::Uint>(lastRow - 1),
            .character = lastLine ? static_cast<lsp::Uint>(utf16UnitsAt(*lastLine, codepointCount(*lastLine))) : 0,
        },
    };
}

} // namespace biuc::lsp_support
