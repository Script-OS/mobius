// 单元测试：CompileManager 编译管理（biuc::CompileManager）
//
// 测试基准（oracle）：
//   docs/compile.md
//     §6    import / macro-import 依赖处理（环检测、被依赖项传播、等待目标完成；
//           macro-import 经编译器注释 #biu:macro 触发，docs/compile.md §6.4）
//     §8    build 流程（入口解析 → .biu_cache → ModuleResolver → CompileManager
//           clean/emit/link）
//     §9    编译管理状态（结果缓存、任务队列 + 单 worker、协程 compile、emit 返回
//           可等待完成对象（协程内 co_await / 同步调用 .wait()）、错误传播、link 校验）
//
// 约定：
//   - 每个用例使用 RAII 临时目录（TempDir，析构递归删除），互不污染。
//   - resolver 无关键字列表（ModuleResolver 已移除关键字集合；resolveModule 的
//     段校验仅 IdentifierRE，module.md §1/§5）。
//   - CompileManager 随用例作用域析构（stop + join worker）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）。

#include <catch2/catch_all.hpp>
#include "temp_dir_util.hpp"  // 并行安全的临时目录命名（pid + 序号，见 CMakeLists.txt 的 CMAKE_CTEST_ARGUMENTS）

#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>

#include <lsp/json/json.h>

#include "../src/biuc/compile_manager.hpp"

using biuc::CompileManager;
using biuc::package::ModulePath;
using biuc::package::ModuleResolver;
using biuc::package::Package;

namespace
{

    // RAII 临时目录：**进程 + 序号唯一**（ctest 并行安全——每个用例是独立进程，故名字带
    // pid，见 test/temp_dir_util.hpp），析构递归删除
    struct TempDir
    {
        std::filesystem::path path;

        TempDir()
        {
            path = biuc::uniqueTempDir("biuc_cm_test");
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

    std::string readFile(const std::filesystem::path &file)
    {
        std::ifstream in(file);
        REQUIRE(in.good());
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    std::filesystem::path overlayKey(const std::filesystem::path &file)
    {
        return std::filesystem::weakly_canonical(file);
    }

    // 文件形态 module：<dir>/<name>.biu
    ModulePath fileModule(const std::filesystem::path &dir, const std::u8string &name)
    {
        return ModulePath{
            Package{dir, "test"},
            {name},
            dir / (name + u8".biu"),
            false,
        };
    }

    // 新建测试管理器（clean 已调用：缓存目录就绪、记录为空）
    std::shared_ptr<ModuleResolver> makeResolver(const std::filesystem::path &dir)
    {
        return std::make_shared<ModuleResolver>(dir);
    }

} // namespace

TEST_CASE("CompileManager.EmitSuccess", "[CompileManager]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    REQUIRE_NOTHROW(mgr.link(a, dir.path / "out.bin"));
}

TEST_CASE("CompileManager.EmitTwiceCacheHit", "[CompileManager]")
{
    // 结果缓存：同一 module 二次 emit 直接命中（不重新编译）
    TempDir dir;
    writeFile(dir.path / "a.biu", "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    REQUIRE_NOTHROW(mgr.emit(a).wait()); // 缓存命中
    REQUIRE_NOTHROW(mgr.link(a, dir.path / "out.bin"));
}

TEST_CASE("CompileManager.SourceOverlayEntry", "[CompileManager]")
{
    // 入口源码由内存覆盖提供：磁盘内容不可编译，但覆盖内容正常；不修改磁盘文件。
    TempDir dir;
    writeFile(dir.path / "a.biu", "@\n");
    auto overlay = std::make_shared<const CompileManager::SourceOverlay>(
        CompileManager::SourceOverlay{{overlayKey(dir.path / "a.biu"), "pass\n"}});
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path), overlay);
    mgr.clean();

    REQUIRE_NOTHROW(mgr.emit(fileModule(dir.path, u8"a")).wait());
    CHECK(readFile(dir.path / "a.biu") == "@\n");
}

TEST_CASE("CompileManager.SourceOverlayDependency", "[CompileManager]")
{
    // 依赖 module 的覆盖内容优先于磁盘旧内容：a 引入 b，b 磁盘非法但覆盖合法。
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro b\npass\n");
    writeFile(dir.path / "b.biu", "@\n");
    auto overlay = std::make_shared<const CompileManager::SourceOverlay>(
        CompileManager::SourceOverlay{{overlayKey(dir.path / "b.biu"), "pass\n"}});
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path), overlay);
    mgr.clean();

