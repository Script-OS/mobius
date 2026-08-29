// 单元测试：编译上下文与 transform 管线骨架（src/biuc/compile.hpp）
//
// 测试基准（oracle）：
//   docs/compile.md
//     §2    编译上下文（三组件：① 词法读取器 / ② 语法解释环境 / ③ transform 规则表；
//           构造时装配内置环境 = commonBlock（expression-stmt + pass + 宏文法系列，
//           与 compile.hpp CompileContext 构造一致））
//     §3    RuleKey（规则集 + 语法条目；$IR / builtin 规则集常量）
//     §4    公开内容（isPublicName 判定、PublicEntry 登记）
//     §5    transform 五阶段（TransformStage 顺序与 TransformRule 骨架；
//           语义检查阶段的内置 macro 注册行为 = transforms 表注册 + CompileContext::runTransforms）
//   docs/grammar/parser.md（§5 StmtRule / §6 BlockRule / §8 顶层装配；§3 linkParents）
//   docs/grammar/tokenizer.md（§3.1 终结符定义：keyword 词表 = macro/pass/import）
//   docs/grammar/macro.md（§2.8 macro_import 语句）
//
// 所有输入统一带尾随换行（与 tokenizer 测试同一约定）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；std::u8string /
// char8_t 字符串的打印特化见 test/catch2_u8string_maker.hpp。

#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"

#include <memory>
#include <set>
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
    // transforms 初始含 4 条内置 macro 语句的语义检查规则、publics 初始为空；
    // parseTopLevel() 对 "pass\n" 产出 moduleRoot 包装树：子0 = 文件根 block
    //（commonBlock，唯一子节点为 pass 语句 AST（{builtin, pass}，subId 0））、
    // 子1 = 增补的空 commonBlock 节点（承载 biu_module$macro 入口，见 §6.2）。
    CompileContext ctx = makeCtx("pass\n");

    REQUIRE(ctx.blocks.size() == 1);
    REQUIRE(ctx.expressions.size() == 1);
    REQUIRE(ctx.transforms.size() == 4); // 内置 macro 语句的语义检查规则（macro_block/macro_block_add/macro_stmt/macro_import）
    REQUIRE(ctx.publics.empty());

    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    REQUIRE(std::get<0>(ast->rule) == u8"builtin");
    REQUIRE(std::get<1>(ast->rule) == u8"moduleRoot");
    REQUIRE(ast->subNodes.size() == 2);

    const auto &fileRoot = std::get<AST>(ast->subNodes[0]); // 子0：文件根 block
    REQUIRE(std::get<0>(fileRoot.rule) == u8"builtin");
    REQUIRE(std::get<1>(fileRoot.rule) == u8"commonBlock");
    REQUIRE(fileRoot.subNodes.size() == 1);
    const auto &passAst = std::get<AST>(fileRoot.subNodes[0]);
    REQUIRE(std::get<0>(passAst.rule) == u8"builtin");
    REQUIRE(std::get<1>(passAst.rule) == u8"pass");
    REQUIRE(passAst.subId == 0);

    const auto &macroEntryBlock = std::get<AST>(ast->subNodes[1]); // 子1：增补空节点（macro 入口承载）
    REQUIRE(std::get<1>(macroEntryBlock.rule) == u8"commonBlock");
    REQUIRE(macroEntryBlock.subNodes.empty());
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
        [](CompileContext &, AST &ast) { return std::vector<AST>{std::move(ast)}; }, // 恒等转换（新实现：syntaxConvert 回调返回替换节点向量，docs/compile.md §5）
    });
    // 前 4 条为构造时注册的内置 macro 语义检查规则，第 5 条为手动追加的 pass 规则；
    // 按规则键查找 pass 条目（不依赖下标）。
    REQUIRE(ctx.transforms.size() == 5);
    const TransformRule *passRule = nullptr;
    for (const auto &tr : ctx.transforms)
        if (std::get<1>(tr.rule) == u8"pass")
            passRule = &tr;
    REQUIRE(passRule != nullptr);
    REQUIRE(std::get<0>(passRule->rule) == u8"builtin");
    REQUIRE(passRule->semanticCheck.has_value() == false);
    REQUIRE(passRule->syntaxConvert.has_value() == true);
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

