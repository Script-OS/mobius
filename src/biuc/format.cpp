#include "format.hpp"

#include "compile.hpp"
#include "tokenizer.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace biuc
{
namespace
{
    using RawToken = TokenStream::Token;

    struct RawLine
    {
        int row = 0;
        int depth = 0;
        std::vector<RawToken> tokens;
        bool hasComment = false;
        CommentTrivia comment;
    };

    bool isSymbol(const RawToken &token, std::u8string_view text)
    {
        return token.type == Tokenizer::TokenType::Symbol && token.data == text;
    }

    bool isOpener(const RawToken &token)
    {
        return isSymbol(token, u8"(") || isSymbol(token, u8"[") || isSymbol(token, u8"{");
    }

    bool isCloser(const RawToken &token)
    {
        return isSymbol(token, u8")") || isSymbol(token, u8"]") || isSymbol(token, u8"}");
    }

    bool isKeyword(const RawToken &token)
    {
        return token.type == Tokenizer::TokenType::Word && token.subtype == KeywordTokenId;
    }

    bool isValueToken(const RawToken &token)
    {
        return token.type == Tokenizer::TokenType::Word || token.type == Tokenizer::TokenType::Int ||
               token.type == Tokenizer::TokenType::Float || token.type == Tokenizer::TokenType::Str ||
               isCloser(token);
    }

    bool isOpenSpaceKeyword(const RawToken &token)
    {
        static const std::set<std::u8string> keywords{
            u8"if", u8"elif", u8"while", u8"for", u8"return", u8"raise", u8"await",
            u8"not", u8"and", u8"or", u8"xor", u8"is", u8"in", u8"except",
        };
        return isKeyword(token) && keywords.contains(token.data);
    }

    bool expectsOperandKeyword(const RawToken &token)
    {
        static const std::set<std::u8string> keywords{
            u8"if", u8"elif", u8"while", u8"for", u8"return", u8"raise", u8"await",
            u8"not", u8"and", u8"or", u8"xor", u8"is", u8"in", u8"let", u8"const",
            u8"def", u8"class", u8"enum", u8"interface", u8"mixin", u8"import",
            u8"from", u8"as", u8"try", u8"except", u8"macro",
        };
        return isKeyword(token) && keywords.contains(token.data);
    }

    bool isOperatorSymbol(const RawToken &token)
    {
        if (token.type != Tokenizer::TokenType::Symbol)
            return false;
        static const std::set<std::u8string> noOperator{
            u8"(", u8")", u8"[", u8"]", u8"{", u8"}", u8",", u8":", u8".", u8"@",
        };
        return !noOperator.contains(token.data);
    }

    bool isUnarySymbol(const RawToken &token)
    {
        return isSymbol(token, u8"-") || isSymbol(token, u8"+") || isSymbol(token, u8"~");
    }

    // 将一行代码 token 渲染为规范空白文本。调用方保证 tokens 非空。
    std::string renderTokens(const std::vector<RawToken> &tokens)
    {
        std::string out;
        bool hasPrev = false;
        bool prevNeedsSpaceAfter = false;
        bool expectOperand = true;
        for (size_t i = 0; i < tokens.size(); ++i)
        {
            const RawToken &token = tokens[i];
            const bool unary = isUnarySymbol(token) && expectOperand;
            bool needSpace = false;
            if (hasPrev)
            {
                const RawToken &prev = tokens[i - 1];
                if ((isSymbol(token, u8",") || isSymbol(token, u8":") || isCloser(token) || isSymbol(token, u8".")))
                {
                    needSpace = false;
                }
                else if (isOpener(prev) || isSymbol(prev, u8".") || isSymbol(prev, u8"@"))
                {
                    needSpace = false;
                }
                else if (isSymbol(token, u8"@"))
                {
                    needSpace = false;
                }
                else if (isOpener(token))
                {
                    if (isKeyword(prev))
                        needSpace = isOpenSpaceKeyword(prev);
                    else if (isValueToken(prev))
                        needSpace = false;
                    else
                        needSpace = prevNeedsSpaceAfter;
                }
                else if (unary)
                {
                    needSpace = prevNeedsSpaceAfter;
                }
                else if (isSymbol(token, u8"~>"))
                {
                    needSpace = true;
                }
                else if (isOperatorSymbol(token))
                {
                    needSpace = true;
                }
                else
                {
                    needSpace = prevNeedsSpaceAfter;
                }
            }

            if (needSpace)
                out += ' ';
            std::string data(token.data.begin(), token.data.end());
            out += data;

            if (token.type == Tokenizer::TokenType::Symbol)
            {
                if (isOpener(token) || isSymbol(token, u8".") || isSymbol(token, u8"@"))
                    prevNeedsSpaceAfter = false;
                else if (unary)
                    prevNeedsSpaceAfter = false;
                else if (isSymbol(token, u8"~>") || isOpener(token))
                    prevNeedsSpaceAfter = true;
                else
                    prevNeedsSpaceAfter = true;

                if (isOpener(token) || isSymbol(token, u8",") || isSymbol(token, u8":") ||
                    isOperatorSymbol(token) || isSymbol(token, u8"@") || isSymbol(token, u8"~>"))
                    expectOperand = true;
                else if (isCloser(token) || isSymbol(token, u8"."))
                    expectOperand = false;
                else
                    expectOperand = true;
            }
            else if (token.type == Tokenizer::TokenType::Word)
            {
                prevNeedsSpaceAfter = true;
                expectOperand = expectsOperandKeyword(token);
            }
            else
            {
                prevNeedsSpaceAfter = true;
                expectOperand = false;
            }
            hasPrev = true;
        }
        return out;
    }

    std::vector<RawLine> collectLines(CompileContext &ctx,
                                      const std::vector<CommentTrivia> &comments)
    {
        std::map<int, RawLine> byRow;
        std::map<int, const CommentTrivia *> commentByRow;
        for (const auto &comment : comments)
            commentByRow[comment.position.row] = &comment;

        int depth = 0;
        while (true)
        {
            const RawToken token = ctx.lexer.next();
            if (token.type == Tokenizer::TokenType::EndOfFile)
                break;
            if (token.type == Tokenizer::TokenType::Indent)
            {
                ++depth;
                continue;
            }
            if (token.type == Tokenizer::TokenType::Dedent)
            {
                if (depth > 0)
                    --depth;
                continue;
            }
            if (token.type == Tokenizer::TokenType::EOL)
            {
                auto &line = byRow[token.position.row];
                line.row = token.position.row;
                if (line.tokens.empty())
                    line.depth = depth;
                continue;
            }
            auto &line = byRow[token.position.row];
            line.row = token.position.row;
            line.depth = depth;
            line.tokens.push_back(token);
        }

        // 独立注释行也必须进入行集合（token 流包含其 EOL，但若没有代码 token，
        // 需要在 EOL 分支已建行的基础上补充注释）。
        for (auto &[row, line] : byRow)
        {
            auto comment = commentByRow.find(row);
            if (comment != commentByRow.end())
            {
                line.hasComment = true;
                line.comment = *comment->second;
            }
        }
        // 极端情况下注释 token 未出现在行集合（例如解析起点不在 0），仍以源码位置
        // 补充行；没有可推断的缩进时使用 0（正常格式化起点为文件开头时不会发生）。
        for (const auto &[row, comment] : commentByRow)
        {
            if (!byRow.contains(row))
            {
                auto &line = byRow[row];
                line.row = row;
                line.depth = 0;
                line.hasComment = true;
                line.comment = *comment;
            }
        }

        std::vector<RawLine> lines;
        for (auto &[row, line] : byRow)
        {
            if (line.tokens.empty() && !line.hasComment)
                continue;
            lines.push_back(std::move(line));
        }
        return lines;
    }
} // namespace

std::string formatSource(const std::string &filename, const std::string &source)
{
    CompileContext ctx(TokenStream(Tokenizer(filename, std::make_unique<std::istringstream>(source), false)));
    auto ast = ctx.parseTopLevel(true);
    if (!ast.has_value())
        throw std::runtime_error("格式化：解析失败");

    ctx.lexer.reset(0);
    const std::vector<RawLine> lines = collectLines(ctx, ast->comments);

    std::string out;
    int previousRow = 0;
    for (const auto &line : lines)
    {
        if (previousRow != 0 && line.row > previousRow + 1)
            out += "\n";
        out.append(static_cast<size_t>(line.depth * 4), ' ');
        if (!line.tokens.empty())
            out += renderTokens(line.tokens);
        if (line.hasComment)
        {
            if (!line.tokens.empty())
                out += ' ';
            out.append(reinterpret_cast<const char *>(line.comment.text.data()), line.comment.text.size());
        }
        out += '\n';
        previousRow = line.row;
    }

    // 输出后再做一次语法校验；若格式化器产生了不可解析文本，不交给调用方写盘。
    try
    {
        CompileContext check(TokenStream(Tokenizer(filename, std::make_unique<std::istringstream>(out), false)));
        (void)check.parseTopLevel(false);
    }
    catch (const std::exception &e)
    {
        throw std::runtime_error(std::string("格式化结果无法解析：") + e.what());
    }
    return out;
}
} // namespace biuc
