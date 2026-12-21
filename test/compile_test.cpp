// 单元测试：编译上下文与 transform 管线骨架（src/biuc/compile.hpp）
//
// 测试基准（oracle）：
//   docs/compile.md
//     §2    编译上下文（三组件：① 词法读取器 / ② 语法解释环境 / ③ transform 规则表；
//           构造时装配内置环境 = commonBlock（expression-stmt + pass + 宏文法系列，
//           与 compile.hpp CompileContext 构造一致））
//     §3    RuleKey（规则集 + 语法条目；$IR / builtin 规则集常量；$IR 规则集 =
//           module / func / macro_block / macro_block_add / macro_stmt）
//     §4    公开内容（isPublicName 判定、PublicEntry 登记）
//     §5    transform 五阶段（TransformStage 顺序与 TransformRule 骨架；
//           语义检查阶段已独立拆分：CompileContext::semanticCheck 返回 import 列表、
//           runTransforms 驱动其余阶段；内置 macro 注册行为 = transforms 表注册；
//           SyntaxConvert：三条内置 macro 语句 → $IR/macro_* 追加到 macro 入口 block
//           并返回空数组；builtin/commonBlock 转换规则把 moduleRoot 子0/子1 两个顶层
//           commonBlock 包装为 $IR/func；builtin/moduleRoot → $IR/module（最先注册于
//           initMacrosStmt 之前，应用逆序最后执行，收齐追加））
//   docs/grammar/parser.md（§5 StmtRule / §6 BlockRule / §8 顶层装配；§3 linkParents）
//   docs/grammar/tokenizer.md（§3.1 终结符定义：keyword 词表为当前 35 词，含
//     macro/block/import、commonExp 保留字 not/is/and/xor/or/await 与关键字原子
//     Self/self；initCommonExp 见 docs/grammar/exp.md）
//   docs/grammar/macro.md（§2 宏语句文法）
//   docs/compile.md（§6.4 编译器注释：文件开头注释段、#biu:macro 指令、ROOT/LIBS 头、
//     返回 ModulePath 列表、重置 tokenizer；§6.1 语义检查后 import 触发机制）
//
// 所有输入统一带尾随换行（与 tokenizer 测试同一约定）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；std::u8string /
// char8_t 字符串的打印特化见 test/catch2_u8string_maker.hpp。

#include <catch2/catch_all.hpp>
#include "catch2_u8string_maker.hpp"
#include "temp_dir_util.hpp"  // 并行安全的临时目录命名（pid + 序号，见 CMakeLists.txt 的 CMAKE_CTEST_ARGUMENTS）

#include <filesystem>
#include <fstream>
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

    // RAII 临时目录：**进程 + 序号唯一**（ctest 并行安全——每个用例是独立进程，故名字带
    // pid，见 test/temp_dir_util.hpp），析构递归删除（仿 package_test / compile_manager_test）
    struct TempDir
    {
        std::filesystem::path path;

        TempDir()
        {
            path = biuc::uniqueTempDir("biuc_compile_test");
            std::filesystem::create_directories(path);
        }

        ~TempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };

    // 写文件（自动创建父目录）
    void writeFile(const std::filesystem::path &file, const std::string &content)
    {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out(file);
        REQUIRE(out.good());
        out << content;
    }

    // 建 package 目录并写 package.yaml（仅 name 字段）
    void writePackage(const std::filesystem::path &dir, const std::string &name)
    {
        writeFile(dir / "package.yaml", "name: " + name + "\n");
    }

    // 编译器注释用例环境（docs/compile.md §6.4 / docs/module.md §5）：
    // 临时目录下建包根 app（package.yaml）与 ModuleResolver（libraryPath = libs）；
    // current = app 包根 module。ROOT 头解析 app 内文件，LIBS 头解析 libs 下 package。
    struct CommentEnv
    {
        TempDir tmp;
        std::filesystem::path appDir;
        package::Package app;
        package::ModuleResolver resolver;

        CommentEnv()
            : appDir(tmp.path / "app"),
              app{appDir, "app"},
              resolver(tmp.path / "libs")
        {
            writePackage(appDir, "app");
        }

        // 建 libs 下的 package（LIBS 头解析用）：files = {相对路径, 内容}
        void addLib(const std::string &name, const std::vector<std::pair<std::string, std::string>> &files)
        {
            auto dir = tmp.path / "libs" / name;
            writePackage(dir, name);
            for (const auto &[rel, content] : files)
                writeFile(dir / rel, content);
        }

        // 当前 module = app 包根 module（空 parts；sourceFile/isDir 为查询侧值，解析器忽略并覆盖）
        package::ModulePath current() const
        {
            return package::ModulePath{app, {}};
        }
    };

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

TEST_CASE("Compile.KeywordSetExact", "[Compile]")
{
    // 当前完整装配必须产生与语言参考一致的 35 个保留关键字。
    // 该断言故意使用精确集合：新增/删除关键字而不同步测试时会立即失败。
    CompileContext ctx = makeCtx("");
    REQUIRE(ctx.keywords != nullptr);
    const std::set<std::u8string> expected{
        u8"and", u8"as", u8"await", u8"block", u8"break", u8"class", u8"const",
        u8"continue", u8"def", u8"elif", u8"else", u8"enum", u8"except", u8"finally",
        u8"for", u8"from", u8"if", u8"import", u8"in", u8"interface", u8"is",
        u8"let", u8"macro", u8"mixin", u8"not", u8"or", u8"pass", u8"raise",
        u8"ref", u8"return", u8"self", u8"Self", u8"try", u8"while", u8"xor",
    };
    CHECK(ctx.keywords->size() == expected.size());
    CHECK(*ctx.keywords == expected);
}

