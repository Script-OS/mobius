#ifndef BIUC_TOKENIZER_HPP
#define BIUC_TOKENIZER_HPP

#include <bits/stdc++.h>
#include "utils/regexp.hpp"

namespace biuc::constants
{
    extern biuc::regexp::RegExp EmptyLineRE;
    extern biuc::regexp::RegExp IndentRE;
    extern biuc::regexp::RegExp CommentRE;
    extern biuc::regexp::RegExp StrRE;
    extern biuc::regexp::RegExp SymbolRE;
    extern biuc::regexp::RegExp WordRE;
    extern biuc::regexp::RegExp FloatRE;
    extern biuc::regexp::RegExp ConstantDecIntRE;

    extern biuc::regexp::RegExp IdentifierRE;
}

namespace biuc
{
    class LineStream
    {
        std::unique_ptr<std::istream> _stream;

    public:
        using Ptr = std::unique_ptr<LineStream>;

        LineStream(std::unique_ptr<std::istream> &&stream) : _stream(std::move(stream)) {}
        bool getline(std::u8string &str)
        {
            std::string line;
            std::getline(*_stream, line);
            str = std::u8string((char8_t *)line.c_str());
            return bool(*_stream);
        }
        bool bad()
        {
            return _stream->bad();
        }
    };

    class Tokenizer
    {
    public:
        bool replEOF = false;

        // 源码位置：row / col 均 1-based（读第一行时 row += 1，col 每行重置为 1 再按 rune
        // 累加）。默认成员初值使「未设置位置」恒为可判定的 {0, 0}——手工构造 AST（公开
        // API generateIR 的调用方、未来新增的 transform 规则）不会再读到不确定值；
        // 缺失值由 parser.hpp 的 fillMissingPositions 在 transform 末尾补齐。
        struct CodePosition
        {
            int row = 0;
            int col = 0;
        };

        enum class TokenType
        {
            EndOfFile,
            Indent,
            Dedent,
            EOL,
            Symbol,
            Word,
            Str,
            Int,
            Float,
        };

        struct Token
        {
            TokenType type;
            std::u8string data;
            CodePosition position;
        };

        Tokenizer(const std::string &filename, std::unique_ptr<std::istream> &&stream, bool repl) : filename(filename), stream(std::move(stream)), repl(repl)
        {
            using namespace biuc::constants;
            rules = {
                Rule{
                    .reg = StrRE,
                    .type = TokenType::Str,
                },
                Rule{
                    .reg = FloatRE,
                    .type = TokenType::Float,
                },
                Rule{
                    .reg = SymbolRE,
                    .type = TokenType::Symbol,
                },
                Rule{
                    .reg = IdentifierRE,
                    .type = TokenType::Word,
                },
                Rule{
                    .reg = ConstantDecIntRE,
                    .type = TokenType::Int,
                },
            };
        }

