#include "tokenizer.hpp"
#include "parser.hpp"
#include "macro.hpp"

int main()
{
    using namespace biuc;

    Tokenizer tokenizer("demo.biu", std::make_unique<std::ifstream>("/home/azurity/projects/toys/mobius-bootstrap/cbiuc-2026-2/demo.biu"), false);
    TokenStream stream(std::move(tokenizer));
    auto keywords = std::make_shared<std::set<std::u8string>>();
    initStandardTokenStream(stream, keywords);

    auto commonExp = std::make_shared<Expression>();
    auto expStmt = std::make_shared<StmtRule>(RuleKey{u8"builtin", u8"expression-stmt"}, 0, commonExp, nullptr);
    auto commonBlock = std::make_shared<BlockRule>(BlockRule{expStmt});
    commonBlock->rule = {u8"builtin", u8"commonBlock"};

    keywords->insert(u8"pass");
    commonBlock->subRules.push_back(std::make_shared<StmtRule>(
        RuleKey{u8"builtin", u8"pass"},
        0,
        TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"pass"},
        nullptr));

    initMacrosStmt(commonBlock, keywords);

    while (true)
    {
        auto token = stream.next();
        std::cout << token.debug() << std::endl;
        if (token.type == Tokenizer::TokenType::EndOfFile)
        {
            break;
        }
    }
    stream.reset(0);

    auto ast = commonBlock->parse(stream, 0);
    std::cout << ast.debug() << std::endl;

    return 0;
}
