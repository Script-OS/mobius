// 文法类单元测试共享辅助（头文件实现，仅供 test/ 目录下的测试翻译单元包含）
//
// 自 test/macro_test.cpp 匿名命名空间迁出：makeStream / makeTok /
// makeStandardBlock / parseAll / parseError / collectTokenStream / subAst /
// subToken / ruleOf 为宏文法测试（test/macro_test.cpp）与 commonExp 一般表达式
// 文法测试（test/common_exp_test.cpp）共用。宏专用 macroExpOf 留在 macro_test.cpp；
// CommonExp 专用 expAstOf / isExp 迁往 test/common_exp_test.cpp——两者依赖 Catch2
// REQUIRE 宏与各自文法语义，不入本头（故本头不依赖 Catch2）。
//
// 本头全部函数以 inline 定义于 biuc 命名空间：多个测试翻译单元包含同一函数定义
// 不产生多重定义 / ODR 问题（头文件实现纪律同 test/catch2_u8string_maker.hpp）。
//
// makeStandardBlock 复刻 CompileContext（compile.hpp）构造的内置环境装配（oracle:
// docs/grammar/parser.md §8、docs/grammar/macro.md §3.3、docs/grammar/exp.md §8）：
// commonBlock = expression-stmt（commonExp 14 层运算符优先级表，initCommonExp 装配）
// + pass + initMacrosStmt 注册的宏规则；与 compile.hpp ctor 同款调用——两处装配
// 须同步（见 src/biuc/exp.hpp 头注释与 docs/grammar/exp.md §8）。

#ifndef GRAMMAR_TEST_UTIL_HPP
#define GRAMMAR_TEST_UTIL_HPP

#include <format>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../src/biuc/tokenizer.hpp"
#include "../src/biuc/parser.hpp"
#include "../src/biuc/macro.hpp"
#include "../src/biuc/exp.hpp"
#include "../src/biuc/import.hpp"
#include "../src/biuc/var.hpp"
#include "../src/biuc/assign.hpp"
#include "../src/biuc/control.hpp"
#include "../src/biuc/def.hpp"
#include "../src/biuc/return.hpp"
#include "../src/biuc/loop.hpp"
#include "../src/biuc/compile.hpp" // importStateOf 的定义（import.hpp 的 transform 回调依赖）

namespace biuc
{

    inline std::unique_ptr<std::istream> makeStream(const std::string &text)
    {
        return std::make_unique<std::istringstream>(text);
    }

    inline Tokenizer makeTok(const std::string &text, const std::string &filename = "test.biu")
    {
        return Tokenizer(filename, makeStream(text), false);
    }

