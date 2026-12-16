// 单元测试：生产 JIT 运行后端（src/biuc/jit_backend.cpp）
#include <catch2/catch_all.hpp>
#include "temp_dir_util.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "../src/biuc/compile_manager.hpp"
#include "../src/biuc/jit_backend.hpp"

using biuc::CompileManager;
using biuc::package::ModulePath;
using biuc::package::ModuleResolver;
using biuc::package::Package;

namespace
{
    struct TempDir
    {
        std::filesystem::path path;

        TempDir()
        {
            path = biuc::uniqueTempDir("biuc_jit_test");
            std::filesystem::create_directories(path);
        }

        ~TempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };

    void writeFile(const std::filesystem::path &file, const std::string &content)
    {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out(file);
        REQUIRE(out.good());
        out << content;
    }

    ModulePath fileModule(const std::filesystem::path &dir, const std::u8string &name)
    {
        return ModulePath{Package{dir, "test"}, {name}, dir / (name + u8".biu"), false};
    }

    std::shared_ptr<ModuleResolver> makeResolver(const std::filesystem::path &dir)
    {
        return std::make_shared<ModuleResolver>(dir);
    }

    int compileAndRun(CompileManager &mgr, const ModulePath &entry,
                      const std::vector<std::string> &args = {})
    {
        REQUIRE_NOTHROW(mgr.emit(entry).wait());
        const auto reachable = mgr.collectReachableModules(entry);
        return biuc::runJitModules(reachable.modules, reachable.entryName, args);
    }
} // namespace

TEST_CASE("JitRun.SingleModule", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "let x: Any = 1\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.ImportUserModule", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "b.biu", "from builtin import Int\n");
    writeFile(dir.path / "a.biu", "from b import Int\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.TransitiveImport", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "c.biu", "from builtin import Int\n");
    writeFile(dir.path / "b.biu", "from c import Int\n");
    writeFile(dir.path / "a.biu", "from b import Int\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.ImportInitExecutes", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "b.biu", "raise 1\n");
    writeFile(dir.path / "a.biu", "import b\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 1);
}

TEST_CASE("JitRun.BuiltinImport", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "import builtin\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}

TEST_CASE("JitRun.RuntimeError", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "raise 1\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 1);
}

TEST_CASE("JitRun.MissingModuleSymbol", "[jit-run]")
{
    TempDir dir;
    writeFile(dir.path / "b.biu", "from builtin import Int\n");
    writeFile(dir.path / "a.biu", "from b import Int\npass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    auto a = fileModule(dir.path, u8"a");
    REQUIRE_NOTHROW(mgr.emit(a).wait());
    auto reachable = mgr.collectReachableModules(a);
    REQUIRE(reachable.modules.size() >= 2);
    // 去掉依赖 module 的引擎，模拟导入目标 JIT init 符号无法解析/注册。
    reachable.modules.erase(reachable.modules.begin());
    CHECK_THROWS_AS(biuc::runJitModules(reachable.modules, reachable.entryName, {}), std::runtime_error);
}

TEST_CASE("JitRun.DuplicateImportUsesModuleCache", "[jit-run]")
{
    // B 的 init 在“第二次执行”时会看到 builtin.None 已被改成 builtin.Int，
    // 于是 `1 is builtin.None` 为真并 raise；
    // 入口两次 import B。若模块实例缓存生效，B 的 init 只执行一次，运行成功。
    TempDir dir;
    writeFile(dir.path / "b.biu",
              "import builtin\n"
              "if 1 is builtin.None:\n"
              "    raise 1\n"
              "builtin.None = builtin.Int\n");
    writeFile(dir.path / "a.biu",
              "import b as B1\n"
              "import b as B2\n"
              "pass\n");
    CompileManager mgr(dir.path / ".biu_cache", makeResolver(dir.path));
    mgr.clean();
    CHECK(compileAndRun(mgr, fileModule(dir.path, u8"a")) == 0);
}
