// 单元测试：构建树/安装布局的 runtime 路径解析（src/biuc/runtime_paths.cpp）
#include <catch2/catch_all.hpp>
#include "temp_dir_util.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "../src/biuc/runtime_paths.hpp"

using biuc::RuntimePathConfig;
using biuc::RuntimePaths;

namespace
{
    void writeFile(const std::filesystem::path &file, const std::string &content = "x")
    {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out(file);
        REQUIRE(out.good());
        out << content;
    }

    struct Layout
    {
        std::filesystem::path root;
        std::filesystem::path buildRoot;
        std::filesystem::path buildInclude;
        std::filesystem::path buildLibrary;
        std::filesystem::path installPrefix;
        std::filesystem::path installIncludeRoot;
        std::filesystem::path installIncludeDir;
        std::filesystem::path installLibraryDir;
    };

    Layout makeLayout(const std::filesystem::path &root)
    {
        Layout layout;
        layout.root = root;
        layout.buildRoot = root / "build";
        layout.buildInclude = root / "src" / "biu_rt";
        layout.buildLibrary = layout.buildRoot;
        layout.installPrefix = root / "install";
        layout.installIncludeRoot = layout.installPrefix / "include";
        layout.installIncludeDir = layout.installIncludeRoot / "mobius";
        layout.installLibraryDir = layout.installPrefix / "lib";
        return layout;
    }

    RuntimePathConfig makeConfig(const Layout &layout)
    {
        return RuntimePathConfig{
            layout.buildRoot,
            layout.buildInclude,
            layout.buildLibrary,
            layout.installPrefix,
            "bin",
            "include",
            "lib",
        };
    }

    void writeBuildRuntime(const Layout &layout)
    {
        writeFile(layout.buildInclude / "startup.h");
        writeFile(layout.buildInclude / "runtime.h");
        writeFile(layout.buildLibrary / "libbiu_rt.so");
    }

    void writeInstalledRuntime(const Layout &layout)
    {
        writeFile(layout.installIncludeDir / "startup.h");
        writeFile(layout.installIncludeDir / "runtime.h");
        writeFile(layout.installLibraryDir / "libbiu_rt.so");
        writeFile(layout.installPrefix / "bin" / "biu");
    }

    std::string errorMessageOf(const std::filesystem::path &executable, const RuntimePathConfig &config)
    {
        try
        {
            (void)biuc::resolveRuntimePaths(executable, config);
        }
        catch (const std::runtime_error &error)
        {
            return error.what();
        }
        FAIL("expected resolveRuntimePaths to fail");
        return {};
    }
} // namespace

TEST_CASE("RuntimePaths.BuildTreeTakesPrecedence", "[runtime-paths]")
{
    biuc::TempDir dir("biuc_runtime_paths");
    const Layout layout = makeLayout(dir.path);
    writeBuildRuntime(layout);
    writeInstalledRuntime(layout);

    const std::filesystem::path executable = layout.buildRoot / "biu";
    writeFile(executable);

    const RuntimePaths paths = biuc::resolveRuntimePaths(executable, makeConfig(layout));
    CHECK(paths.buildTree);
    CHECK(paths.includeDir == layout.buildInclude);
    CHECK(paths.libraryDir == layout.buildLibrary);
}

TEST_CASE("RuntimePaths.InstalledPrefixIsResolved", "[runtime-paths]")
{
    biuc::TempDir dir("biuc_runtime_paths");
    const Layout layout = makeLayout(dir.path);
    writeBuildRuntime(layout);
    writeInstalledRuntime(layout);

    const std::filesystem::path executable = layout.installPrefix / "bin" / "biu";
    const RuntimePaths paths = biuc::resolveRuntimePaths(executable, makeConfig(layout));
    CHECK_FALSE(paths.buildTree);
    CHECK(paths.includeDir == layout.installIncludeDir);
    CHECK(paths.libraryDir == layout.installLibraryDir);
}

TEST_CASE("RuntimePaths.SymlinkedExecutableResolvesInstallLayout", "[runtime-paths]")
{
    biuc::TempDir dir("biuc_runtime_paths");
    const Layout layout = makeLayout(dir.path);
    writeInstalledRuntime(layout);

    const std::filesystem::path link = layout.root / "links" / "biu";
    std::filesystem::create_directories(link.parent_path());
    std::filesystem::create_symlink(layout.installPrefix / "bin" / "biu", link);

    const RuntimePaths paths = biuc::resolveRuntimePaths(link, makeConfig(layout));
    CHECK_FALSE(paths.buildTree);
    CHECK(paths.includeDir == layout.installIncludeDir);
    CHECK(paths.libraryDir == layout.installLibraryDir);
}

TEST_CASE("RuntimePaths.MissingInstalledRuntimeFileIsReported", "[runtime-paths]")
{
    biuc::TempDir dir("biuc_runtime_paths");
    const Layout layout = makeLayout(dir.path);
    writeInstalledRuntime(layout);
    const std::filesystem::path missing = layout.installIncludeDir / "runtime.h";
    std::filesystem::remove(missing);

    const std::string message = errorMessageOf(layout.installPrefix / "bin" / "biu", makeConfig(layout));
    CHECK(message.find(missing.string()) != std::string::npos);
    CHECK(message.find("运行时资源缺失") != std::string::npos);
}

TEST_CASE("RuntimePaths.ExecutableOutsideBindirIsReported", "[runtime-paths]")
{
    biuc::TempDir dir("biuc_runtime_paths");
    const Layout layout = makeLayout(dir.path);
    writeInstalledRuntime(layout);

    const std::filesystem::path executable = layout.root / "elsewhere" / "biu";
    writeFile(executable);
    const std::string message = errorMessageOf(executable, makeConfig(layout));
    CHECK(message.find("无法定位安装前缀") != std::string::npos);
    CHECK(message.find(executable.string()) != std::string::npos);
}