        Token next()
        {
            using namespace biuc::constants;
            // cached dedent
            if (dedentCached > 0)
            {
                dedentCached -= 1;
                indent -= 1;
                return Token{
                    .type = TokenType::Dedent,
                    .data = u8"",
                    .position = getCursor(),
                };
            }
            // EOL process
            if (curLine.length() == 0 && start)
            {
                start = false;
                return Token{
                    .type = TokenType::EOL,
                    .data = u8"",
                    .position = getCursor(),
                };
            }
            // file finish
            if (curLine.length() == 0 && (stopped || (repl && replEOF)))
            {
                return Token{
                    .type = TokenType::EndOfFile,
                    .data = u8"",
                    .position = getCursor(),
                };
            }
            start = true;
            // identation process
            while (curLine.length() == 0)
            {
                if (stopped)
                {
                    if (indent > 0)
                    {
                        start = false;
                        indent -= 1;
                        dedentCached = indent;
                        return Token{
                            .type = TokenType::Dedent,
                            .data = u8"",
                            .position = getCursor(),
                        };
                    }
                    return Token{
                        .type = TokenType::EndOfFile,
                        .data = u8"",
                        .position = getCursor(),
                    };
                }
                if (!stream.getline(curLine))
                {
                    if (stream.bad())
                    {
                        throw std::runtime_error("I/O error while reading");
                    }
                    stopped = true;
                    continue;
                }
                row += 1;
                col = 1;
                regexp::MatchResult matched;
                if (regexp::regexp_match(curLine, matched, EmptyLineRE) && matched.size() > 0)
                {
                    // empty line
                    curLine = u8"";
                    if (repl)
                    {
                        replEOF = true;
                        if (indent > 0)
                        {
                            start = false;
                            indent -= 1;
                            dedentCached = indent;
                            return Token{
                                .type = TokenType::Dedent,
                                .data = u8"",
                                .position = getCursor(),
                            };
                        }
                        return Token{
                            .type = TokenType::EndOfFile,
                            .data = u8"",
                            .position = getCursor(),
                        };
                    }
                    continue;
                }
                regexp::MatchResult blankMatch;
                regexp::regexp_match(curLine, blankMatch, IndentRE);
                std::u8string blank = curLine.substr(blankMatch[0].first, blankMatch[0].second - blankMatch[0].first);
                int blankLen = regexp::runeCount(blank);
                if (blankUnit == 0 && blankLen != 0)
                {
                    blankUnit = blankLen;
                }
                if (blankUnit != 0)
                {
                    if (blankLen % blankUnit != 0)
                    {
                        throw error("wrong indent.");
                    }
                    blankLen /= blankUnit;
                }
                if (blankLen - 1 == indent)
                {
                    col += blankLen * blankUnit;
                    indent = blankLen;
                    curLine = curLine.substr(blank.length());
                    return Token{
                        .type = TokenType::Indent,
                        .data = u8"",
                        .position = getCursor(),
                    };
                }
                else if (blankLen < indent)
                {
                    col += blankLen * blankUnit;
                    indent -= 1;
                    dedentCached = indent - blankLen;
                    curLine = curLine.substr(blank.length());
                    return Token{
                        .type = TokenType::Dedent,
                        .data = u8"",
                        .position = getCursor(),
                    };
                }
                else if (blankLen > indent + 1)
                {
                    // process more indent?
                    throw error("more than one indent in once.");
                }
            }
            // trim
            regexp::MatchResult blankMatch;
            if (regexp::regexp_match(curLine, blankMatch, IndentRE))
            {
                std::u8string blank = curLine.substr(blankMatch[0].first, blankMatch[0].second - blankMatch[0].first);
                col += regexp::runeCount(blank);
                curLine = curLine.substr(blank.length());
            }
            // main part
            for (const auto &rule : rules)
            {
                regexp::MatchResult match;
                if (regexp::regexp_match(curLine, match, rule.reg))
                {
                    std::u8string matched = curLine.substr(match[0].first, match[0].second - match[0].first);
                    auto pos = getCursor();
                    col += regexp::runeCount(matched);
                    curLine = curLine.substr(matched.length());
                    return Token{
                        .type = rule.type,
                        .data = matched,
                        .position = pos,
                    };
                }
            }
            // comment process
            regexp::MatchResult match;
            if (regexp::regexp_match(curLine, match, CommentRE))
            {
                std::u8string matched = curLine.substr(match[0].first, match[0].second - match[0].first);
                start = false;
                curLine = curLine.substr(matched.length());
                return Token{
                    .type = TokenType::EOL,
                    .data = matched,
                    .position = getCursor(),
                };
            }
            throw error("can't parse token here.");
        }

        friend class TokenStream;
        friend class Parser;

    private:
        struct Rule
        {
            regexp::RegExp reg;
            TokenType type;
        };

        std::string filename;

        LineStream stream;
        bool stopped = false;

        std::u8string curLine;
        int blankUnit = 0;
        bool start = false;
        int row = 0;
        int col = 0;
        int indent = 0;
        int dedentCached = 0;

        bool repl = false;

        std::vector<Rule> rules;

        CodePosition getCursor() { return CodePosition{.row = row, .col = col}; }

        std::runtime_error error(const std::string &reason)
        {
            auto cursor = getCursor();
            return std::runtime_error(std::format("{}:{}:{}: {}", filename, cursor.row, cursor.col, reason));
        }
    };

    // 一条源码注释（docs/grammar/tokenizer.md §6）：tokenizer 将注释作为 EOL token 返回，
    // 这里保存原文、起始位置和它是否与代码同行（行尾注释）。
    struct CommentTrivia
    {
        std::u8string text; // 从 '#' 到行尾的原文
        Tokenizer::CodePosition position;
        bool trailing = false; // true = 同行代码之后的注释；false = 独立注释行
    };