    // 复刻 CompileContext（compile.hpp）构造的内置环境装配：commonBlock
    // （expression-stmt + pass + 宏规则；装配细节见 docs/grammar/parser.md §8 与
    // docs/grammar/macro.md §3.3；关键词谓词按值捕获 keywords，故解析期间须保持
    // 集合存活）
    inline BlockRule::Ptr makeStandardBlock(std::shared_ptr<std::set<std::u8string>> &keywords)
    {
        auto commonExp = std::make_shared<Expression>();
        // commonExp 一般表达式文法（docs/grammar/exp.md）：14 层运算符优先级表 +
        // Var/Int/Str/Self/self 原子 + not/is/and/xor/or/await 六个词形运算符关键字
        // （Self/self 为关键字原子、亦保留）。与 compile.hpp ctor 同款调用（两处装配须
        // 同步，见 exp.hpp 头注释与 exp.md §装配）。
        initCommonExp(commonExp, keywords);
        auto expStmt = std::make_shared<StmtRule>(RuleKey{u8"builtin", u8"expression-stmt"}, 0, commonExp, nullptr);
        auto commonBlock = std::make_shared<BlockRule>(BlockRule{expStmt});
        commonBlock->rule = {u8"builtin", u8"commonBlock"};

        keywords->insert(u8"pass");
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{u8"builtin", u8"pass"},
            0,
            TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"pass"},
            nullptr));

        // initMacrosStmt 现同时注册四条宏语句规则的语义检查 TransformRule（见 macro.hpp）；
        // initImportsStmt 注册四条 import 语句规则（文法 + 三阶段回调，见 import.hpp）——
        // 与 compile.hpp 构造装配同步（装配双点纪律）。文法测试不消费 transforms，
        // 本地建空表传入即可。
        std::vector<TransformRule> transforms;
        initMacrosStmt(commonBlock, keywords, transforms);
        // 变量定义与初始化语句（let / const，见 var.md）：与 compile.hpp ctor 同款调用、
        // 同款**顺序**（先 vars 后 imports，装配双点纪律）。文法测试不消费 transforms。
        initVarsStmt(commonBlock, commonExp, keywords, transforms);
        // 赋值语句（assign.md）：同样必须在 vars 之后、imports 之前（逆序匹配 → 比
        // expression-stmt 先尝试）。文法测试不消费 transforms。
        initAssignStmt(commonBlock, commonExp, keywords, transforms);
        initImportsStmt(commonBlock, keywords, transforms);
        // 条件控制语句（if / elif / else，见 docs/grammar/if.md）：与 compile.hpp ctor
        // 同款调用、同款**顺序**（在 imports 之后 → 逆序匹配最先尝试；文法测试只消费
        // 语句规则，不消费 transforms）。
        initControlStmt(commonBlock, commonExp, keywords, transforms);
        initLoopStmt(commonBlock, commonExp, keywords, transforms);
        initDefStmt(commonBlock, commonExp, keywords, transforms);
        // 返回语句（docs/grammar/return.md）：与 compile.hpp ctor 同款调用、同款顺序
        //（在 def 之后 → 逆序匹配最先尝试）。
        initReturnStmt(commonBlock, commonExp, keywords, transforms);
            initExceptionStmt(commonBlock, commonExp, keywords, transforms);
        // enum 定义语句与 enum 专用 block（docs/grammar/enum.md）：同款调用、同款顺序
        //（最后 → 逆序匹配最先尝试）；文法测试不消费 blocks，忽略返回的 enumBlock。
        (void)initEnumStmt(commonBlock, keywords, transforms);
        // interface 定义语句与 interface 专用 block（docs/grammar/interface.md）：同款调用、
        // 同款顺序（最后 → 逆序匹配最先尝试）；文法测试不消费 blocks，忽略返回的 interfaceBlock。
        (void)initInterfaceStmt(commonBlock, commonExp, keywords, transforms);
        // 类定义语句与 classBlock（docs/grammar/class.md）：与 compile.hpp 同款调用、
        // 同款顺序（在 initDecoratorStmt 之前注册 → SyntaxConvert 应用晚于装饰器规则）。
        // 文法测试不消费 blocks，忽略返回的 classBlock。
        // 文法测试不消费 blocks，但仍需 classBlock 以挂接 decoratorStmt。
        BlockRule::Ptr classBlock = initClassStmt(commonBlock, commonExp, keywords, transforms);
        // 装饰器语句（docs/grammar/decorator.md）：与 compile.hpp 同款调用、同款顺序
        //（最后注册 → 逆序匹配最先尝试）。
        initDecoratorStmt(commonBlock, commonExp, keywords, transforms);
        // 类体里也能写装饰器（`@classmethod`）：decoratorStmt 此时才注册（docs/grammar/class.md §6）。
        classAttachDecoratorStmt(commonBlock, classBlock);
        initExpStmtTransforms(transforms); // 表达式语句 → $IR/exp（与 compile.hpp 同步，见 exp.md §9）
        return commonBlock;
    }

    // 完整解析：文本 → Tokenizer → TokenStream → 标准装配 → BlockRule::parse(0)
    inline AST parseAll(const std::string &text, const std::string &filename = "test.biu")
    {
        auto tok = makeTok(text, filename);
        TokenStream stream(std::move(tok));
        auto keywords = std::make_shared<std::set<std::u8string>>();
        initStandardTokenStream(stream, keywords);
        auto block = makeStandardBlock(keywords);
        return block->parse(stream, 0);
    }

    // 解析直至抛错，返回 what()；未抛错返回 "<no exception>"
    inline std::string parseError(const std::string &text, const std::string &filename = "test.biu")
    {
        try
        {
            parseAll(text, filename);
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    // 完整 token 流（标准装配后逐个 next()，TokenStream::debug() 格式）
    inline std::vector<std::string> collectTokenStream(const std::string &text, const std::string &filename = "test.biu")
    {
        auto tok = makeTok(text, filename);
        TokenStream stream(std::move(tok));
        auto keywords = std::make_shared<std::set<std::u8string>>();
        initStandardTokenStream(stream, keywords);
        // 复刻 CompileContext 装配：makeStandardBlock 插入全部保留关键字
        // （pass + initMacrosStmt 的 macro/import + initCommonExp 的 not/is/and/xor/or/await
        // 六词形运算符与关键字原子 Self，影响词法分类 subtype），否则 demo.biu 的
        // macro/pass 不会以 keyword（subtype 1）出现
        makeStandardBlock(keywords);
        std::vector<std::string> out;
        for (;;)
        {
            auto tk = stream.next();
            out.push_back(tk.debug());
            if (tk.type == Tokenizer::TokenType::EndOfFile)
                break;
        }
        return out;
    }

    // AST 子节点访问辅助（ASTSub = variant<monostate, Token, AST>）
    inline const AST *subAst(const AST &ast, size_t i)
    {
        if (i >= ast.subNodes.size())
            return nullptr;
        return std::holds_alternative<AST>(ast.subNodes[i]) ? &std::get<AST>(ast.subNodes[i]) : nullptr;
    }

    inline const TokenStream::Token *subToken(const AST &ast, size_t i)
    {
        if (i >= ast.subNodes.size())
            return nullptr;
        return std::holds_alternative<TokenStream::Token>(ast.subNodes[i]) ? &std::get<TokenStream::Token>(ast.subNodes[i]) : nullptr;
    }

    inline std::string ruleOf(const AST &ast)
    {
        return std::format("{}/{}", std::string(std::get<0>(ast.rule).begin(), std::get<0>(ast.rule).end()),
                           std::string(std::get<1>(ast.rule).begin(), std::get<1>(ast.rule).end()));
    }

} // namespace biuc

#endif // GRAMMAR_TEST_UTIL_HPP
