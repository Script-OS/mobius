// 单元测试：编译器 CLI 接口（biuc::cli，程序名 `biu`）
//
// 测试基准（oracle）：
//   docs/cli.md
//     §2    pkg init <name>（name 校验、package.yaml 创建、已存在不覆盖）
//     §3    build <module> [-o <file>]（入口 module 解析：.biu 文件 / 目录带实现）
//     §4    退出码与错误格式（0 成功 / 1 错误；错误输出 `biu: <原因>`）
//
// 约定：
//   - 每个用例使用 RAII 临时目录（TempDir，析构递归删除），互不污染。
//   - 全部经 biuc::cli::runArgs(args, cwd) 调用（args 不含程序名，cwd 显式传入，
//     不修改全局进程当前目录）。
//   - 不测试 --help / --version：argparse 默认 exit_on_default_arguments=true，
//     二者会 std::exit(0) 终止测试进程（docs/cli.md §1 注明）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）。

#include <catch2/catch_all.hpp>
#include "temp_dir_util.hpp"  // 并行安全的临时目录命名（pid + 序号，见 CMakeLists.txt 的 CMAKE_CTEST_ARGUMENTS）

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../src/biuc/cli.hpp"

namespace
{

    // RAII 临时目录：**进程 + 序号唯一**（ctest 并行安全——每个用例是独立进程，故名字带
    // pid，见 test/temp_dir_util.hpp），析构递归删除
    struct TempDir
    {
        std::filesystem::path path;

