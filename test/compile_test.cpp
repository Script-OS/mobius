// 单元测试：编译上下文与 transform 管线骨架（src/biuc/compile.hpp）
//
// 测试基准（oracle）：
//   docs/compile.md
//     §2    编译上下文（三组件：① 词法读取器 / ② 语法解释环境 / ③ transform 规则表；
//           构造时装配内置环境 = commonBlock（expression-stmt + pass + 宏文法系列），
//           与 main.cpp 一致）
//     §3    RuleKey（规则集 + 语法条目；$IR / builtin 规则集常量）
//     §4    公开内容（isPublicName 判定、PublicEntry 登记）
//     §5    transform 五阶段（TransformStage 顺序与 TransformRule 骨架）
//   docs/grammar/parser.md（§5 StmtRule / §6 BlockRule / §8 顶层装配）
//   docs/grammar/tokenizer.md（§3.1 终结符定义：keyword 词表 = macro/pass）
//
// 所有输入统一带尾随换行（与 tokenizer 测试同一约定）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；std::u8string /
// char8_t 字符串的打印特化见 test/catch2_u8string_maker.hpp。

#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"

#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "../src/biuc/compile.hpp"

using namespace biuc;

namespace
{

    std::unique_ptr<std::istream> makeStream(const std::string &text)
    {
        return std::make_unique<std::istringstream>(text);
    }

    // 构造带指定源码文本的编译上下文（文件词法读取器用 istringstream 注入，
    // oracle: docs/compile.md §2 —— CompileContext 双构造中的 TokenStream 注入形态）。
    CompileContext makeCtx(const std::string &text)
    {
        return CompileContext(TokenStream(Tokenizer("test.biu", makeStream(text), false)));
    }

} // namespace

TEST_CASE("Compile.RuleSetConstants", "[Compile]")
{
    // oracle: docs/compile.md §3 —— 内置规则集 builtin、最底层语法层规则集 $IR。
    REQUIRE(std::u8string(IR_RULE_SET) == u8"$IR");
    REQUIRE(std::u8string(BUILTIN_RULE_SET) == u8"builtin");
}

TEST_CASE("Compile.IsPublicName", "[Compile]")
{
    // oracle: docs/compile.md §4 —— 非空且首字符非 '_' 的名称视为公开（跨 module 可访问）。
    REQUIRE(isPublicName(u8"main"));
    REQUIRE(isPublicName(u8"init_entry"));
    REQUIRE(!isPublicName(u8"_internal"));
    REQUIRE(!isPublicName(u8"_"));
    REQUIRE(!isPublicName(u8""));
}

TEST_CASE("Compile.TransformStages", "[Compile]")
{
    // oracle: docs/compile.md §5 —— 五阶段顺序：语义检查 / block-category 转换 /
    // 变量名注册 / 变量分析 / 语法转换。
    // （libstdc++ 的 std::to_underlying 仅 C++23 可用，此处以 static_cast 断言。）
    using U = std::uint8_t;
    REQUIRE(static_cast<U>(TransformStage::SemanticCheck) == 0);
    REQUIRE(static_cast<U>(TransformStage::BlockCategory) == 1);
    REQUIRE(static_cast<U>(TransformStage::VarRegister) == 2);
    REQUIRE(static_cast<U>(TransformStage::VarAnalysis) == 3);
    REQUIRE(static_cast<U>(TransformStage::SyntaxConvert) == 4);
}

TEST_CASE("Compile.LexerComponent", "[Compile]")
{
    // oracle: docs/compile.md §2 组件① —— 编译上下文内建词法读取器；
    // "pass\n" 的完整 token 序列（Word(关键字 pass) → EOL → EndOfFile，
    // 非空内容首行无前导 EOL；格式 <类型,子类型@行:列> `数据`，见 tokenizer.md）。
    CompileContext ctx = makeCtx("pass\n");
    std::vector<std::string> got;
    while (true)
    {
        auto token = ctx.lexer.next();
        got.push_back(token.debug());
        if (token.type == Tokenizer::TokenType::EndOfFile)
        {
            break;
        }
    }
    REQUIRE(got == std::vector<std::string>{
                       "<Word,1@1:1> `pass`",
                       "<EOL,0@1:5> ``",
                       "<EndOfFile,0@1:5> ``",
                   });
}

TEST_CASE("Compile.SyntaxEnvironmentTopLevel", "[Compile]")
{
    // oracle: docs/compile.md §2 —— 语法解释环境（②）与顶层解析；
    // 构造后 blocks/expressions 各含 1 项（commonBlock / commonExp）、
    // transforms/publics 初始为空；parseTopLevel() 对 "pass\n" 产出
    // commonBlock 块 AST，其唯一子节点为 pass 语句 AST（{builtin, pass}，subId 0）。
    CompileContext ctx = makeCtx("pass\n");

    REQUIRE(ctx.blocks.size() == 1);
    REQUIRE(ctx.expressions.size() == 1);
    REQUIRE(ctx.transforms.empty());
    REQUIRE(ctx.publics.empty());

    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    REQUIRE(std::get<0>(ast->rule) == u8"builtin");
    REQUIRE(std::get<1>(ast->rule) == u8"commonBlock");
    REQUIRE(ast->subNodes.size() == 1);

    const auto &passAst = std::get<AST>(ast->subNodes[0]);
    REQUIRE(std::get<0>(passAst.rule) == u8"builtin");
    REQUIRE(std::get<1>(passAst.rule) == u8"pass");
    REQUIRE(passAst.subId == 0);
}

TEST_CASE("Compile.TransformTableExtensible", "[Compile]")
{
    // oracle: docs/compile.md §2 组件③ / §5 —— transform 规则表按 RuleKey 索引、
    // 每阶段可选回调（macro 可扩展）；未设置的回调跳过该阶段。
    CompileContext ctx = makeCtx("pass\n");
    ctx.transforms.push_back(TransformRule{
        RuleKey{BUILTIN_RULE_SET, u8"pass"},
        std::nullopt,
        std::nullopt,
        std::nullopt,
        std::nullopt,
        [](CompileContext &, AST &) {},
    });
    REQUIRE(ctx.transforms.size() == 1);
    REQUIRE(std::get<0>(ctx.transforms[0].rule) == u8"builtin");
    REQUIRE(std::get<1>(ctx.transforms[0].rule) == u8"pass");
    REQUIRE(ctx.transforms[0].semanticCheck.has_value() == false);
    REQUIRE(ctx.transforms[0].syntaxConvert.has_value() == true);
}

TEST_CASE("Compile.PublicsRegistration", "[Compile]")
{
    // oracle: docs/compile.md §4 —— 公开内容登记表（publics）：
    // 非下划线开头名称登记为 PublicEntry{name, rule}，呼应 §5 变量名注册阶段。
    CompileContext ctx = makeCtx("pass\n");
    ctx.publics.push_back(PublicEntry{u8"main", RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"}});
    REQUIRE(ctx.publics.size() == 1);
    REQUIRE(ctx.publics[0].name == u8"main");
    REQUIRE(isPublicName(ctx.publics[0].name));
    REQUIRE(std::get<0>(ctx.publics[0].rule) == u8"builtin");
    REQUIRE(std::get<1>(ctx.publics[0].rule) == u8"expression-stmt");
}