TEST_CASE("Compile.InMemorySourceConstructor", "[Compile]")
{
    // 内存源码路径与磁盘路径共用同一套 Tokenizer/解析/语义检查，仅输入流不同。
    CompileContext ctx("memory.biu", "pass\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    CHECK_NOTHROW(ctx.semanticCheck(*ast));

    CompileContext bad("memory.biu", "@\n");
    REQUIRE_THROWS_WITH(bad.parseTopLevel(), Catch::Matchers::ContainsSubstring("memory.biu:1:1"));

    CompileContext sem("memory.biu", "return\n");
    auto semAst = sem.parseTopLevel();
    REQUIRE(semAst.has_value());
    REQUIRE_THROWS_WITH(sem.semanticCheck(*semAst),
                        Catch::Matchers::ContainsSubstring("return 语句只能出现在 def 函数体内"));

    CommentEnv env;
    writeFile(env.appDir / "vec.biu", "pass\n");
    CompileContext comments("memory.biu", "#biu:macro ROOT.vec\npass\n");
    auto targets = comments.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].parts == std::vector<std::u8string>{u8"vec"});
}

TEST_CASE("Compile.SyntaxEnvironmentTopLevel", "[Compile]")
{
    // oracle: docs/compile.md §2 —— 语法解释环境（②）与顶层解析；
    // 构造后 blocks/expressions 各含 1 项（commonBlock / commonExp）、
    // transforms 初始含 14 条规则（moduleRoot / commonBlock / 三条 macro / pass /
    // expression-stmt / 四条 import / 两条变量定义 / 一条赋值语句）、
    // publics 初始为空；
    // parseTopLevel() 对 "pass\n" 产出 moduleRoot 包装树：子0 = 文件根 block
    //（commonBlock，唯一子节点为 pass 语句 AST（{builtin, pass}，subId 0））、
    // 子1 = 增补的空 commonBlock 节点（承载 biu_module$macro 入口，见 §6.2）。
    CompileContext ctx = makeCtx("pass\n");

    REQUIRE(ctx.blocks.size() == 4); // commonBlock + enumBlock（docs/grammar/enum.md §1）+ interfaceBlock（docs/grammar/interface.md §1）
    REQUIRE(ctx.expressions.size() == 1);
    REQUIRE(ctx.transforms.size() == 34); // builtin/moduleRoot + builtin/commonBlock + 3 条内置 macro + builtin/pass + builtin/expression-stmt + 4 条 import 规则 + 2 条变量定义规则（let / const）+ 1 条赋值语句规则 + 3 条条件控制语句规则（if / elif / else）+ 6 条循环/块区域规则（while / for / block / label / break / continue）+ 1 条函数定义规则（defStmt）+ 1 条返回语句规则（returnStmt）+ 1 条 enum 定义规则（enumStmt）+ 1 条 interface 定义规则（interfaceStmt）+ 1 条装饰器规则（decoratorStmt）+ 1 条类定义规则（classStmt）+ 1 条 mixin 规则（mixinStmt）+ 4 条异常规则（raise / try / except / finally）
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
    // 前 26 条为构造时注册的规则（builtin/moduleRoot + builtin/commonBlock 转换规则
    // + 三条内置 macro 语句规则 + builtin/pass + builtin/expression-stmt + 四条 import
    // 语句规则 + 两条变量定义语句规则 let / const + 一条赋值语句规则 assignStmt
    // + 三条条件控制语句规则 ifStmt / elifStmt / elseStmt
    // + 六条循环/块区域规则 whileStmt / forStmt / blockStmt / labelStmt / breakStmt / continueStmt
    // + 一条函数定义规则 defStmt + 一条返回语句规则 returnStmt
    // + 一条 enum 定义规则 enumStmt + 一条 interface 定义规则 interfaceStmt），
    // 第 28 条为手动追加的 pass 规则；按规则键查找 pass 条目（不依赖下标）。
    REQUIRE(ctx.transforms.size() == 35);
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
    // oracle: docs/compile.md §5 / parser.md §3 —— 语义检查阶段独立拆分：semanticCheck
    // 先 linkParents 在最终树上建立 parent 链：根（moduleRoot）parent == nullptr；
    // 子0 文件根 block 与子1 增补空 block 的 parent == 根；文件根 block 下的语句
    // parent == 文件根 block；包装节点 parent == 语句。语义检查不改树结构。
    CompileContext ctx = makeCtx("macro block demo\nmacro stmt dbgStmt None Keyword(\"debugger\")\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    REQUIRE(ast->subNodes.size() == 2);

    auto imports = ctx.semanticCheck(*ast);
    REQUIRE(imports.empty()); // 无 import 语句规则注册 → import 列表为空
    ctx.runTransforms(*ast);  // 其余节点驱动阶段 + 语法转换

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
    // oracle: docs/compile.md §5 / macro.md §2 —— 所有 macro 语句的语义检查回调
    //（注册于 transforms 表，initMacrosStmt；由独立拆分的 semanticCheck 阶段驱动）
    // 仅校验文件根 block 归属（直接 parent 为文件根 block、祖父 rule 为 builtin/moduleRoot），
    // 不再登记任何内容——macro 注册操作编译进模块的 macro 入口函数，运行期经
    // 宏入口 args 的 biu_native（指向编译器上下文）访问（runtime/layout.md §6.2）。
    // 此处验证合法 macro 语句通过语义检查（不抛错）、不改树结构，parent 链正常建立。
    CompileContext ctx = makeCtx("macro block demo\nmacro stmt dbgStmt None Keyword(\"debugger\")\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    REQUIRE(ast->subNodes.size() == 2); // moduleRoot：文件根 block + 增补空 block

    CHECK_NOTHROW(ctx.semanticCheck(*ast)); // 语义检查阶段独立驱动
    CHECK_NOTHROW(ctx.runTransforms(*ast)); // 其余阶段正常

    // 语义检查不改树结构（各语句仍挂文件根 block 下，parent 链由 linkParents 建立）。
    REQUIRE(ast->subNodes.size() == 2);
    const auto &fileRoot = std::get<AST>(ast->subNodes[0]);
    REQUIRE(fileRoot.subNodes.size() == 2);
    for (const auto &sub : fileRoot.subNodes)
    {
        const auto &stmt = std::get<AST>(sub);
        CHECK(stmt.parent == &fileRoot);
    }
}

TEST_CASE("Compile.TransformTableMacroRules", "[Compile]")
{
    // oracle: docs/compile.md §3/§5 —— 构造时在 transforms 表注册 14 条规则：
    // builtin/moduleRoot 转换规则（仅 SyntaxConvert 回调，把根 rule 改为 $IR/module；
    // 最先注册 → SyntaxConvert 应用逆序最后执行）、builtin/commonBlock 转换规则
    //（**BlockCategory + SyntaxConvert** 两个回调：前者把连续同号分组语句打包成子 block，
    // 后者把 moduleRoot 子0/子1 两个顶层 commonBlock 包装为 $IR/func；注册于
    // initMacrosStmt 之前，docs/compile.md §5.3）、三条内置 macro 语句规则
    //（builtin/macro_block、macro_block_add、macro_stmt，各设语义检查回调 +
    // SyntaxConvert 回调——SyntaxConvert 把语句转换为 $IR/macro_* 追加到 macro
    // 入口 block 并返回空数组）、builtin/pass 转换规则（→ $IR/pass）、builtin/expression-stmt
    // 转换规则（→ $IR/exp，仅 SyntaxConvert，docs/grammar/exp.md §9）与四条 import 语句
    // 规则（builtin/import*，语义检查 + 变量名注册 + SyntaxConvert → $IR/import）与
    // 两条变量定义语句规则（builtin/letStmt、builtin/constStmt，语义检查 + 当前控制流级词法
    // 作用域查重 + SyntaxConvert → $IR/var_def，docs/grammar/var.md §3）与一条赋值语句规则
    //（builtin/assignStmt，语义检查 + SyntaxConvert → $IR/assign，docs/grammar/assign.md §2）
    // 与三条条件控制语句规则（builtin/ifStmt、elifStmt、elseStmt，语义检查 + SyntaxConvert
    // → $IR/if_branch，docs/grammar/if.md §2）
    // 与一条函数定义语句规则（builtin/defStmt，语义检查 + 变量名注册（const）+ SyntaxConvert
    // → $IR/def，docs/grammar/def.md §3）。
    CompileContext ctx = makeCtx("pass\n");
    REQUIRE(ctx.transforms.size() == 34);
    std::set<std::u8string> macroNames;
    std::set<std::u8string> importNames;
    std::set<std::u8string> varRuleNames;
    bool expressionStmtSeen = false;
    bool assignSeen = false;
    std::set<std::u8string> controlRuleNames;
    std::set<std::u8string> loopRuleNames;
    std::set<std::u8string> defRuleNames;
    std::set<std::u8string> returnRuleNames;
    std::set<std::u8string> enumRuleNames;
    std::set<std::u8string> interfaceRuleNames;
    std::set<std::u8string> decoratorRuleNames;
    std::set<std::u8string> classRuleNames;
    std::set<std::u8string> mixinRuleNames;
    const TransformRule *moduleRootRule = nullptr;
    const TransformRule *commonBlockRule = nullptr;
    for (const auto &tr : ctx.transforms)
    {
        REQUIRE(std::get<0>(tr.rule) == u8"builtin");
        if (std::get<1>(tr.rule) == u8"moduleRoot")
        {
            moduleRootRule = &tr;
            continue;
        }
        if (std::get<1>(tr.rule) == u8"commonBlock")
        {
            commonBlockRule = &tr;
            continue;
        }
        const std::u8string &name = std::get<1>(tr.rule);
        if (name == u8"pass")
        {
            // builtin/pass → $IR/pass：仅 SyntaxConvert 回调
            REQUIRE(!tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"expression-stmt")
        {
            // builtin/expression-stmt → $IR/exp（表达式语句，仅语句层）：
            // 同样只有 SyntaxConvert 回调（docs/grammar/exp.md §9）
            expressionStmtSeen = true;
            REQUIRE(!tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name.starts_with(u8"import"))
        {
            // import 语句：语义检查 + 变量名注册 + SyntaxConvert（无 block-category / 变量分析）
            importNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"letStmt" || name == u8"constStmt")
        {
            // 变量定义语句：语义检查 + 变量名注册（控制流级词法作用域查重）+ SyntaxConvert
            //（→ $IR/var_def；无 block-category / 变量分析，docs/grammar/var.md §3）
            varRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"assignStmt")
        {
            // 赋值语句：语义检查 + SyntaxConvert（→ $IR/assign）；**不设**变量名注册
            //（赋值不引入新名字）、无 block-category / 变量分析（docs/grammar/assign.md §2）
            REQUIRE(!assignSeen);
            assignSeen = true;
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"ifStmt" || name == u8"elifStmt" || name == u8"elseStmt")
        {
            // 条件控制语句：语义检查 + SyntaxConvert（→ $IR/if_branch）；**不设**
            // block-category（分组由 commonBlock 规则统一做）、无变量名注册 / 变量分析
            //（docs/grammar/if.md §2）
            controlRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"whileStmt" || name == u8"forStmt" || name == u8"blockStmt" ||
            name == u8"labelStmt" || name == u8"breakStmt" || name == u8"continueStmt")
        {
            // 循环 / 块区域语句：语义检查 + SyntaxConvert（→ $IR/loop_* / break / continue）；
            // **不设** block-category（分组由 commonBlock 规则统一做）、无变量名注册 / 变量分析
            //（docs/grammar/loop.md §2）
            loopRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"defStmt")
        {
            // 函数定义语句：语义检查 + 变量名注册（函数名是 **const** 变量，与 let / const
            // 共用同块 + 模块根 scope 查重）+ SyntaxConvert（→ $IR/def）；**不设**
            // block-category（分组由 commonBlock 规则统一做）、无变量分析
            //（docs/grammar/def.md §3）
            defRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"returnStmt")
        {
            // 返回语句：语义检查（结构 + 只允许在 def 函数体内）+ SyntaxConvert（→ $IR/return）；
            // **不设** block-category（category = 0 由语句规则自身携带，分组阶段只读属性）、
            // 无变量名注册 / 无变量分析（docs/grammar/return.md §3）
            returnRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"enumStmt")
        {
            // enum 定义语句：语义检查（结构 + 枚举项唯一 + 名字唯一）+ 变量名注册（枚举名是
            // **const** 变量，与 let / const / def 共用同块 + 模块根 scope 查重）+
            // SyntaxConvert（→ $IR/enum）；**不设** block-category（分组由 commonBlock 规则
            // 统一做）、无变量分析（docs/grammar/enum.md §3）
            enumRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"interfaceStmt")
        {
            // interface 定义语句：语义检查（结构 + 成员名唯一 + 名字唯一）+ 变量名注册
            // （接口名是 **const** 变量）+ SyntaxConvert（→ $IR/interface）；**不设**
            // block-category、无变量分析（docs/grammar/interface.md §3）
            interfaceRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"decoratorStmt")
        {
            // 装饰器语句：语义检查（结构：`@` token + 一个表达式）+ SyntaxConvert
            // （→ $IR/decorator）；**不设** block-category（分组由 commonBlock 规则统一做）、
            // 无变量名注册 / 变量分析（装饰器不引入名字，docs/grammar/decorator.md §1）
            decoratorRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"classStmt")
        {
            // 类定义语句：语义检查（结构 + mixin 位置 + 成员/类名唯一）+ 变量名注册
            // （类名是 **const** 变量）+ SyntaxConvert（→ $IR/class）；**不设**
            // block-category、无变量分析（docs/grammar/class.md §1/§2）
            classRuleNames.insert(name);
            REQUIRE(tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        if (name == u8"mixinStmt")
        {
            // mixin 语句：只有 SyntaxConvert（→ $IR/class_mixin）——语义检查挂在 classStmt 上
            //（mixin 的位置与实参形状是**类体**的约束，docs/grammar/class.md §2）
            mixinRuleNames.insert(name);
            REQUIRE(!tr.semanticCheck.has_value());
            REQUIRE(!tr.blockCategory.has_value());
            REQUIRE(!tr.varRegister.has_value());
            REQUIRE(!tr.varAnalysis.has_value());
            REQUIRE(tr.syntaxConvert.has_value());
            continue;
        }
        macroNames.insert(std::get<1>(tr.rule));
        REQUIRE(tr.semanticCheck.has_value());
        REQUIRE(!tr.blockCategory.has_value());
        REQUIRE(!tr.varRegister.has_value());
        REQUIRE(!tr.varAnalysis.has_value());
        REQUIRE(tr.syntaxConvert.has_value());
    }
    REQUIRE(macroNames == std::set<std::u8string>{
                             u8"macro_block", u8"macro_block_add", u8"macro_stmt",
                             u8"raiseStmt", u8"tryStmt", u8"exceptStmt", u8"finallyStmt"});
    REQUIRE(importNames == std::set<std::u8string>{
                               u8"importMod", u8"importModAlias",
                               u8"importVar", u8"importVarAlias"});
    REQUIRE(varRuleNames == std::set<std::u8string>{u8"letStmt", u8"constStmt"});
    REQUIRE(controlRuleNames == std::set<std::u8string>{u8"ifStmt", u8"elifStmt", u8"elseStmt"});
    REQUIRE(loopRuleNames == std::set<std::u8string>{u8"whileStmt", u8"forStmt", u8"blockStmt",
                                                      u8"labelStmt", u8"breakStmt", u8"continueStmt"});
    REQUIRE(defRuleNames == std::set<std::u8string>{u8"defStmt"});
    REQUIRE(returnRuleNames == std::set<std::u8string>{u8"returnStmt"});
    REQUIRE(enumRuleNames == std::set<std::u8string>{u8"enumStmt"});
    REQUIRE(interfaceRuleNames == std::set<std::u8string>{u8"interfaceStmt"});
    REQUIRE(decoratorRuleNames == std::set<std::u8string>{u8"decoratorStmt"});
    REQUIRE(classRuleNames == std::set<std::u8string>{u8"classStmt"});
    REQUIRE(mixinRuleNames == std::set<std::u8string>{u8"mixinStmt"});
    REQUIRE(expressionStmtSeen); // builtin/expression-stmt → $IR/exp 已注册
    REQUIRE(assignSeen);         // builtin/assignStmt → $IR/assign 已注册
    REQUIRE(moduleRootRule != nullptr);
    REQUIRE(!moduleRootRule->semanticCheck.has_value());
    REQUIRE(!moduleRootRule->blockCategory.has_value());
    REQUIRE(!moduleRootRule->varRegister.has_value());
    REQUIRE(!moduleRootRule->varAnalysis.has_value());
    REQUIRE(moduleRootRule->syntaxConvert.has_value());
    // moduleRoot 规则最先注册（transforms[0]）→ SyntaxConvert 应用逆序最后执行
    REQUIRE(std::get<1>(ctx.transforms[0].rule) == u8"moduleRoot");
    REQUIRE(commonBlockRule != nullptr);
    REQUIRE(!commonBlockRule->semanticCheck.has_value());
    // commonBlock 带 **BlockCategory** 回调（连续同号分组语句打包成子 block，见
    // docs/compile.md §5.3）+ SyntaxConvert（包装为 $IR/func）
    REQUIRE(commonBlockRule->blockCategory.has_value());
    REQUIRE(!commonBlockRule->varRegister.has_value());
    REQUIRE(!commonBlockRule->varAnalysis.has_value());
    REQUIRE(commonBlockRule->syntaxConvert.has_value());
}

TEST_CASE("Compile.TransformPipelineDispatchesStages", "[Compile]")
{
    // oracle: docs/compile.md §5 —— runTransforms 按阶段顺序先序遍历 AST，逐节点按
    // RuleKey 分发到 transforms 表注册的规则回调；手动注册的非内置规则同样被驱动。
    // 用自定义规则键（内置规则已占据 builtin/pass 等键；runNodeDriven 每个节点只命中原表
    // 首个匹配规则，故自定义规则须用未被内置规则占用的键）。
    CompileContext ctx = makeCtx("");
    int hits = 0;
    ctx.transforms.push_back(TransformRule{
        RuleKey{BUILTIN_RULE_SET, u8"custom_stmt"},
        std::nullopt,
        std::nullopt,
        [&](CompileContext &, AST &) { ++hits; }, // varRegister 阶段回调
        std::nullopt,
        std::nullopt,
    });
    AST ast;
    ast.rule = RuleKey{BUILTIN_RULE_SET, u8"custom_stmt"};
    ast.filename = std::make_shared<std::string>("test.biu");
    ctx.runTransforms(ast);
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
    // 逆序应用：手动 moduleRoot 规则先于手动 pass 规则，构造时的内置 commonBlock
    // 规则次之（把两个顶层 commonBlock 包装为 $IR/func）、内置 moduleRoot 转换规则
    // 最后执行（改根 rule 为 $IR/module）；pass 规则命中两个 pass 语句。
    REQUIRE(log == std::vector<std::string>{"block-rule", "pass-rule", "pass-rule"});
    // token 保留：每个 pass 语句的 subNodes 仍恰含 1 个 pass Token（非 AST 子节点原样保留）；
    // 最终树 = $IR/module：子0 = $IR/func（subId 0，init 入口）承载文件根 block
    //（含两个 pass 语句）、子1 = $IR/func（subId 1，macro 入口）承载增补空 block。
    REQUIRE(converted.rule == RuleKey{IR_RULE_SET, u8"module"});
    REQUIRE(converted.subNodes.size() == 2);
    const auto &initFunc = std::get<AST>(converted.subNodes[0]);
    REQUIRE(initFunc.rule == RuleKey{IR_RULE_SET, u8"func"});
    REQUIRE(initFunc.subId == 0);
    REQUIRE(initFunc.subNodes.size() == 1);
    const auto &fileRoot = std::get<AST>(initFunc.subNodes[0]);
    REQUIRE(fileRoot.rule == RuleKey{BUILTIN_RULE_SET, u8"commonBlock"});
    REQUIRE(fileRoot.subNodes.size() == 2);
    for (const auto &sub : fileRoot.subNodes)
    {
        const auto &passStmt = std::get<AST>(sub);
        REQUIRE(passStmt.subNodes.size() == 1);
        REQUIRE(std::holds_alternative<TokenStream::Token>(passStmt.subNodes[0]));
    }
    const auto &macroFunc = std::get<AST>(converted.subNodes[1]);
    REQUIRE(macroFunc.rule == RuleKey{IR_RULE_SET, u8"func"});
    REQUIRE(macroFunc.subId == 1);
    REQUIRE(macroFunc.subNodes.size() == 1);
    const auto &macroEntryBlock = std::get<AST>(macroFunc.subNodes[0]);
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
        // 携带原 token（非 AST 子节点原样保留）。随后构造时的内置 commonBlock 转换
        // 规则把文件根 block 包装进 init 入口 $IR/func，内置 moduleRoot 转换规则把
        // 根 rule 改为 $IR/module：翻倍后的文件根 block 承载于 init 入口 $IR/func 内。
        ctx.transforms.push_back(TransformRule{
            RuleKey{BUILTIN_RULE_SET, u8"pass"},
            std::nullopt, std::nullopt, std::nullopt, std::nullopt,
            [](CompileContext &, AST &ast) { return std::vector<AST>{ast, ast}; },
        });
        auto converted = ctx.runTransforms(*ast);
        REQUIRE(converted.rule == RuleKey{IR_RULE_SET, u8"module"});
        REQUIRE(converted.subNodes.size() == 2);
        const auto &initFunc = std::get<AST>(converted.subNodes[0]);
        REQUIRE(initFunc.rule == RuleKey{IR_RULE_SET, u8"func"});
        REQUIRE(initFunc.subId == 0);
        REQUIRE(initFunc.subNodes.size() == 1);
        const auto &fileRoot = std::get<AST>(initFunc.subNodes[0]);
        REQUIRE(fileRoot.rule == RuleKey{BUILTIN_RULE_SET, u8"commonBlock"});
        REQUIRE(fileRoot.subNodes.size() == 4);
        for (const auto &sub : fileRoot.subNodes)
        {
            const auto &passStmt = std::get<AST>(sub);
            REQUIRE(passStmt.subNodes.size() == 1);
            REQUIRE(std::holds_alternative<TokenStream::Token>(passStmt.subNodes[0]));
        }
        const auto &macroFunc = std::get<AST>(converted.subNodes[1]);
        REQUIRE(macroFunc.rule == RuleKey{IR_RULE_SET, u8"func"});
        REQUIRE(macroFunc.subId == 1);
        REQUIRE(std::get<AST>(macroFunc.subNodes[0]).subNodes.empty());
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

// oracle: docs/compile.md §3/§5 —— $IR 规则集：builtin/commonBlock 转换规则把
// moduleRoot 子0/子1 两个顶层 commonBlock 包装为两个 $IR/func（subId 0 =
// biu_module$init$ 入口、subId 1 = biu_module$macro$ 入口），builtin/moduleRoot
// 转换规则（最先注册、应用逆序最后执行）把根 rule 改为 $IR/module；三条内置 macro
// 语句在 SyntaxConvert 阶段转换为 $IR/macro_* 节点追加到 moduleRoot 子1（macro
// 入口 block）并返回空数组（stmt 从 init 入口 block 移除 = init 阶段无操作）。
TEST_CASE("Compile.IRRuleSetModuleTransform", "[Compile]")
{
    // 源码：macro block / macro stmt 两条宏语句 + 一条 pass 语句。
    // runTransforms 后：
    // - 根 = $IR/module，恰 2 个子节点（$IR/func）；
    // - 子0（subId 0，init 入口）承载文件根 block：宏语句已移除，仅剩 pass 语句；
    // - 子1（subId 1，macro 入口）承载增补 block：含 2 个 $IR/macro_* 节点，
    //   顺序与源码一致（macro_block 先、macro_stmt 后），token 树原样保留。
    CompileContext ctx = makeCtx("macro block demo\nmacro stmt dbgStmt None Keyword(\"debugger\")\npass\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());

    auto converted = ctx.runTransforms(*ast);

    REQUIRE(converted.rule == RuleKey{IR_RULE_SET, u8"module"});
    REQUIRE(converted.subId == 0);
    REQUIRE(converted.subNodes.size() == 2);

    // 子0：$IR/func（init 入口），承载文件根 block
    const auto &initFunc = std::get<AST>(converted.subNodes[0]);
    REQUIRE(initFunc.rule == RuleKey{IR_RULE_SET, u8"func"});
    REQUIRE(initFunc.subId == 0);
    REQUIRE(initFunc.subNodes.size() == 1);
    const auto &initBlock = std::get<AST>(initFunc.subNodes[0]);
    REQUIRE(initBlock.rule == RuleKey{BUILTIN_RULE_SET, u8"commonBlock"});
    REQUIRE(initBlock.subNodes.size() == 1); // 宏语句已从 init 入口移除
    const auto &passStmt = std::get<AST>(initBlock.subNodes[0]);
    REQUIRE(passStmt.rule == RuleKey{IR_RULE_SET, u8"pass"}); // builtin/pass → $IR/pass

    // 子1：$IR/func（macro 入口），block 含追加的 $IR/macro_* 节点（顺序与源码一致）
    const auto &macroFunc = std::get<AST>(converted.subNodes[1]);
    REQUIRE(macroFunc.rule == RuleKey{IR_RULE_SET, u8"func"});
    REQUIRE(macroFunc.subId == 1);
    REQUIRE(macroFunc.subNodes.size() == 1);
    const auto &macroBlock = std::get<AST>(macroFunc.subNodes[0]);
    REQUIRE(macroBlock.rule == RuleKey{BUILTIN_RULE_SET, u8"commonBlock"});
    REQUIRE(macroBlock.subNodes.size() == 2);
    const auto &irBlock = std::get<AST>(macroBlock.subNodes[0]);
    REQUIRE(irBlock.rule == RuleKey{IR_RULE_SET, u8"macro_block"});
    REQUIRE(irBlock.subId == 0);
    REQUIRE(irBlock.subNodes.size() == 1); // 根 SeqNode 包装的 token 树原样保留
    REQUIRE(std::holds_alternative<AST>(irBlock.subNodes[0]));
    const auto &irStmt = std::get<AST>(macroBlock.subNodes[1]);
    REQUIRE(irStmt.rule == RuleKey{IR_RULE_SET, u8"macro_stmt"});
    REQUIRE(irStmt.subId == 0);
    REQUIRE(irStmt.subNodes.size() == 1);
    REQUIRE(std::holds_alternative<AST>(irStmt.subNodes[0]));
}

TEST_CASE("Compile.ExpressionStmtToIrExp", "[Compile]")
{
    // oracle: docs/compile.md §3 / docs/grammar/exp.md §9 —— builtin/expression-stmt
    // → $IR/exp：仅**语句层**（直接挂 commonBlock 下）替换，表达式内部同规则节点
    // 原样保留（subId 仍为 CommonExpId，运算符身份由此传给代码生成）。
    CompileContext ctx = makeCtx("1 + 2\npass\n");
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    ctx.semanticCheck(*ast);
    auto converted = ctx.runTransforms(*ast);
    REQUIRE(converted.rule == RuleKey{IR_RULE_SET, u8"module"});
    REQUIRE(converted.subNodes.size() == 2);
    const auto &initFunc = std::get<AST>(converted.subNodes[0]);
    REQUIRE(initFunc.rule == RuleKey{IR_RULE_SET, u8"func"});
    const auto &initBlock = std::get<AST>(initFunc.subNodes[0]);
    REQUIRE(initBlock.subNodes.size() == 2); // $IR/exp + $IR/pass（源码顺序）

    const auto &expStmt = std::get<AST>(initBlock.subNodes[0]);
    REQUIRE(expStmt.rule == RuleKey{IR_RULE_SET, u8"exp"});
    REQUIRE(expStmt.subId == 0);
    REQUIRE(expStmt.subNodes.size() == 1); // subNodes[0] = 表达式子树（未拆 $IR）
    const auto &expression = std::get<AST>(expStmt.subNodes[0]);
    CHECK(expression.rule == RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"});
    CHECK(expression.subId == static_cast<size_t>(CommonExpId::Add)); // 运算符身份保留
    REQUIRE(expression.subNodes.size() == 2);                          // 左、右操作数
    CHECK(std::get<AST>(expression.subNodes[0]).subId == static_cast<size_t>(CommonExpId::Int));
    CHECK(std::get<AST>(expression.subNodes[1]).subId == static_cast<size_t>(CommonExpId::Int));

    CHECK(std::get<AST>(initBlock.subNodes[1]).rule == RuleKey{IR_RULE_SET, u8"pass"});
}

// oracle: docs/compile.md §6.4 / docs/module.md §1 —— 编译器注释：文件开头
//「空行 / #! 行 / #biu: 行」构成的注释段；段结束 = EOF / 非 EOL token（普通代码行）/
// 其它 '#' 注释行；#biu:macro <qualified_name> 为宏引入指令，支持 ROOT/LIBS 头
//（首段恰为 ROOT / LIBS → 对应 Prefix，其余段为解析名；无头 → UNKNOWN）；
// 返回已解析目标的 ModulePath 列表（解析失败静默跳过）；解析完成后 tokenizer
// 重置到文件开始。段校验仅 IdentifierRE 全匹配（关键字不再受限）。
TEST_CASE("Compile.CompilerCommentsMacroDirective", "[Compile]")
{
    // 前导空行被 tokenizer 跳过（无 token）；#biu:macro ROOT.vec 整行作为单个 EOL
    // token（data = 注释原文）。解析返回已解析目标的 ModulePath 列表（1 项：app 包、
    // parts={vec}、vec.biu 文件形态），且 reset(0) 后 parseTopLevel 可继续使用
    //（普通代码行 pass 正常解析）。
    CommentEnv env;
    writeFile(env.appDir / "vec.biu", "pass\n");
    CompileContext ctx = makeCtx("\n\n#biu:macro ROOT.vec\npass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].package.path == env.appDir);
    CHECK(targets[0].package.name == "app");
    CHECK(targets[0].parts == std::vector<std::u8string>{u8"vec"});
    CHECK(targets[0].sourceFile == env.appDir / "vec.biu");
    CHECK(targets[0].isDir == false);

    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    REQUIRE(ast->subNodes.size() == 2);
    const auto &fileRoot = std::get<AST>(ast->subNodes[0]);
    REQUIRE(fileRoot.subNodes.size() == 1); // 单个 pass 语句
}

TEST_CASE("Compile.CompilerCommentsShebangIgnored", "[Compile]")
{
    // #! 行为兼容性内容：被忽略（无实际语义），其后 #biu:macro 指令仍生效。
    CommentEnv env;
    writeFile(env.appDir / "vec.biu", "pass\n");
    CompileContext ctx = makeCtx("#!/usr/bin/env biu\n#biu:macro ROOT.vec\npass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].parts == std::vector<std::u8string>{u8"vec"});
}

TEST_CASE("Compile.CompilerCommentsMultipleDirectives", "[Compile]")
{
    // 多条 #biu:macro 指令依序收集；空行穿插不中断注释段。
    CommentEnv env;
    writeFile(env.appDir / "a.biu", "pass\n");
    writeFile(env.appDir / "b.biu", "pass\n");
    CompileContext ctx = makeCtx("#biu:macro ROOT.a\n\n#biu:macro ROOT.b\npass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.size() == 2);
    CHECK(targets[0].parts == std::vector<std::u8string>{u8"a"});
    CHECK(targets[1].parts == std::vector<std::u8string>{u8"b"});
}

TEST_CASE("Compile.CompilerCommentsPlainCommentEndsSection", "[Compile]")
{
    // 普通 '#' 注释行不符合段规则（仅 空行/#!/#biu: 属于段）→ 注释段结束：
    // 其后行不再被当作编译器注释消费，但正常解析仍天然忽略注释行。
    CommentEnv env;
    writeFile(env.appDir / "a.biu", "pass\n");
    writeFile(env.appDir / "b.biu", "pass\n");
    CompileContext ctx = makeCtx("#biu:macro ROOT.a\n# plain comment\n#biu:macro ROOT.b\npass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].parts == std::vector<std::u8string>{u8"a"});

    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    const auto &fileRoot = std::get<AST>(ast->subNodes[0]);
    REQUIRE(fileRoot.subNodes.size() == 1); // 仅 pass；两个注释行均被忽略
}

TEST_CASE("Compile.CompilerCommentsNoComments", "[Compile]")
{
    // 无编译器注释：首个 token 即普通代码行 → 段立即结束，返回空。
    CommentEnv env;
    CompileContext ctx = makeCtx("pass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.empty());
}

TEST_CASE("Compile.CompilerCommentsInvalidName", "[Compile]")
{
    // 模块名段不是有效标识符（连字符）→ 编译错误（rc 1 语义）。
    CommentEnv env;
    CompileContext ctx = makeCtx("#biu:macro bad-name\npass\n");
    REQUIRE_THROWS_WITH(ctx.parseCompilerComments(env.current(), env.resolver),
                        Catch::Matchers::ContainsSubstring("编译器注释格式错误：模块名段不是有效标识符"));
}

TEST_CASE("Compile.CompilerCommentsKeywordSegmentIsValidIdentifier", "[Compile]")
{
    // 关键字不再是模块名段的拒绝条件（ModuleResolver 已移除关键字列表，module.md §1）：
    // #biu:macro pass 中 pass 为合法标识符段，仅因无此 module 而解析失败 → 静默跳过
    //（返回空列表，不抛错）。
    CommentEnv env;
    CompileContext ctx = makeCtx("#biu:macro pass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.empty());

    // 关键字名 module 存在（app 下 pass.biu）→ 可正常解析
    CommentEnv env2;
    writeFile(env2.appDir / "pass.biu", "pass\n");
    CompileContext ctx2 = makeCtx("#biu:macro ROOT.pass\n");
    auto targets2 = ctx2.parseCompilerComments(env2.current(), env2.resolver);
    REQUIRE(targets2.size() == 1);
    CHECK(targets2[0].parts == std::vector<std::u8string>{u8"pass"});
}

TEST_CASE("Compile.CompilerCommentsUnknownDirective", "[Compile]")
{
    // #biu: 指令命令字非 macro → 编译错误（当前仅支持 #biu:macro）。
    CommentEnv env;
    CompileContext ctx = makeCtx("#biu:foo lib.vec\n");
    REQUIRE_THROWS_WITH(ctx.parseCompilerComments(env.current(), env.resolver),
                        Catch::Matchers::ContainsSubstring("编译器注释格式错误：未知指令"));
}

TEST_CASE("Compile.CompilerCommentsTrailingContent", "[Compile]")
{
    // 模块名后存在多余内容 → 编译错误。
    CommentEnv env;
    CompileContext ctx = makeCtx("#biu:macro lib.vec extra\n");
    REQUIRE_THROWS_WITH(ctx.parseCompilerComments(env.current(), env.resolver),
                        Catch::Matchers::ContainsSubstring("编译器注释格式错误：模块名后存在多余内容"));
}

TEST_CASE("Compile.CompilerCommentsRootHead", "[Compile]")
{
    // ROOT 头（docs/module.md §1/§5.2）：#biu:macro ROOT 裸头（空 parts）= 当前
    // package 根 module（isDir、sourceFile=nullopt）；#biu:macro ROOT.a = 相对包根的
    // 兄弟 module（文件形态）。
    CommentEnv env;
    writeFile(env.appDir / "a.biu", "pass\n");
    CompileContext ctx = makeCtx("#biu:macro ROOT\n#biu:macro ROOT.a\npass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.size() == 2);
    CHECK(targets[0].package.path == env.appDir);
    CHECK(targets[0].package.name == "app");
    CHECK(targets[0].parts.empty());
    CHECK(targets[0].sourceFile == std::nullopt);
    CHECK(targets[0].isDir == true); // 包根 module（package.yaml 已确认存在）
    CHECK(targets[1].parts == std::vector<std::u8string>{u8"a"});
    CHECK(targets[1].sourceFile == env.appDir / "a.biu");
    CHECK(targets[1].isDir == false);
}

TEST_CASE("Compile.CompilerCommentsLibsHead", "[Compile]")
{
    // LIBS 头（docs/module.md §1/§5.2）：#biu:macro LIBS.lib.vec = 依赖库 lib 包下
    // vec module（parts[0] = package 名，按 package.yaml 的 name 匹配）；
    // LIBS 裸头（空 parts）→ resolveModule nullopt → 静默跳过。
    CommentEnv env;
    env.addLib("lib", {{"vec.biu", "pass\n"}});
    CompileContext ctx = makeCtx("#biu:macro LIBS.lib.vec\n#biu:macro LIBS\npass\n");
    auto targets = ctx.parseCompilerComments(env.current(), env.resolver);
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].package.name == "lib");
    CHECK(targets[0].parts == std::vector<std::u8string>{u8"vec"});
    CHECK(targets[0].sourceFile == env.tmp.path / "libs" / "lib" / "vec.biu");
    CHECK(targets[0].isDir == false);
}

TEST_CASE("Compile.SemanticCheckReturnsImportList", "[Compile]")
{
    // oracle: docs/compile.md §5/§6.1 —— 语义检查阶段独立拆分：semanticCheck 返回
    // import 列表（规则回调签名 void(CompileContext&, AST&)，把目标登记进 ctx.imports，
    // semanticCheck 汇总返回）。本用例以自定义规则验证机制本身——compile() 将对返回的
    // 每个目标 emit + co_await（挂起释放 worker），随后继续 runTransforms。
    // 自定义规则用未被内置规则占用的键（runNodeDriven 每节点只命中原表首个匹配规则）。
    CompileContext ctx = makeCtx("");
    ctx.transforms.push_back(TransformRule{
        RuleKey{BUILTIN_RULE_SET, u8"custom_stmt"},
        [](CompileContext &c, AST &) {
            c.imports.push_back(package::ModulePath{{}, {u8"imported"}}); // 占位目标
        },
        std::nullopt, std::nullopt, std::nullopt, std::nullopt,
    });
    AST ast;
    ast.rule = RuleKey{BUILTIN_RULE_SET, u8"custom_stmt"};
    ast.filename = std::make_shared<std::string>("test.biu");
    auto imports = ctx.semanticCheck(ast);
    REQUIRE(imports.size() == 1);
    CHECK(imports[0].parts == std::vector<std::u8string>{u8"imported"});
    // 语义检查后 runTransforms 正常进行（不再重复驱动语义检查阶段）
    REQUIRE_NOTHROW(ctx.runTransforms(ast));
    CHECK(ctx.transforms.size() == 35); // 29 条内置规则 + 1 条自定义规则
}


TEST_CASE("Compile.ExceptionGrouping", "[Compile]")
{
    // try + except + finally 属于 category 4 分组；try-only 必须被 tailable 拒绝。
    {
        CompileContext ctx = makeCtx("try:\n    pass\nexcept:\n    pass\nfinally:\n    pass\n");
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_NOTHROW(ctx.runTransforms(*ast));
    }
    {
        CompileContext ctx = makeCtx("try:\n    pass\n");
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_THROWS(ctx.runTransforms(*ast));
    }
    {
        CompileContext ctx = makeCtx("try:\n    pass\nfinally:\n    pass\nexcept:\n    pass\n");
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_THROWS(ctx.runTransforms(*ast));
    }
}