    class TokenStream
    {
    public:
        struct Token
        {
            Tokenizer::TokenType type;
            uint64_t subtype;
            Tokenizer::CodePosition position;
            std::u8string data;
            std::string debug() const
            {
                static const std::map<Tokenizer::TokenType, std::string> tokenName{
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
                return std::format("<{},{}@{}:{}> `{}`", tokenName.at(type), subtype, position.row, position.col, std::string(data.begin(), data.end()));
            }
        };

        TokenStream(Tokenizer &&_iter) : iter(std::move(_iter)), pos(0)
        {
            filename = std::make_shared<std::string>(iter.filename);
        }

        size_t addSubTypes(std::function<bool(const std::u8string &)> fn)
        {
            subTypes.push_back(fn);
            return subTypes.size() - 1;
        }

        Token next()
        {
            if (pos == cache.size())
            {
                auto token = iter.next();
                bool matched = false;
                uint64_t subtype = 0;
                if (token.type == Tokenizer::TokenType::Word)
                {
                    for (size_t i = subTypes.size(); i > 0; --i)
                    {
                        if (subTypes[i - 1](token.data))
                        {
                            subtype = i - 1;
                            matched = true;
                            break;
                        }
                    }
                    if (!matched)
                    {
                        throw std::runtime_error(std::format("{}:{}:{}: illegal token.", iter.filename, token.position.row, token.position.col));
                    }
                }
                Token normalized{
                    .type = token.type,
                    .subtype = subtype,
                    .position = token.position,
                    .data = token.data,
                };
                cache.push_back(normalized);
            }
            auto ret = cache[pos];
            pos += 1;
            return ret;
        }

        Token current() { return cache[pos]; }

        int getPos() { return pos; }

        void reset(int aim) { pos = aim; }

        // 已缓存 token 的只读视图（语义高亮词法扫描用；解析成功后 cache 覆盖整份文件）。
        const std::vector<Token> &cachedTokens() const { return cache; }

        // 收集 [begin, end) token 区间内的全部注释（按源码顺序，每个 token 只检查一次，
        // 因此解析器回溯重读不会造成重复）。trailing 根据同一源码行是否已有代码 token
        // 计算；Indent/Dedent 属于结构 token，不算代码。
        std::vector<CommentTrivia> commentsInRange(int begin, int end) const
        {
            std::vector<CommentTrivia> comments;
            if (cache.empty())
                return comments;
            const int from = std::max(0, std::min(begin, static_cast<int>(cache.size())));
            const int to = std::max(from, std::min(end, static_cast<int>(cache.size())));
            int currentRow = -1;
            bool lineHasCode = false;
            for (int i = from; i < to; ++i)
            {
                const Token &token = cache[i];
                if (token.position.row != currentRow)
                {
                    currentRow = token.position.row;
                    lineHasCode = false;
                }
                switch (token.type)
                {
                case Tokenizer::TokenType::EndOfFile:
                    break;
                case Tokenizer::TokenType::Indent:
                case Tokenizer::TokenType::Dedent:
                    break;
                case Tokenizer::TokenType::EOL:
                    if (!token.data.empty() && token.data.front() == u8'#')
                        comments.push_back(CommentTrivia{token.data, token.position, lineHasCode});
                    lineHasCode = false;
                    break;
                default:
                    lineHasCode = true;
                    break;
                }
            }
            return comments;
        }

        std::shared_ptr<std::string> filename;

    private:
        Tokenizer iter;
        std::vector<Token> cache;
        int pos;
        std::vector<std::function<bool(const std::u8string &)>> subTypes;
    };

    constexpr size_t IdentifierTokenId = 0;
    constexpr size_t KeywordTokenId = 1;

    inline void initStandardTokenStream(TokenStream &stream, std::shared_ptr<std::set<std::u8string>> keywords)
    {
        stream.addSubTypes(
            [](const std::u8string &data)
            {
                regexp::MatchResult matched;
                return regexp::regexp_match(data, matched, biuc::constants::IdentifierRE) && (matched[0].second - matched[0].first) == data.length();
            });
        stream.addSubTypes(
            [=](const std::u8string &data)
            {
                return keywords->count(data) != 0;
            });
    }
}

#endif // BIUC_TOKENIZER_HPP
