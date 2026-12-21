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
    if (requireNonEmpty)
    {
        bool hasStatement = false;
        for (const auto &sub : ast.subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                hasStatement = true;
                break;
            }
        if (!hasStatement)
            throw error(*stream.filename, ast.position, "block parse failed.");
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
        // 右操作数前缀扩展（commonExp 的 await）：当栈顶是一个尚缺右操作数的二元运算符，
        // 且当前 token 是 allowRightOperandPrefix 前缀时，直接把这个前缀压栈而不走通常的
        // “先折叠更高优先级运算符”路径。否则低优先级前缀（await 在层 12）会让层 4 的 + 先
        // 尝试折叠而因缺右操作数失败。前缀自己的优先级不变，后续仍按栈序折叠（await 继续
        // 包含其右侧的高优先级运算），因此 await a + b 仍是 await (a + b)。
        if (!latestValue && !symbolStack.empty() && symbolStack.back().index() == 0)
        {
            const auto &pending = std::get<OpDescInStack>(symbolStack.back());
            if (pending.desc->type == OpType::Binary)
            {
                const int pendingLevel = opLevelStack.back();
                for (int oplevel = pendingLevel + 1;
                     oplevel < static_cast<int>(opTable.size()) && !matched; ++oplevel)
                {
                    for (const auto &op : opTable[oplevel])
                    {
                        if (op.type != OpType::PreUnary || !op.rightOperandPrefix ||
                            op.subRule.type() != typeid(TokenNode))
                            continue;
                        if (token.data != std::any_cast<TokenNode>(op.subRule).specValue)
                            continue;
                        symbolStack.emplace_back(OpDescInStack{&op, token.position});
                        opLevelStack.push_back(oplevel);
                        matched = true;
                        break;
                    }
                }
            }
        }
        if (matched)
            (void)stream.next(); // 前缀 token 已由上面命中，推进流（正常路径在 op 匹配时消费）
        for (int oplevel = 0; !matched && oplevel < opTable.size(); oplevel++)
        {
            // fold left part
            while (true)
            {
                if (opLevelStack.back() > oplevel)
                {
                    break;
                }
                if (symbolStack.size() < 2 || symbolStack.back().index() != 1 ||
                    (symbolStack.rbegin() + 1)->index() == 1)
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
                    if (symbolStack.size() < 3 || (symbolStack.rbegin() + 2)->index() != 1)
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
                if (symbolStack.size() < 2 || symbolStack.back().index() != 1 ||
                    (symbolStack.end() - 2)->index() == 1)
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
                    if (symbolStack.size() < 3 || (symbolStack.rbegin() + 2)->index() != 1)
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