        TempDir()
        {
            path = biuc::uniqueTempDir("biuc_cli_test");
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

    // 读文件全文
    std::string readFile(const std::filesystem::path &file)
    {
        std::ifstream in(file);
        REQUIRE(in.good());
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

} // namespace

TEST_CASE("Cli.PkgInitCreatesYaml", "[cli]")
{
    TempDir dir;
    int rc = biuc::cli::runArgs({"pkg", "init", "vec"}, dir.path);
    CHECK(rc == 0);
    auto yaml = dir.path / "package.yaml";
    REQUIRE(std::filesystem::is_regular_file(yaml));
    CHECK(readFile(yaml) == "name: vec\n");
}

TEST_CASE("Cli.PkgInitAcceptsNonIdentifierName", "[cli]")
{
    // docs/cli.md §2 —— pkg init 不校验 name：'bad-name' 原样写入 package.yaml；
    // 非法名的失败由消费层 resolve 期覆盖（ModuleResolver 段校验，module.md §1）。
    TempDir dir;
    int rc = biuc::cli::runArgs({"pkg", "init", "bad-name"}, dir.path);
    CHECK(rc == 0);
    auto yaml = dir.path / "package.yaml";
    REQUIRE(std::filesystem::is_regular_file(yaml));
    CHECK(readFile(yaml) == "name: bad-name\n");
}

TEST_CASE("Cli.PkgInitAcceptsKeywordName", "[cli]")
{
    // docs/cli.md §2 —— pkg init 不校验 name：关键字 'pass' 原样写入 package.yaml；
    // 关键字名作模块/包名的失败由消费层 resolve 期覆盖（module.md §1/§6）。
    TempDir dir;
    int rc = biuc::cli::runArgs({"pkg", "init", "pass"}, dir.path);
    CHECK(rc == 0);
    auto yaml = dir.path / "package.yaml";
    REQUIRE(std::filesystem::is_regular_file(yaml));
    CHECK(readFile(yaml) == "name: pass\n");
}

TEST_CASE("Cli.PkgInitExisting", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "package.yaml", "name: old\n");
    int rc = biuc::cli::runArgs({"pkg", "init", "vec"}, dir.path);
    CHECK(rc == 1);
    CHECK(readFile(dir.path / "package.yaml") == "name: old\n"); // 不覆盖
}

TEST_CASE("Cli.PkgInitMissingName", "[cli]")
{
    TempDir dir;
    int rc = biuc::cli::runArgs({"pkg", "init"}, dir.path);
    CHECK(rc == 1);
    CHECK(!std::filesystem::exists(dir.path / "package.yaml"));
}

TEST_CASE("Cli.PkgMissingSubcommand", "[cli]")
{
    TempDir dir;
    int rc = biuc::cli::runArgs({"pkg"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildFileModule", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "demo.biu"}, dir.path);
    CHECK(rc == 0);
}

TEST_CASE("Cli.BuildDirModule", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "lib/vec/vec.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "lib/vec"}, dir.path);
    CHECK(rc == 0);
}

TEST_CASE("Cli.BuildDirWithoutImpl", "[cli]")
{
    TempDir dir;
    std::filesystem::create_directories(dir.path / "lib/empty");
    int rc = biuc::cli::runArgs({"build", "lib/empty"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildMissingFile", "[cli]")
{
    TempDir dir;
    int rc = biuc::cli::runArgs({"build", "nope.biu"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildNonBiuFile", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "readme.txt", "hello\n");
    int rc = biuc::cli::runArgs({"build", "readme.txt"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildParseError", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "bad.biu", "@\n"); // @ 不在符号表，tokenizer 必错
    int rc = biuc::cli::runArgs({"build", "bad.biu"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildWithOutput", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "demo.biu", "-o", "out.bin"}, dir.path);
    CHECK(rc == 0);
}

TEST_CASE("Cli.BuildMissingModule", "[cli]")
{
    TempDir dir;
    int rc = biuc::cli::runArgs({"build"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.NoSubcommand", "[cli]")
{
    TempDir dir;
    int rc = biuc::cli::runArgs({}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.UnknownSubcommand", "[cli]")
{
    TempDir dir;
    int rc = biuc::cli::runArgs({"frobnicate"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildWithMacroImport", "[cli]")
{
    // macro-import（编译器注释 #biu:macro，compile.md §6.4）：包名 lib.vec 合法，
    // 但 resolve 失败（无此包）→ 静默跳过 → 0
    TempDir dir;
    writeFile(dir.path / "imp.biu", "#biu:macro lib.vec\npass\n");
    int rc = biuc::cli::runArgs({"build", "imp.biu"}, dir.path);
    CHECK(rc == 0);
}

TEST_CASE("Cli.BuildMacroImportInvalidPackage", "[cli]")
{
    // macro-import 模块名含非法段（bad-name 的 '-' 不是标识符字符）→ 编译器注释
    // 格式错误（编译错误）→ 1
    TempDir dir;
    writeFile(dir.path / "imp.biu", "#biu:macro bad-name\npass\n");
    int rc = biuc::cli::runArgs({"build", "imp.biu"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildWithPackage", "[cli]")
{
    // docs/cli.md §3 —— 包内构建：package.yaml 存在 → 包根 = 入口所在目录，
    // parts = [foo]；CompileManager.clean 创建 .biu_cache 缓存目录
    TempDir dir;
    writeFile(dir.path / "package.yaml", "name: pkg\n");
    writeFile(dir.path / "foo.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "foo.biu"}, dir.path);
    CHECK(rc == 0);
    CHECK(std::filesystem::is_directory(dir.path / ".biu_cache"));
}

TEST_CASE("Cli.BuildInvalidEntryName", "[cli]")
{
    // docs/cli.md §3 —— 入口 module 名非法段（my-file 的 '-' 不是标识符段）：
    // ModuleResolver 段校验拒绝 → 入口模块解析失败 → 1
    TempDir dir;
    writeFile(dir.path / "my-file.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "my-file.biu"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildImportCycle", "[cli]")
{
    // docs/cli.md §4 —— macro-import 依赖成环（a -> b -> a，经 #biu:macro 注释）：
    // CompileManager 环检测报错 → 1
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro b\npass\n");
    writeFile(dir.path / "b.biu", "#biu:macro a\npass\n");
    int rc = biuc::cli::runArgs({"build", "a.biu"}, dir.path);
    CHECK(rc == 1);
}

TEST_CASE("Cli.BuildMacroImportResolvable", "[cli]")
{
    // docs/cli.md §3 —— macro-import 可解析（a 经 #biu:macro 导入 b，b 存在）
    // → 依赖先编译，通过 → 0
    TempDir dir;
    writeFile(dir.path / "a.biu", "#biu:macro b\npass\n");
    writeFile(dir.path / "b.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "a.biu"}, dir.path);
    CHECK(rc == 0);
}

TEST_CASE("Cli.PkgInitAcceptsKeywordNameImport", "[cli]")
{
    // docs/cli.md §2 —— pkg init 不校验 name：关键字 'import' 原样写入 package.yaml；
    // 关键字不构成限制——消费层 resolve 期段校验仅 IdentifierRE 全匹配，关键字名与普通名同样可用（module.md §1/§6）。
    TempDir dir;
    int rc = biuc::cli::runArgs({"pkg", "init", "import"}, dir.path);
    CHECK(rc == 0);
    auto yaml = dir.path / "package.yaml";
    REQUIRE(std::filesystem::is_regular_file(yaml));
    CHECK(readFile(yaml) == "name: import\n");
}
