#include "parser.hpp"

using namespace biuc;

AST BlockRule::parse(TokenStream &stream, size_t level)
{
    AST ast{
        .rule = rule,
        .filename = stream.filename,
        .position = {},
        .subNodes = {},
    };
    auto startPos = stream.getPos();
    auto next = stream.next();
    ast.position = next.position;
    bool multi = level == 0;
    if (next.type == Tokenizer::TokenType::Indent)
    {
        multi = true;
    }
    else
    {
        stream.reset(startPos);
    }
    while (true)
    {
        auto localPos = stream.getPos();
        auto token = stream.next();
        if (token.type == Tokenizer::TokenType::EndOfFile)
        {
            break;
        }
        if (token.type == Tokenizer::TokenType::Dedent)
        {
            if (!multi)
            {
                throw error(*stream.filename, token.position, "unexplained dedent.");
            }
            break;
        }
        if (multi && token.type == Tokenizer::TokenType::EOL)
        {
            continue;
        }
        auto position = token.position;
        stream.reset(localPos);
        bool matched = false;
        for (const auto &iter : subRules | std::views::reverse)
        {
            auto res = iter->parse(stream, level);
            if (res.has_value())
            {
                ast.subNodes.push_back(res.value()),
                    matched = true;
                break;
            }
        }
        if (!matched)
        {
            throw error(*stream.filename, token.position, "block parse failed.");
        }
        if (!multi)
        {
            break;
        }
    }
    return ast;
}

std::optional<AST> Expression::parse(TokenStream &stream)
{
    // auto ctxMark = ctx.mark();
    auto startPos = stream.getPos();
    std::vector<OpSymbol> symbolStack;
    std::vector<int> opLevelStack{int(opTable.size())};
    while (true)
    {
        auto pos = stream.getPos();
        auto token = stream.next();
        if (wordTypes.find(token.type) != wordTypes.end())
        {
            auto ast = parseWord(token, stream);
            if (ast.has_value())
            {
                symbolStack.push_back(ast.value());
                continue;
            }
        }
        stream.reset(pos);
        bool latestValue = !symbolStack.empty() && symbolStack.back().index() == 1;
        bool matched = false;
        for (int oplevel = 0; oplevel < opTable.size(); oplevel++)
        {
            // fold left part
            while (true)
            {
                if (opLevelStack.back() > oplevel)
                {
                    break;
                }
                if (symbolStack.size() < 2 || (symbolStack.rbegin() + 1)->index() == 1)
                {
                    // fold fail
                    stream.reset(startPos);
                    // ctx.reset(ctxMark);
                    return std::nullopt;
                }
                auto &op = std::get<OpDescInStack>(*(symbolStack.rbegin() + 1));
                if (op.desc->type == OpType::PreUnary)
                {
                    AST ret{
                        .rule = rule,
                        .subId = op.desc->subId,
                        .filename = stream.filename,
                        .position = op.position,
                        .subNodes = {std::get<AST>(symbolStack.back())},
                    };
                    symbolStack.pop_back();
                    symbolStack.back() = ret;
                }
                else if (op.desc->type == OpType::Binary)
                {
                    if (symbolStack.size() < 3)
                    {
                        // fold fail
                        stream.reset(startPos);
                        // ctx.reset(ctxMark);
                        return std::nullopt;
                    }
                    AST ret{
                        .rule = rule,
                        .subId = op.desc->subId,
                        .filename = stream.filename,
                        .position = op.position,
                        .subNodes = {std::get<AST>(*(symbolStack.rbegin() + 2)), std::get<AST>(symbolStack.back())},
                    };
                    symbolStack.pop_back();
                    symbolStack.pop_back();
                    symbolStack.back() = ret;
                }
                opLevelStack.pop_back();
            }
            for (const auto &op : opTable[oplevel])
            {
                if (op.type == OpType::VarLike && !latestValue)
                {
                    auto ret = parseNode(op.subRule, stream);
                    if (ret.has_value() && ret.value().index() == 2)
                    {
                        symbolStack.emplace_back(std::get<AST>(ret.value()));
                        matched = true;
                        break;
                    }
                }
                else if (op.type == OpType::PostUnary)
                {
                    if (!latestValue)
                    {
                        continue;
                    }
                    auto localPos = stream.getPos();
                    auto next = stream.next();
                    auto position = next.position;
                    stream.reset(localPos);
                    auto ret = parseNode(op.subRule, stream);
                    if (ret.has_value())
                    {
                        AST val{
                            .rule = rule,
                            .subId = op.subId,
                            .filename = stream.filename,
                            .position = position,
                            .subNodes = {std::get<AST>(symbolStack.back()), ret.value()},
                        };
                        symbolStack.back() = val;
                        matched = true;
                        break;
                    }
                }
                else if (op.type == OpType::PreUnary)
                {
                    if (latestValue || op.subRule.type() != typeid(TokenNode))
                    {
                        continue;
                    }
                    auto localPos = stream.getPos();
                    auto token = stream.next();
                    if (token.data != std::any_cast<TokenNode>(op.subRule).specValue)
                    {
                        stream.reset(localPos);
                        continue;
                    }
                    symbolStack.emplace_back(OpDescInStack{
                        &op,
                        token.position,
                    });
                    opLevelStack.push_back(oplevel);
                    matched = true;
                    break;
                }
                else if (op.type == OpType::Binary)
                {
                    if (op.subRule.type() != typeid(TokenNode))
                    {
                        continue;
                    }
                    auto localPos = stream.getPos();
                    auto token = stream.next();
                    if (token.data != std::any_cast<TokenNode>(op.subRule).specValue)
                    {
                        stream.reset(localPos);
                        continue;
                    }
                    symbolStack.emplace_back(OpDescInStack{
                        &op,
                        token.position,
                    });
                    opLevelStack.push_back(oplevel);
                    matched = true;
                    break;
                }
            }
            if (matched)
            {
                break;
            }
        }
        if (!matched)
        {
            while (true)
            {
                if (opLevelStack.back() >= opTable.size())
                {
                    break;
                }
                if (symbolStack.size() < 2 || (symbolStack.end() - 2)->index() == 1)
                {
                    // fold fail
                    stream.reset(startPos);
                    // ctx.reset(ctxMark);
                    return std::nullopt;
                }
                auto op = std::get<0>(*(symbolStack.end() - 2));
                if (op.desc->type == OpType::PreUnary)
                {
                    AST ret{
                        .rule = rule,
                        .subId = op.desc->subId,
                        .filename = stream.filename,
                        .position = op.position,
                        .subNodes = {std::get<AST>(symbolStack.back())},
                    };
                    symbolStack.pop_back();
                    symbolStack.back() = ret;
                }
                else if (op.desc->type == OpType::Binary)
                {
                    if (symbolStack.size() < 3)
                    {
                        // fold fail
                        stream.reset(startPos);
                        // ctx.reset(ctxMark);
                        return std::nullopt;
                    }
                    AST ret{
                        .rule = rule,
                        .subId = op.desc->subId,
                        .filename = stream.filename,
                        .position = op.position,
                        .subNodes = {std::get<AST>(*(symbolStack.rbegin() + 2)), std::get<AST>(symbolStack.back())},
                    };
                    symbolStack.pop_back();
                    symbolStack.pop_back();
                    symbolStack.back() = ret;
                }
                opLevelStack.pop_back();
            }
            break;
        }
    }
    if (symbolStack.size() != 1)
    {
        stream.reset(startPos);
        // ctx.reset(ctxMark);
        return std::nullopt;
    }
    return std::get<AST>(symbolStack.front());
}