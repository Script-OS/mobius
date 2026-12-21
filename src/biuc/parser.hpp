#ifndef BIUC_PARSER_HPP
#define BIUC_PARSER_HPP

#include <bits/stdc++.h>
#include "tokenizer.hpp"

namespace biuc
{
    struct AST;
    using ASTSub = std::variant<std::monostate, TokenStream::Token, AST>;
    using RuleKey = std::tuple<std::u8string, std::u8string>;

    struct AST
    {
        RuleKey rule;
        size_t subId;
        std::shared_ptr<std::string> filename;
        Tokenizer::CodePosition position;
        std::vector<ASTSub> subNodes;
        std::vector<CommentTrivia> comments; // 原始 AST 根节点在 preserveComments 模式下的注释集合
        AST *parent = nullptr; // 父节点指针（默认 nullptr；由 linkParents 在最终树上建立，docs/grammar/parser.md §3）
        std::string debug(size_t indent = 0, std::shared_ptr<std::stringstream> stream = nullptr) const
        {
            bool streamValid = stream != nullptr;
            if (!streamValid)
            {
                stream = std::make_shared<std::stringstream>();
            }
            (*stream) << std::string(indent * 2, ' ') << std::format("{}/{}<{}> at {}:{}:{} [\n", std::string(std::get<0>(rule).begin(), std::get<0>(rule).end()), std::string(std::get<1>(rule).begin(), std::get<1>(rule).end()), subId, *filename, position.row, position.col);
            for (const auto &sub : subNodes)
            {
                if (std::holds_alternative<AST>(sub))
                {
                    std::get<AST>(sub).debug(indent + 1, stream);
                }
                else if (std::holds_alternative<TokenStream::Token>(sub))
                {
                    (*stream) << std::string(indent * 2 + 2, ' ') << std::get<TokenStream::Token>(sub).debug() << "\n";
                }
                else
                {
                    (*stream) << std::string(indent * 2 + 2, ' ') << "<nil>\n";
                }
            }
            (*stream) << std::string(indent * 2, ' ') << "]\n";
            if (!streamValid)
            {
                return stream->str();
            }
            return "";
        }
    };

    inline std::runtime_error error(const std::string &filename, const Tokenizer::CodePosition &position, const std::string &reason)
    {
        return std::runtime_error(std::format("{}:{}:{}: {}", filename, position.row, position.col, reason));
    }

    // 递归建立 root 子树各节点的 parent 链（root 自身除外；由 linkParents 调用）。
    // 注意：不能在递归入口置空子节点的 parent——那会覆盖父节点刚建立的链接。
    inline void linkParentsRec(AST &root)
    {
        for (auto &sub : root.subNodes)
        {
            if (std::holds_alternative<AST>(sub))
            {
                auto &child = std::get<AST>(sub);
                child.parent = &root;
                linkParentsRec(child);
            }
        }
    }

    // 在最终 AST 树上建立 parent 链（AST 按值存储，解析过程中地址不稳定，须在
    // parseTopLevel 返回后的最终树上调用一次；浅拷贝/移动会使 parent 失效，
    // docs/grammar/parser.md §3）。root.parent 置空，其余节点 parent 指向其父节点。
    inline void linkParents(AST &root)
    {
        root.parent = nullptr;
        linkParentsRec(root);
    }