    REQUIRE_NOTHROW(mgr.emit(fileModule(dir.path, u8"a")).wait());
    CHECK(readFile(dir.path / "b.biu") == "@\n");
}

TEST_CASE("CompileManager.EmitParseError", "[CompileManager]")
{
    // 编译失败：parse 错误文本传播（含文件名）
    TempDir dir;
    writeFile(dir.path / "a.biu", "@\n"); // @ 不在符号表，tokenizer 必错
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_THROWS_WITH(mgr.emit(a).wait(), Catch::Matchers::ContainsSubstring("a.biu"));
}

TEST_CASE("CompileManager.EmitMissingSourceFile", "[CompileManager]")
{
    // 无实现文件的 module（如包根 module）→ 报「模块没有源文件」
    TempDir dir;
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    ModulePath rootModule{Package{dir.path, "test"}, {}, std::nullopt, true};
    REQUIRE_THROWS_WITH(mgr.emit(rootModule).wait(), Catch::Matchers::ContainsSubstring("没有源文件"));
}

TEST_CASE("CompileManager.LinkWithoutCompile", "[CompileManager]")
{
    // link 前置校验：未编译 → 报「模块尚未编译」
    TempDir dir;
    writeFile(dir.path / "a.biu", "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_THROWS_WITH(mgr.link(a, dir.path / "out.bin"), Catch::Matchers::ContainsSubstring("尚未编译"));
}

TEST_CASE("CompileManager.CleanThenLink", "[CompileManager]")
{
    // clean 清空结果缓存：编译后的 module 清理后 link 失败
    TempDir dir;
    writeFile(dir.path / "a.biu", "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    mgr.clean();
    REQUIRE_THROWS_WITH(mgr.link(a, dir.path / "out.bin"), Catch::Matchers::ContainsSubstring("尚未编译"));
}

TEST_CASE("CompileManager.Cycle", "[CompileManager]")
{
    // macro-import 成环（编译器注释）：a -> b -> a，报「import 循环依赖」
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro b\npass\n");
    writeFile(dir.path / "b.biu", "#biu:macro a\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_THROWS_WITH(mgr.emit(a).wait(), Catch::Matchers::ContainsSubstring("循环依赖"));
}

TEST_CASE("CompileManager.SelfImport", "[CompileManager]")
{
    // 自 macro-import：a -> a，报「import 循环依赖」
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro a\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_THROWS_WITH(mgr.emit(a).wait(), Catch::Matchers::ContainsSubstring("循环依赖"));
}

TEST_CASE("CompileManager.TargetErrorPropagates", "[CompileManager]")
{
    // 目标编译失败向导入方传播：a 导入 b，b parse 错误 → wait() 报错文本含 b
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro b\npass\n");
    writeFile(dir.path / "b.biu", "@\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_THROWS_WITH(mgr.emit(a).wait(), Catch::Matchers::ContainsSubstring("b.biu"));
}

TEST_CASE("CompileManager.ModuleMembersAreImportable", "[CompileManager]")
{
    // 模块级 let/const/def/class/interface/enum 与 import 绑定都成为公开名，
    // 依赖方可以 from 导入；下划线开头名字继续失败。
    TempDir dir;
    writeFile(dir.path / "a.biu", R"BIU(let value: Any = 1
const limit: Any = 2
def compute() -> Any:
    return value
class Box:
    pass
interface Shape:
    let x: Any
enum Color:
    Red
import builtin
let _hidden: Any = 0
)BIU");
    writeFile(dir.path / "b.biu",
              "from ROOT.a import value, limit, compute, Box, Shape, Color, builtin\n");
    writeFile(dir.path / "c.biu", "from ROOT.a import _hidden\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    auto aResult = mgr.tryResult(a);
    REQUIRE(aResult.has_value());
    std::set<std::u8string> names;
    for (const auto &entry : aResult->publics)
        names.insert(entry.name);
    CHECK(names.count(u8"value") == 1);
    CHECK(names.count(u8"limit") == 1);
    CHECK(names.count(u8"compute") == 1);
    CHECK(names.count(u8"Box") == 1);
    CHECK(names.count(u8"Shape") == 1);
    CHECK(names.count(u8"Color") == 1);
    CHECK(names.count(u8"builtin") == 1);
    CHECK(names.count(u8"_hidden") == 0);

    auto b = fileModule(dir.path, u8"b");
    CHECK_NOTHROW(mgr.emit(b).wait());

    auto c = fileModule(dir.path, u8"c");
    CHECK_THROWS_WITH(mgr.emit(c).wait(), Catch::Matchers::ContainsSubstring("不是公开名"));
}

TEST_CASE("CompileManager.PackageRootPublicImport", "[CompileManager]")
{
    // 有实现的包根提供公开名：依赖方 from LIBS.<package> import 通过，包根/子 module
    // 都作为依赖编译，主模块 MLIR 引用包根 init。
    TempDir dir;
    writeFile(dir.path / "libs/widgets/package.yaml", "name: ui\n");
    writeFile(dir.path / "libs/widgets/ui.biu", "let value: Any = 1\n");
    writeFile(dir.path / "libs/widgets/sub.biu", "let sub_value: Any = 2\n");
    writeFile(dir.path / "main.biu", "from LIBS.ui import value\nimport LIBS.ui.sub\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path / "libs"));
    mgr.clean();

    auto main = fileModule(dir.path, u8"main");
    REQUIRE_NOTHROW(mgr.emit(main).wait());
    auto mainResult = mgr.tryResult(main);
    REQUIRE(mainResult.has_value());
    REQUIRE(mainResult->mlir.has_value());
    CHECK(mainResult->mlir->find("biu_module$init$ui") != std::string::npos);
    bool mainHasValue = false;
    for (const auto &entry : mainResult->publics)
        if (entry.name == u8"value")
            mainHasValue = true;
    CHECK(mainHasValue);

    auto root = ModulePath{Package{dir.path / "libs/widgets", "ui"}, {},
                           dir.path / "libs/widgets/ui.biu", true};
    auto rootResult = mgr.tryResult(root);
    REQUIRE(rootResult.has_value());
    bool rootHasValue = false;
    for (const auto &entry : rootResult->publics)
        if (entry.name == u8"value")
            rootHasValue = true;
    CHECK(rootHasValue);

    auto sub = ModulePath{Package{dir.path / "libs/widgets", "ui"}, {u8"sub"},
                          dir.path / "libs/widgets/sub.biu", false};
    CHECK(mgr.tryResult(sub).has_value());
}

TEST_CASE("CompileManager.MacroImportResolvable", "[CompileManager]")
{
    // macro-import 可解析：a 导入 b → 依赖先编译，两者均 Done，可 link
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro b\npass\n");
    writeFile(dir.path / "b.biu", "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    auto b = fileModule(dir.path, u8"b");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    REQUIRE_NOTHROW(mgr.link(a, dir.path / "out.bin"));
    REQUIRE_NOTHROW(mgr.link(b, dir.path / "out.bin")); // 依赖已编译
}

TEST_CASE("CompileManager.MacroImportRootHead", "[CompileManager]")
{
    // macro-import ROOT 头（module.md §1）：a 以 #biu:macro ROOT.b 引用同包兄弟
    // module b → 依赖先编译，两者均 Done，可 link
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro ROOT.b\npass\n");
    writeFile(dir.path / "b.biu", "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    auto b = fileModule(dir.path, u8"b");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    REQUIRE_NOTHROW(mgr.link(a, dir.path / "out.bin"));
    REQUIRE_NOTHROW(mgr.link(b, dir.path / "out.bin")); // 依赖已编译
}

TEST_CASE("CompileManager.MacroImportUnresolvableSkip", "[CompileManager]")
{
    // macro-import 不可解析：静默跳过（oracle：Cli.BuildWithMacroImport 须 rc 0）
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro nope.zzz\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    REQUIRE_NOTHROW(mgr.link(a, dir.path / "out.bin"));
}

TEST_CASE("CompileManager.EmitReturnsAwaitable", "[CompileManager]")
{
    // emit 拆分：emit 返回可等待完成的对象、立即返回（不等待编译结束）；
    // 编译错误在 .wait()（或协程内 co_await）时抛出。
    TempDir dir;
    writeFile(dir.path / "a.biu", "@\n"); // @ 不在符号表，tokenizer 必错
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    auto done = mgr.emit(a); // 不等待：enqueue 后立即返回
    REQUIRE_THROWS_WITH(done.wait(), Catch::Matchers::ContainsSubstring("a.biu"));
}

TEST_CASE("CompileManager.ReachableModulesDependencyFirst", "[CompileManager]")
{
    // 可达 module 快照：依赖优先、每个 module 只返回一次（菱形依赖 c 被 b 与 a 共同依赖）
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro b\n#biu:macro c\npass\n");
    writeFile(dir.path / "b.biu", "#biu:macro c\npass\n");
    writeFile(dir.path / "c.biu", "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();

    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    const biuc::ReachableModuleSet reachable = mgr.collectReachableModules(a);
    CHECK(reachable.entryName == u8"test.a");
    REQUIRE(reachable.modules.size() == 3);
    CHECK(reachable.modules[0].fullName == u8"test.c");
    CHECK(reachable.modules[1].fullName == u8"test.b");
    CHECK(reachable.modules[2].fullName == u8"test.a");
    for (const auto &module : reachable.modules)
        CHECK_FALSE(module.mlir.empty());
}

TEST_CASE("CompileManager.HighlightTokensOptIn", "[CompileManager]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "let x: Any = 1\n");
    auto a = fileModule(dir.path, u8"a");

    CompileManager off(dir.path / ".biu_cache_off", makeResolver(dir.path));
    off.clean();
    REQUIRE_NOTHROW(off.emit(a).wait());
    const auto offResult = off.tryResult(a);
    REQUIRE(offResult.has_value());
    CHECK(offResult->highlightTokens.empty());

    CompileManager on(dir.path / ".biu_cache_on", makeResolver(dir.path), nullptr,
                      /*collectHighlightTokens=*/true);
    on.clean();
    REQUIRE_NOTHROW(on.emit(a).wait());
    const auto onResult = on.tryResult(a);
    REQUIRE(onResult.has_value());
    CHECK_FALSE(onResult->highlightTokens.empty());
    CHECK(onResult->mlir == offResult->mlir);

    bool hasVariableDecl = false;
    bool hasBuiltinClass = false;
    bool hasLexicalKeyword = false;
    for (const auto &token : onResult->highlightTokens)
    {
        if (token.kind == biuc::HighlightTokenKind::Variable && token.position.row == 1 &&
            token.position.col == 5 && token.length == 1 &&
            (token.modifiers & biuc::HIGHLIGHT_MOD_DECLARATION) != 0)
            hasVariableDecl = true;
        if (token.kind == biuc::HighlightTokenKind::Class && token.position.row == 1 &&
            token.position.col == 8 && token.length == 3 &&
            (token.modifiers & biuc::HIGHLIGHT_MOD_DEFAULT_LIBRARY) != 0)
            hasBuiltinClass = true;
        if (token.kind == biuc::HighlightTokenKind::Keyword && token.position.row == 1 &&
            token.position.col == 1 && token.length == 3)
            hasLexicalKeyword = true;
    }
    CHECK(hasVariableDecl);
    CHECK(hasBuiltinClass);
    CHECK(hasLexicalKeyword);
}

TEST_CASE("CompileManager.DebugInfoOptIn", "[CompileManager]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "let x: Any = 1\n");
    auto a = fileModule(dir.path, u8"a");

    CompileManager off(dir.path / ".biu_cache_off", makeResolver(dir.path));
    off.clean();
    REQUIRE_NOTHROW(off.emit(a).wait());
    const auto offResult = off.tryResult(a);
    REQUIRE(offResult.has_value());
    REQUIRE(offResult->mlir.has_value());
    const std::string &offMlir = *offResult->mlir;
    CHECK(offMlir.find("llvm.di_subprogram") == std::string::npos);
    CHECK(offMlir.find("loc(") == std::string::npos);

    CompileManager on(dir.path / ".biu_cache_on", makeResolver(dir.path), nullptr,
                      /*collectHighlightTokens=*/false, /*emitDebugInfo=*/true);
    on.clean();
    REQUIRE_NOTHROW(on.emit(a).wait());
    const auto onResult = on.tryResult(a);
    REQUIRE(onResult.has_value());
    REQUIRE(onResult->mlir.has_value());
    const std::string &onMlir = *onResult->mlir;
    CHECK(onMlir != offMlir);
    CHECK(onMlir.find("llvm.di_subprogram") != std::string::npos);
    CHECK(onMlir.find("llvm.di_compile_unit") != std::string::npos);
    CHECK(onMlir.find("loc(") != std::string::npos);
    CHECK(onMlir.find("a.biu") != std::string::npos);
}

TEST_CASE("CompileManager.DebugInspectionMetadata", "[CompileManager]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu",
              "#biu:macro b\n"
              "def calc(x: Any) -> Any:\n"
              "    let y: Any = x\n"
              "    if True:\n"
              "        let z: Any = y\n"
              "        return z\n"
              "    return y\n"
              "calc(3)\n");
    writeFile(dir.path / "b.biu",
              "def other(k: Any) -> Any:\n"
              "    let m: Any = k\n"
              "    return m\n");
    auto a = fileModule(dir.path, u8"a");
    auto b = fileModule(dir.path, u8"b");

    CompileManager off(dir.path / ".biu_cache_off", makeResolver(dir.path));
    off.clean();
    REQUIRE_NOTHROW(off.emit(a).wait());
    const auto offResult = off.tryResult(a);
    REQUIRE(offResult.has_value());
    CHECK(offResult->debugMetadata.empty());
    REQUIRE(offResult->mlir.has_value());
    CHECK(offResult->mlir->find("biu_debug_frame_enter") == std::string::npos);

    CompileManager on(dir.path / ".biu_cache_on", makeResolver(dir.path), nullptr,
                      /*collectHighlightTokens=*/false, /*emitDebugInfo=*/true);
    on.clean();
    REQUIRE_NOTHROW(on.emit(a).wait());
    const auto onResult = on.tryResult(a);
    const auto depResult = on.tryResult(b);
    REQUIRE(onResult.has_value());
    REQUIRE(depResult.has_value());
    REQUIRE_FALSE(onResult->debugMetadata.empty());
    REQUIRE_FALSE(depResult->debugMetadata.empty());
    REQUIRE(onResult->mlir.has_value());
    CHECK(onResult->mlir->find("biu_debug_frame_enter") != std::string::npos);

    lsp::json::Value root = lsp::json::parse(onResult->debugMetadata);
    REQUIRE(root.isObject());
    const lsp::json::Value *version = root.object().find("version");
    REQUIRE(version != nullptr);
    CHECK(version->integer() == 1);
    const lsp::json::Value *functions = root.object().find("functions");
    REQUIRE(functions != nullptr);
    REQUIRE(functions->isArray());

    const lsp::json::Value *calc = nullptr;
    for (const auto &function : functions->array())
    {
        if (!function.isObject())
            continue;
        const lsp::json::Value *symbol = function.object().find("symbol");
        if (symbol != nullptr && symbol->isString() &&
            symbol->string() == "biu_def$test.a$calc$0")
        {
            calc = &function;
            break;
        }
    }
    REQUIRE(calc != nullptr);
    const lsp::json::Value *frameVarBaseValue = calc->object().find("frameVarBase");
    const lsp::json::Value *debugClosureSlotValue = calc->object().find("debugClosureSlot");
    const lsp::json::Value *scopes = calc->object().find("scopes");
    REQUIRE(frameVarBaseValue != nullptr);
    REQUIRE(debugClosureSlotValue != nullptr);
    REQUIRE(scopes != nullptr);
    REQUIRE(scopes->isArray());
    const int frameVarBase = frameVarBaseValue->integer();
    const int debugClosureSlot = debugClosureSlotValue->integer();
    CHECK(debugClosureSlot > frameVarBase);

    std::set<int> frameSlots;
    bool hasNestedScope = false;
    for (const auto &scopeValue : scopes->array())
    {
        REQUIRE(scopeValue.isObject());
        const lsp::json::Object &scope = scopeValue.object();
        const lsp::json::Value *parent = scope.find("parent");
        const lsp::json::Value *slots = scope.find("frameSlots");
        REQUIRE(parent != nullptr);
        REQUIRE(slots != nullptr);
        REQUIRE(slots->isArray());
        if (parent->integer() >= 0)
            hasNestedScope = true;
        for (const auto &slot : slots->array())
            frameSlots.insert(slot.integer());
    }
    CHECK(hasNestedScope);
    CHECK(frameSlots.size() == 3); // 参数 x、let y、内层 let z
    REQUIRE(!frameSlots.empty());
    CHECK(debugClosureSlot > *frameSlots.rbegin());

    // 依赖 module 也有自己的 metadata；函数符号可唯一识别。
    CHECK(depResult->debugMetadata.find("biu_def$test.b$other$0") != std::string::npos);
}
