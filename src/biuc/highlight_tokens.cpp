#include "highlight_tokens.hpp"

#include <algorithm>
#include <cstdint>

namespace biuc
{
namespace
{
    bool positionLess(const Tokenizer::CodePosition &a, const Tokenizer::CodePosition &b)
    {
        if (a.row != b.row)
            return a.row < b.row;
        return a.col < b.col;
    }

    bool tokenLess(const HighlightTokenSpan &a, const HighlightTokenSpan &b)
    {
        if (positionLess(a.position, b.position))
            return true;
        if (positionLess(b.position, a.position))
            return false;
        if (a.length != b.length)
            return a.length > b.length;
        return static_cast<unsigned>(a.kind) < static_cast<unsigned>(b.kind);
    }
} // namespace

std::vector<HighlightTokenSpan> collectLexicalHighlightTokens(const TokenStream &stream)
{
    std::vector<HighlightTokenSpan> out;
    for (const auto &token : stream.cachedTokens())
    {
        HighlightTokenKind kind;
        switch (token.type)
        {
        case Tokenizer::TokenType::Word:
            if (token.subtype != KeywordTokenId)
                continue;
            kind = HighlightTokenKind::Keyword;
            break;
        case Tokenizer::TokenType::Str:
            kind = HighlightTokenKind::String;
            break;
        case Tokenizer::TokenType::Int:
        case Tokenizer::TokenType::Float:
            kind = HighlightTokenKind::Number;
            break;
        case Tokenizer::TokenType::Symbol:
            kind = HighlightTokenKind::Operator;
            break;
        case Tokenizer::TokenType::EOL:
            if (token.data.empty() || token.data.front() != u8'#')
                continue;
            kind = HighlightTokenKind::Comment;
            break;
        default:
            continue;
        }
        if (!token.data.empty())
            out.push_back(HighlightTokenSpan{token.position, highlightTextLength(token.data), kind, 0});
    }
    return out;
}

std::vector<HighlightTokenSpan> normalizeHighlightTokens(std::vector<HighlightTokenSpan> tokens)
{
    std::sort(tokens.begin(), tokens.end(), tokenLess);

    std::vector<HighlightTokenSpan> out;
    out.reserve(tokens.size());
    for (const auto &token : tokens)
    {
        if (token.length == 0)
            continue;
        if (!out.empty())
        {
            const auto &last = out.back();
            if (last.position.row == token.position.row && last.position.col == token.position.col)
            {
                if (last.length == token.length && last.kind == token.kind)
                {
                    out.back().modifiers |= token.modifiers;
                    continue;
                }
                // 同起点不同长度/类别：保留更长的那个（排序已把更长的放前面）。
                continue;
            }
            if (last.position.row == token.position.row &&
                token.position.col < last.position.col + static_cast<int>(last.length))
            {
                // 重叠 token 不得进入协议结果；丢弃较晚的项。
                continue;
            }
        }
        out.push_back(token);
    }
    return out;
}

} // namespace biuc