TEST_CASE("Compile.SemanticCheckParentLinks", "[Compile]")
{
    // oracle: docs/compile.md §5 / parser.md §3 —— runTransforms 前置 linkParents
    // 在最终树上建立 parent 链：根（moduleRoot）parent == nullptr；子0 文件根 block
    // 与子1 增补空 block 的 parent == 根；文件根 block 下的语句 parent == 文件根 block；
    // 包装节点 parent == 语句。
    CompileContext ctx = makeCtx("macro block demo\nmacro stmt dbgStmt None Keyword(\"debugger\")\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    REQUIRE(ast->subNodes.size() == 2);

    ctx.runTransforms(*ast);

    CHECK(ast->parent == nullptr); // 根节点（moduleRoot）parent 为 nullptr
    const auto &fileRoot = std::get<AST>(ast->subNodes[0]);
    CHECK(fileRoot.parent == &*ast); // 文件根 block 直接挂 moduleRoot 下
    const auto &stmt1 = std::get<AST>(fileRoot.subNodes[0]);
    CHECK(stmt1.parent == &fileRoot); // macro_block 语句直接挂文件根 block 下
    const auto &wrapper = std::get<AST>(stmt1.subNodes[0]);
    CHECK(wrapper.parent == &stmt1); // 根 SeqNode 包装的 parent 为语句
    const auto &macroEntryBlock = std::get<AST>(ast->subNodes[1]);
    CHECK(macroEntryBlock.parent == &*ast); // 增补空 block（macro 入口承载）挂 moduleRoot 下
    CHECK(macroEntryBlock.subNodes.empty());
    CHECK(ast->subNodes.size() == 2); // 语义检查不改变树结构
}

TEST_CASE("Compile.SemanticCheckMacroStatements", "[Compile]")
{
    // oracle: docs/compile.md §5 / macro.md §2.8 —— 所有 macro 语句的语义检查回调
    //（注册于 transforms 表，initMacrosStmt；runTransforms 驱动）仅校验文件根 block
    // 归属（直接 parent 为文件根 block、祖父 rule 为 builtin/moduleRoot），不再登记
    // 任何内容——macro 注册操作编译进模块的 macro 入口函数，运行期经
    // 宏入口 args 的 biu_native（指向编译器上下文）访问（runtime/layout.md §6.2）。
    // 此处验证合法 macro 语句通过语义检查（不抛错）、不改树结构，parent 链正常建立。
    CompileContext ctx = makeCtx("macro block demo\nmacro stmt dbgStmt None Keyword(\"debugger\")\nmacro import lib.vec\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    REQUIRE(ast->subNodes.size() == 2); // moduleRoot：文件根 block + 增补空 block

    CHECK_NOTHROW(ctx.runTransforms(*ast));

    // 语义检查不改树结构（各语句仍挂文件根 block 下，parent 链由 linkParents 建立）。
    REQUIRE(ast->subNodes.size() == 2);
    const auto &fileRoot = std::get<AST>(ast->subNodes[0]);
    REQUIRE(fileRoot.subNodes.size() == 3);
    for (const auto &sub : fileRoot.subNodes)
    {
        const auto &stmt = std::get<AST>(sub);
        CHECK(stmt.parent == &fileRoot);
    }
}

TEST_CASE("Compile.SemanticCheckMacroImportNoPackageValidation", "[Compile]")
{
    // oracle: docs/compile.md §5 / macro.md §2.8 —— 语义检查阶段不再校验 macro-import
    // 包名（无 IdentifierRE 整段校验、无关键字校验），仅做文件根 block 归属检查（不再登记
    // 任何内容——macro 注册编译进模块 macro 入口函数，运行期经宏入口 args 的
    // biu_native（指向编译器上下文）访问（runtime/layout.md §6.2））。包名段合法性全部由解析层覆盖：关键字恒为 subtype-1（KeywordTokenId）、
    // qualified_name 只消费 subtype-0 标识符；'bad-name' 的 '-' 拆为 Symbol 同样不匹配
    // → 均在解析期即失败（block parse failed.，见 Macro_Import.KeywordSegmentFailsAtParse
    // 与 Cli.BuildMacroImportInvalidPackage）。此处以 subtype-0 手工构造 AST 验证语义层
    // 对任意标识符段（含非法字符段与关键字段段）均接受（结构对齐 parseTopLevel 实测：
    // moduleRoot → 文件根 block{commonBlock} → stmt{builtin/macro_import} →
    // 包装 SeqNode{macro, import, qname}；增补空 block 作 moduleRoot 子1）。
    auto makeTree = [](std::initializer_list<TokenStream::Token> segs) {
        AST qname{
            .rule = RuleKey{u8"", u8""},
            .subId = 0,
            .filename = std::make_shared<std::string>("test.biu"),
            .position = {1, 1},
            .subNodes = {},
        };
        for (const auto &t : segs)
        {
            qname.subNodes.emplace_back(t);
        }
        AST wrapper{
            .rule = RuleKey{u8"", u8""},
            .subId = 0,
            .filename = std::make_shared<std::string>("test.biu"),
            .position = {1, 1},
            .subNodes = {},
        };
        wrapper.subNodes.emplace_back(TokenStream::Token{Tokenizer::TokenType::Word, KeywordTokenId, {1, 1}, u8"macro"});
        wrapper.subNodes.emplace_back(TokenStream::Token{Tokenizer::TokenType::Word, KeywordTokenId, {1, 7}, u8"import"});
        wrapper.subNodes.emplace_back(std::move(qname));
        AST stmt{
            .rule = RuleKey{BUILTIN_RULE_SET, u8"macro_import"},
            .subId = 0,
            .filename = std::make_shared<std::string>("test.biu"),
            .position = {1, 1},
            .subNodes = {},
        };
        stmt.subNodes.emplace_back(std::move(wrapper));
        AST fileRoot{
            .rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"},
            .subId = 0,
            .filename = std::make_shared<std::string>("test.biu"),
            .position = {1, 1},
            .subNodes = {},
        };
        fileRoot.subNodes.emplace_back(std::move(stmt));
        AST moduleRoot{
            .rule = RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"},
            .subId = 0,
            .filename = std::make_shared<std::string>("test.biu"),
            .position = {1, 1},
            .subNodes = {},
        };
        moduleRoot.subNodes.emplace_back(std::move(fileRoot));
        moduleRoot.subNodes.emplace_back(AST{ // 子1：增补空 commonBlock（macro 入口承载）
            .rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"},
            .subId = 0,
            .filename = std::make_shared<std::string>("test.biu"),
            .position = {1, 1},
            .subNodes = {},
        });
        return moduleRoot;
    };
    {
        // 段含非法字符（'-' 不在标识符字符集内）：真实源码下 '-' 拆为 Symbol，
        // qualified_name 不匹配 → 解析期即失败（block parse failed.，覆盖机制）；
        // 此处以 subtype-0 手工构造验证语义层不再校验包名：接受（语义检查仅做文件根
        // block 归属检查，不登记任何内容）。
        CompileContext ctx = makeCtx("pass\n");
        AST root = makeTree({TokenStream::Token{Tokenizer::TokenType::Word, IdentifierTokenId, {1, 14}, u8"bad-name"}});
        CHECK_NOTHROW(ctx.runTransforms(root));
        REQUIRE(root.subNodes.size() == 2); // 语义检查不改树结构（moduleRoot 恒 2 子节点）
    }
    {
        // 段为关键字 import：真实源码不可达——import 为 subtype-1 关键字，qualified_name
        // 只消费 subtype-0，解析期即失败（block parse failed.，覆盖机制）；此处以 subtype-0
        // 手工构造验证语义层不再校验关键字：接受（不登记）。
        CompileContext ctx = makeCtx("pass\n");
        AST root = makeTree({
            TokenStream::Token{Tokenizer::TokenType::Word, IdentifierTokenId, {1, 14}, u8"lib"},
            TokenStream::Token{Tokenizer::TokenType::Word, IdentifierTokenId, {1, 18}, u8"import"},
        });
        CHECK_NOTHROW(ctx.runTransforms(root));
        REQUIRE(root.subNodes.size() == 2); // 语义检查不改树结构（moduleRoot 恒 2 子节点）
    }
}

TEST_CASE("Compile.SemanticCheckRootPlacement", "[Compile]")
{
    // oracle: docs/compile.md §5 —— macro 语句必须位于文件根 block 下（直接 parent 为
    // 文件根 block 且祖父 rule 为 builtin/moduleRoot）。当前文法无子块，真实源码不可达
    // 该路径；手工构造嵌套树验证：root(commonBlock) → innerBlock(commonBlock) →
    // macro_import 语句（空 subNodes）——祖父 rule 为 commonBlock 而非 moduleRoot
    // （且祖父 parent 为 nullptr），语义检查抛「macro 语句必须在文件根 block 下」。
    CompileContext ctx = makeCtx("pass\n");
    AST root{
        .rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"},
        .subId = 0,
        .filename = std::make_shared<std::string>("test.biu"),
        .position = {1, 1},
        .subNodes = {},
    };
    AST inner{
        .rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"},
        .subId = 0,
        .filename = std::make_shared<std::string>("test.biu"),
        .position = {1, 1},
        .subNodes = {},
    };
    AST stmt{
        .rule = RuleKey{BUILTIN_RULE_SET, u8"macro_import"},
        .subId = 0,
        .filename = std::make_shared<std::string>("test.biu"),
        .position = {1, 1},
        .subNodes = {},
    };
    inner.subNodes.emplace_back(std::move(stmt));
    root.subNodes.emplace_back(std::move(inner));

    CHECK_THROWS_WITH(ctx.runTransforms(root), Catch::Matchers::ContainsSubstring("根 block"));
}

TEST_CASE("Compile.TransformTableMacroRules", "[Compile]")
{
    // oracle: docs/compile.md §5 —— 构造时在 transforms 表注册四条内置 macro 语句规则
    //（builtin/macro_block、macro_block_add、macro_stmt、macro_import），各自仅设置
    // 语义检查阶段回调（其余四阶段未设置）。
    CompileContext ctx = makeCtx("pass\n");
    REQUIRE(ctx.transforms.size() == 4);
    std::set<std::u8string> names;
    for (const auto &tr : ctx.transforms)
    {
        REQUIRE(std::get<0>(tr.rule) == u8"builtin");
        names.insert(std::get<1>(tr.rule));
        REQUIRE(tr.semanticCheck.has_value());
        REQUIRE(!tr.blockCategory.has_value());
        REQUIRE(!tr.varRegister.has_value());
        REQUIRE(!tr.varAnalysis.has_value());
        REQUIRE(!tr.syntaxConvert.has_value());
    }
    REQUIRE(names == std::set<std::u8string>{
                         u8"macro_block", u8"macro_block_add", u8"macro_stmt", u8"macro_import"});
}

TEST_CASE("Compile.TransformPipelineDispatchesStages", "[Compile]")
{
    // oracle: docs/compile.md §5 —— runTransforms 按阶段顺序先序遍历 AST，逐节点按
    // RuleKey 分发到 transforms 表注册的规则回调；手动注册的非内置规则同样被驱动。
    CompileContext ctx = makeCtx("pass\n");
    int hits = 0;
    ctx.transforms.push_back(TransformRule{
        RuleKey{BUILTIN_RULE_SET, u8"pass"},
        std::nullopt,
        std::nullopt,
        [&](CompileContext &, AST &) { ++hits; }, // varRegister 阶段回调
        std::nullopt,
        std::nullopt,
    });
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    ctx.runTransforms(*ast);
    REQUIRE(hits == 1);
}

TEST_CASE("Compile.TransformPipelineSyntaxConvertReverseOrder", "[Compile]")
{
    // oracle: docs/compile.md §5 —— SyntaxConvert 为规则驱动：按规则注册逆序逐条
    // 对整棵树后序递归转换（convertNode：AST 子节点先转换、结果 splice 进父节点、
    // 非 AST 子节点（token）原样保留；仅对规则匹配的节点（ast.rule == transformer.rule）
    // 调用 syntaxConvert 回调，不匹配节点直接恒等返回；根转换结果必须恰为 1 个节点，
    // 否则抛 wrong rule.）。先注册的语法不会使用后注册的语法规则。
    CompileContext ctx = makeCtx("pass\npass\n");
    std::vector<std::string> log;
    // 注册顺序：pass 先、moduleRoot 后 → 应用顺序应相反（moduleRoot 先）。
    ctx.transforms.push_back(TransformRule{
        RuleKey{BUILTIN_RULE_SET, u8"pass"},
        std::nullopt, std::nullopt, std::nullopt, std::nullopt,
        // convertNode 按 rule 分发：本回调仅对 rule == pass 的节点（两个 pass 语句）调用，
        // 无需自过滤；返回替换节点向量（恒等：原样放回）。
        [&](CompileContext &, AST &ast) {
            log.push_back("pass-rule");
            return std::vector<AST>{std::move(ast)};
        },
    });
    ctx.transforms.push_back(TransformRule{
        RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"},
        std::nullopt, std::nullopt, std::nullopt, std::nullopt,
        // 本回调仅对 rule == moduleRoot 的节点（parseTopLevel 返回的根）调用。
        [&](CompileContext &, AST &ast) {
            log.push_back("block-rule");
            return std::vector<AST>{std::move(ast)};
        },
    });
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    auto converted = ctx.runTransforms(*ast);
    // 逆序应用：moduleRoot 规则先于 pass 规则；pass 规则命中两个 pass 语句。
    REQUIRE(log == std::vector<std::string>{"block-rule", "pass-rule", "pass-rule"});
    // token 保留：每个 pass 语句的 subNodes 仍恰含 1 个 pass Token（非 AST 子节点原样保留）；
    // 转换不改树结构——moduleRoot 恒 2 子节点（文件根 block + 增补空 block），
    // 两个 pass 语句挂在文件根 block 下。
    REQUIRE(converted.subNodes.size() == 2);
    const auto &fileRoot = std::get<AST>(converted.subNodes[0]);
    REQUIRE(fileRoot.subNodes.size() == 2);
    for (const auto &sub : fileRoot.subNodes)
    {
        const auto &passStmt = std::get<AST>(sub);
        REQUIRE(passStmt.subNodes.size() == 1);
        REQUIRE(std::holds_alternative<TokenStream::Token>(passStmt.subNodes[0]));
    }
    const auto &macroEntryBlock = std::get<AST>(converted.subNodes[1]);
    REQUIRE(macroEntryBlock.subNodes.empty());
}

TEST_CASE("Compile.TransformPipelineSyntaxConvertReplaceAndError", "[Compile]")
{
    // oracle: docs/compile.md §5 —— convertNode 后序递归：AST 子节点转换结果 splice
    // 进父节点（可替换/增殖）；非 AST 子节点（token）原样保留；根转换结果必须恰为
    // 1 个节点，否则抛 wrong rule.。
    CompileContext ctx = makeCtx("pass\npass\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());

    SECTION("子节点转换结果 splice 进父节点（token 保留）")
    {
        // pass 规则：对每个 pass 节点返回 2 份拷贝 → 两个 pass 语句各翻倍，文件根
        // block 的 subNodes 变为 4 个（AST 可拷贝：shared_ptr 文件名等）；每个拷贝仍
        // 携带原 token（非 AST 子节点原样保留）。moduleRoot 恒 2 子节点（文件根 block
        // + 增补空 block），翻倍发生在文件根 block 内部。
        ctx.transforms.push_back(TransformRule{
            RuleKey{BUILTIN_RULE_SET, u8"pass"},
            std::nullopt, std::nullopt, std::nullopt, std::nullopt,
            [](CompileContext &, AST &ast) { return std::vector<AST>{ast, ast}; },
        });
        auto converted = ctx.runTransforms(*ast);
        REQUIRE(converted.subNodes.size() == 2);
        const auto &fileRoot = std::get<AST>(converted.subNodes[0]);
        REQUIRE(fileRoot.subNodes.size() == 4);
        for (const auto &sub : fileRoot.subNodes)
        {
            const auto &passStmt = std::get<AST>(sub);
            REQUIRE(passStmt.subNodes.size() == 1);
            REQUIRE(std::holds_alternative<TokenStream::Token>(passStmt.subNodes[0]));
        }
        const auto &macroEntryBlock = std::get<AST>(converted.subNodes[1]);
        REQUIRE(macroEntryBlock.subNodes.empty());
    }

    SECTION("错误路径：根转换结果不为 1 个节点")
    {
        // moduleRoot 规则：对根（rule == moduleRoot）返回空向量 → 转换结果为空
        // （≠ 1 个节点）→ runTransforms 抛 wrong rule.。
        ctx.transforms.push_back(TransformRule{
            RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"},
            std::nullopt, std::nullopt, std::nullopt, std::nullopt,
            [](CompileContext &, AST &) { return std::vector<AST>{}; },
        });
        CHECK_THROWS_WITH(ctx.runTransforms(*ast),
                          Catch::Matchers::ContainsSubstring("wrong rule."));
    }
}