    // ---- 位置补齐（docs/grammar/parser.md §3.2 / compile.md §11）----
    //
    // 转换阶段会**新建**节点（$IR/module、$IR/func、$IR/exp 等），新建者未必带位置；
    // 而位置是 MLIR `FileLineColLoc` 与 DWARF 行表的唯一来源，缺位置等于丢调试信息。
    // 因此 transform 全部结束后做一次后序补齐：位置缺失（row/col 非正）或文件名缺失
    // 的节点**继承父节点**的值；根仍缺失 → {1, 1}（源码第 1 行第 1 列）。
    //
    // 只补「缺失」，绝不改写已有的真实位置；且只在全部 SyntaxConvert 之后执行，故不影响
    // 转换阶段内部任何按位置做的比较（macro 语句按位置插入、import 别名按位置匹配）。
    inline void fillMissingPositionsRec(AST &node, const AST *parent)
    {
        if (!node.filename || node.filename->empty())
        {
            if (parent != nullptr)
                node.filename = parent->filename;
        }
        if (node.position.row <= 0 || node.position.col <= 0)
        {
            if (parent != nullptr && parent->position.row > 0 && parent->position.col > 0)
                node.position = parent->position;
            else
                node.position = Tokenizer::CodePosition{.row = 1, .col = 1};
        }
        for (auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                fillMissingPositionsRec(std::get<AST>(sub), &node);
    }

    // 树内全部节点都拿到可用的「文件 + 行列」；幂等。
    inline void fillMissingPositions(AST &root)
    {
        fillMissingPositionsRec(root, nullptr);
    }

    struct StmtRule;

    struct BlockRule
    {
        RuleKey rule;
        using Ptr = std::shared_ptr<BlockRule>;
        std::vector<std::shared_ptr<StmtRule>> subRules;
        // 为 true 时，解析结果必须至少含一条语句（用于 classBlock 等专用块）。
        bool requireNonEmpty = false;

        BlockRule(std::initializer_list<std::shared_ptr<StmtRule>> stmts) : subRules(stmts) {}
        BlockRule(const BlockRule &) = default;
        BlockRule &operator=(const BlockRule &) = default;
        BlockRule(BlockRule &&) = default;
        BlockRule &operator=(BlockRule &&) = default;

        AST parse(TokenStream &stream, size_t level);
    };

    std::optional<ASTSub> parseNode(const std::any &node, TokenStream &stream);

    // 原子词表键：{token 类型, 子类型, 词形}——与 TokenNode 的匹配维度一致。
    //   - 词形留空 = 通配：同一 {类型, 子类型} 的任意词形均命中（标识符 / 整数 / 字符串原子）；
    //   - 给出词形 = 精确匹配 token 原文：关键字共用 subtype 1（KeywordTokenId），
    //     无法只靠 {类型, 子类型} 区分单个关键字，故关键字原子（如 commonExp 的 Self）经此登记。
    // 查表时精确词形优先、其次通配（见 Expression::parseWord）。
    inline std::tuple<Tokenizer::TokenType, uint64_t, std::u8string> wordKey(Tokenizer::TokenType type, uint64_t subtype, std::u8string word = {})
    {
        return {type, subtype, std::move(word)};
    }

    struct Expression
    {
        using Ptr = std::shared_ptr<Expression>;

        enum class OpType
        {
            VarLike,
            PostUnary,
            PreUnary,
            Binary,
        };

        struct OpDesc
        {
            OpType type;
            size_t subId; // TODO: 支持下表达式宏？
            std::any subRule;
            // 允许作为二元运算符的右操作数前缀出现（即使它的优先级低于该二元运算符）。
            // 目前仅 commonExp 的 await 使用（docs/grammar/exp.md §7.1）。
            bool rightOperandPrefix = false;
        };

        struct OpDescInStack
        {
            const OpDesc *desc;
            Tokenizer::CodePosition position;
        };

        using OpSymbol = std::variant<OpDescInStack, AST>;

        RuleKey rule;
        std::vector<std::vector<OpDesc>> opTable;
        // 原子词表：{token 类型, 子类型, 词形} → subId（键构造见 wordKey）。空词形为通配，
        // 非空词形要求 token 原文精确相等；解析时精确词形优先、其次通配。
        std::map<std::tuple<Tokenizer::TokenType, uint64_t, std::u8string>, size_t> wordMap;
        std::set<Tokenizer::TokenType> wordTypes;

        std::optional<AST> parse(TokenStream &stream);

        std::optional<AST> parseWord(const TokenStream::Token &token, const TokenStream &stream)
        {
            // 精确词形优先（关键字原子），其次通配（标识符 / 整数 / 字符串原子）
            auto found = wordMap.find(wordKey(token.type, token.subtype, token.data));
            if (found == wordMap.end())
            {
                found = wordMap.find(wordKey(token.type, token.subtype));
            }
            if (found == wordMap.end())
            {
                return std::nullopt;
            }
            return AST{
                .rule = rule,
                .subId = found->second,
                .filename = stream.filename,
                .position = token.position,
                .subNodes = {token},
            };
        }
    };

    struct TokenNode
    {
        Tokenizer::TokenType type;
        uint64_t subtype;
        std::u8string specValue;
#ifndef NDEBUG
        std::optional<std::function<void()>> inspector;
#endif
        std::optional<ASTSub> parse(TokenStream &stream)
        {
#ifndef NDEBUG
            if (inspector.has_value())
                inspector.value()();
#endif
            AST ast{
                .rule = {},
                .filename = stream.filename,
                .position = {},
                .subNodes = {},
            };
            auto startPos = stream.getPos();
            auto next = stream.next();
            ast.position = next.position;
            if (next.type == type && next.subtype == subtype && (specValue.empty() || next.data == specValue))
            {
                return next;
            }
            stream.reset(startPos);
            return std::nullopt;
        }
    };

    struct SeqNode
    {
        std::vector<std::any> nodes;
#ifndef NDEBUG
        std::optional<std::function<void()>> inspector;
#endif
        std::optional<ASTSub> parse(TokenStream &stream)
        {
#ifndef NDEBUG
            if (inspector.has_value())
                inspector.value()();
#endif
            AST ast{
                .rule = {},
                .filename = stream.filename,
                .position = {},
                .subNodes = {},
            };
            auto startPos = stream.getPos();
            auto next = stream.next();
            ast.position = next.position;
            stream.reset(startPos);
            for (const auto &node : nodes)
            {
                auto res = parseNode(node, stream);
                if (!res.has_value())
                {
                    stream.reset(startPos);
                    return std::nullopt;
                }
                ast.subNodes.push_back(res.value());
            }
            return ast;
        }
    };

    struct SelectNode
    {
        std::vector<std::any> nodes;
#ifndef NDEBUG
        std::optional<std::function<void()>> inspector;
#endif
        std::optional<ASTSub> parse(TokenStream &stream)
        {
#ifndef NDEBUG
            if (inspector.has_value())
                inspector.value()();
#endif
            auto startPos = stream.getPos();
            for (const auto &node : nodes)
            {
                auto res = parseNode(node, stream);
                if (res.has_value())
                {
                    return res;
                }
            }
            stream.reset(startPos);
            return std::nullopt;
        }
    };

    struct RepeatNode
    {
        std::any node;
        size_t min;
        size_t max;
#ifndef NDEBUG
        std::optional<std::function<void()>> inspector;
#endif
        std::optional<ASTSub> parse(TokenStream &stream)
        {
#ifndef NDEBUG
            if (inspector.has_value())
                inspector.value()();
#endif
            AST ast{
                .rule = {},
                .filename = stream.filename,
                .position = {},
                .subNodes = {},
            };
            auto startPos = stream.getPos();
            auto next = stream.next();
            ast.position = next.position;
            stream.reset(startPos);
            while (true)
            {
                auto res = parseNode(node, stream);
                if (!res.has_value())
                {
                    if (ast.subNodes.size() >= min && ast.subNodes.size() <= max)
                    {
                        break;
                    }
                    stream.reset(startPos);
                    return std::nullopt;
                }
                ast.subNodes.push_back(res.value());
                if (ast.subNodes.size() == max)
                {
                    break;
                }
            }
            return ast;
        }
    };

    inline std::optional<ASTSub> parseNode(const std::any &node, TokenStream &stream)
    {
        const auto &type = node.type();
        if (type == typeid(Expression::Ptr))
        {
            return std::any_cast<Expression::Ptr>(node)->parse(stream);
        }
        else if (type == typeid(TokenNode))
        {
            return std::any_cast<TokenNode>(node).parse(stream);
        }
        else if (type == typeid(SeqNode))
        {
            return std::any_cast<SeqNode>(node).parse(stream);
        }
        else if (type == typeid(SelectNode))
        {
            return std::any_cast<SelectNode>(node).parse(stream);
        }
        else if (type == typeid(RepeatNode))
        {
            return std::any_cast<RepeatNode>(node).parse(stream);
        }
        return std::nullopt;
    }

    // 语句规则的分组属性（docs/compile.md §5.3）：BlockCategory 阶段据此把**连续的
    // 同号分组语句**打包成一个子 block（docs/compile.md §5 的「block/category 转换」）。
    //   category —— 分组编号；0 = 默认分组，不参与分组（原样留在父 block 的列表里）
    //   head     —— 允许作为分组的第一条语句
    //   next     —— 允许作为分组内的接续语句（非第一条）
    //   tail     —— 必须作为分组的结尾语句：命中它的分组不再接受后续同组语句
    //   tailable —— 允许作为 **sub-block 的最后一条语句**（分组 block 就是本阶段产生的
    //               sub-block）；false = 「后面必须还有别的语句」（循环标签即如此：它必须
    //               贴在一个循环/块区域上，不能单独结尾）
    // block 节点同样「视为」head = true / next = true / tail = false / tailable = true
    // （默认值即此）。
    struct StmtAttr
    {
        size_t category = 0;  // 分组编号（0 = 默认分组）
        bool head = true;     // 允许作为分组的第一条语句
        bool next = true;     // 允许作为接续语句
        bool tail = false;    // 必须作为结尾语句
        bool tailable = true; // 允许作为 sub-block 的最后一条语句
    };

    struct StmtRule
    {
        using Ptr = std::shared_ptr<StmtRule>;
        RuleKey rule;
        // 分组属性（docs/compile.md §5.3）。构造签名保留拆开的 category 实参，既有的
        // 全部注册点因此无需改动；其余四个属性按默认值（head / next / tailable = true、
        // tail = false），需要时由注册方在使用点直接写 `rule->attr.head = false` 等。
        StmtAttr attr;
        std::any rootNode;
        BlockRule::Ptr subBlock;
#ifndef NDEBUG
        std::optional<std::function<void()>> inspector;
#endif

        StmtRule(const RuleKey &rule, size_t category, std::any rootNode, BlockRule::Ptr subBlock)
            : rule(rule), attr{category, true, true, false, true}, rootNode(rootNode), subBlock(subBlock) {}

        std::optional<AST> parse(TokenStream &stream, size_t level)
        {
#ifndef NDEBUG
            if (inspector.has_value())
                inspector.value()();
#endif
            AST ast{
                .rule = rule,
                .filename = stream.filename,
                .position = {},
                .subNodes = {},
            };
            auto startPos = stream.getPos();
            auto next = stream.next();
            ast.position = next.position;
            stream.reset(startPos);
            auto res = parseNode(rootNode, stream);
            if (!res.has_value())
            {
                stream.reset(startPos);
                return std::nullopt;
            }
            ast.subNodes.push_back(res.value());
            if (subBlock != nullptr)
            {
                next = stream.next();
                if (next.data != u8":") {
                    stream.reset(startPos);
                    return std::nullopt;
                }
                next = stream.next();
                if (next.type != Tokenizer::TokenType::EOL) {
                    stream.reset(startPos);
                    return std::nullopt;
                }
                ast.subNodes.push_back(subBlock->parse(stream, level + 1));
            } else {
                next = stream.next();
                if (next.type != Tokenizer::TokenType::EOL) {
                    stream.reset(startPos);
                    return std::nullopt;
                }
            }
            return ast;
        }
    };
}

#endif // BIUC_PARSER_HPP
