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
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

#include "../src/biuc/cli.hpp"
#include "../src/biuc/entry_resolution.hpp"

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

    // 捕获 runArgs 的 stdout / stderr（check/stdout 与 run 错误模式测试用）。
    struct StdoutResult
    {
        int code = -1;
        std::string output;
        std::string error;
    };

    StdoutResult runArgsCapture(const std::vector<std::string> &args, const std::filesystem::path &cwd)
    {
        std::ostringstream outBuffer;
        FILE *errFile = std::tmpfile();
        REQUIRE(errFile != nullptr);
        std::streambuf *oldOut = std::cout.rdbuf(outBuffer.rdbuf());
        std::fflush(stderr);
        const int savedErrFd = dup(STDERR_FILENO);
        REQUIRE(savedErrFd >= 0);
        REQUIRE(dup2(fileno(errFile), STDERR_FILENO) >= 0);

        int rc = 0;
        try
        {
            rc = biuc::cli::runArgs(args, cwd);
        }
        catch (...)
        {
            std::cout.rdbuf(oldOut);
            std::cerr.flush();
            std::fflush(stderr);
            dup2(savedErrFd, STDERR_FILENO);
            close(savedErrFd);
            fclose(errFile);
            throw;
        }
        std::cout.rdbuf(oldOut);
        std::cerr.flush();
        std::fflush(stderr);
        dup2(savedErrFd, STDERR_FILENO);
        close(savedErrFd);

        std::string error;
        std::fseek(errFile, 0, SEEK_SET);
        char chunk[1024];
        while (true)
        {
            const size_t n = std::fread(chunk, 1, sizeof(chunk), errFile);
            if (n > 0)
                error.append(chunk, n);
            else
                break;
        }
        std::fclose(errFile);
        return StdoutResult{rc, outBuffer.str(), error};
    }

    // 运行已构建程序，返回退出码与 stdout/stderr 输出（测试用）。
    struct RunResult
    {
        int code = -1;
        std::string output;
    };

    RunResult runProgram(const std::filesystem::path &program,
                         const std::vector<std::string> &args = {})
    {
        int pipefd[2];
        REQUIRE(pipe(pipefd) == 0);
        const pid_t pid = fork();
        REQUIRE(pid >= 0);
        if (pid == 0)
        {
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            dup2(pipefd[1], STDERR_FILENO);
            close(pipefd[1]);
            std::string programText = program.string();
            std::vector<char *> argv;
            argv.reserve(args.size() + 2);
            argv.push_back(programText.data());
            for (const auto &arg : args)
                argv.push_back(const_cast<char *>(arg.c_str()));
            argv.push_back(nullptr);
            execv(program.c_str(), argv.data());
            _exit(127);
        }
        close(pipefd[1]);
        std::string output;
        char buffer[1024];
        while (true)
        {
            const ssize_t n = read(pipefd[0], buffer, sizeof(buffer));
            if (n > 0)
                output.append(buffer, static_cast<size_t>(n));
            else if (n == 0)
                break;
            else if (errno != EINTR)
                break;
        }
        close(pipefd[0]);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;
        REQUIRE(WIFEXITED(status));
        return RunResult{WEXITSTATUS(status), output};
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

    // 对构建产物运行 readelf（GNU binutils 随 C 工具链提供）；输出合并 stdout/stderr。
    RunResult runReadElf(const std::filesystem::path &file, const std::vector<std::string> &args)
    {
        std::vector<std::string> allArgs = args;
        allArgs.push_back(file.string());
        return runProgram("/usr/bin/readelf", allArgs);
    }

    // decodedline 行格式为 "<文件名> <行号> <地址> ..."；按文件基名与行号匹配。
    bool hasDecodedLine(const std::string &dump, const std::string &file, int line)
    {
        std::istringstream rows(dump);
        std::string row;
        while (std::getline(rows, row))
        {
            std::istringstream cells(row);
            std::string name;
            int rowLine = 0;
            if (!(cells >> name >> rowLine))
                continue;
            if (name.find(file) != std::string::npos && rowLine == line)
                return true;
        }
        return false;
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
    REQUIRE(std::filesystem::is_regular_file(dir.path / "demo"));
    CHECK(runProgram(dir.path / "demo").code == 0);
}

TEST_CASE("Cli.BuildDirModule", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "lib/vec/vec.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "lib/vec"}, dir.path);
    CHECK(rc == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "vec"));
    CHECK(runProgram(dir.path / "vec").code == 0);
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
    CHECK(!std::filesystem::exists(dir.path / "bad"));
}

TEST_CASE("Cli.BuildWithOutput", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "demo.biu", "-o", "out.bin"}, dir.path);
    CHECK(rc == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "out.bin"));
    CHECK(!std::filesystem::exists(dir.path / "demo"));
    CHECK(runProgram(dir.path / "out.bin").code == 0);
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
    REQUIRE(std::filesystem::is_regular_file(dir.path / "imp"));
    CHECK(runProgram(dir.path / "imp").code == 0);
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
    REQUIRE(std::filesystem::is_regular_file(dir.path / "foo"));
    CHECK(runProgram(dir.path / "foo").code == 0);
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
    REQUIRE(std::filesystem::is_regular_file(dir.path / "a"));
    CHECK(runProgram(dir.path / "a").code == 0);
}

TEST_CASE("Cli.BuildImportDependency", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "package.yaml", "name: pkg\n");
    writeFile(dir.path / "sub.biu", "pass\n");
    writeFile(dir.path / "main.biu", "import ROOT.sub\npass\n");
    int rc = biuc::cli::runArgs({"build", "main.biu"}, dir.path);
    CHECK(rc == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "main"));
    CHECK(runProgram(dir.path / "main").code == 0);
}

TEST_CASE("Cli.BuildFromNoSourceModuleFails", "[cli]")
{
    // 无实现文件的目录 module 没有公开名：from 取变量应在编译期失败，
    // 且失败发生在产物落盘之前（不生成可执行文件）。
    TempDir dir;
    writeFile(dir.path / "package.yaml", "name: pkg\n");
    writeFile(dir.path / "subpkg" / "inner.biu", "pass\n");
    writeFile(dir.path / "main.biu",
              "from ROOT.subpkg import value\n"
              "pass\n");
    const StdoutResult built = runArgsCapture({"build", "main.biu"}, dir.path);
    CHECK(built.code == 1);
    CHECK(built.error.find("import 变量不存在") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(dir.path / "main"));
}

TEST_CASE("Cli.BuildUncaughtException", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "boom.biu", "raise 1\n");
    int rc = biuc::cli::runArgs({"build", "boom.biu"}, dir.path);
    CHECK(rc == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "boom"));
    const RunResult run = runProgram(dir.path / "boom");
    CHECK(run.code == 1);
    CHECK(run.output.find("uncaught") != std::string::npos);
}

TEST_CASE("Cli.BuildStartupPassesRuntimeArgs", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    CHECK(biuc::cli::runArgs({"build", "demo.biu"}, dir.path) == 0);
    const std::string startup = readFile(dir.path / ".biu_cache" / "startup.c");
    CHECK(startup.find("int main(int argc, char **argv)") != std::string::npos);
    CHECK(startup.find("biu_runtime_run_module_with_args") != std::string::npos);
    CHECK(runProgram(dir.path / "demo").code == 0);
    CHECK(runProgram(dir.path / "demo", {"alpha", "--beta"}).code == 0);
}

TEST_CASE("Cli.BuildOutputSameAsSource", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "demo.biu", "-o", "demo.biu"}, dir.path);
    CHECK(rc == 1);
    CHECK(readFile(dir.path / "demo.biu") == "pass\n");
}

TEST_CASE("Cli.BuildOutputDirectoryAndParent", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    std::filesystem::create_directories(dir.path / "demo");
    CHECK(biuc::cli::runArgs({"build", "demo.biu"}, dir.path) == 1);

    TempDir other;
    writeFile(other.path / "demo.biu", "pass\n");
    CHECK(biuc::cli::runArgs({"build", "demo.biu", "-o", "missing/demo"}, other.path) == 1);
    CHECK(!std::filesystem::exists(other.path / "missing"));
}

TEST_CASE("Cli.BuildLinkFailureNoPartialOutput", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    // 目标文件名合法（250 字节），加上链接临时后缀超过 Linux 文件名上限，
    // 使系统链接器在写临时产物时失败；最终输出路径不应出现。
    const std::string tooLongForTemp(250, 'a');
    int rc = biuc::cli::runArgs({"build", "demo.biu", "-o", tooLongForTemp}, dir.path);
    CHECK(rc == 1);
    CHECK(!std::filesystem::exists(dir.path / tooLongForTemp));
    CHECK(readFile(dir.path / "demo.biu") == "pass\n");
}

TEST_CASE("Cli.BuildPackageDirectoryUsesPackageName", "[cli]")
{
    // docs/cli.md §3 —— 入口目录自身是 package：默认输出取 package.yaml 的 name，
    // 而不是目录名；实现文件为 <dir>/<package name>.biu。
    TempDir dir;
    writeFile(dir.path / "pkgdir/package.yaml", "name: mypkg\n");
    writeFile(dir.path / "pkgdir/mypkg.biu", "pass\n");
    int rc = biuc::cli::runArgs({"build", "pkgdir"}, dir.path);
    CHECK(rc == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "mypkg"));
    CHECK(!std::filesystem::exists(dir.path / "pkgdir.biu"));
    CHECK(runProgram(dir.path / "mypkg").code == 0);
    CHECK(readFile(dir.path / "pkgdir/mypkg.biu") == "pass\n");
}

TEST_CASE("Cli.BuildPackageDirectoryInvalidName", "[cli]")
{
    // package.yaml 存在但 name 缺失/不合法 → 构建失败，不生成默认输出。
    TempDir invalid;
    writeFile(invalid.path / "pkgdir/package.yaml", "name: bad-name\n");
    writeFile(invalid.path / "pkgdir/pkgdir.biu", "pass\n");
    CHECK(biuc::cli::runArgs({"build", "pkgdir"}, invalid.path) == 1);
    CHECK(!std::filesystem::exists(invalid.path / "bad-name"));
    CHECK(readFile(invalid.path / "pkgdir/pkgdir.biu") == "pass\n");

    TempDir missing;
    writeFile(missing.path / "pkgdir/package.yaml", "other: value\n");
    writeFile(missing.path / "pkgdir/pkgdir.biu", "pass\n");
    CHECK(biuc::cli::runArgs({"build", "pkgdir"}, missing.path) == 1);
    CHECK(!std::filesystem::exists(missing.path / "pkgdir.biu"));
    CHECK(readFile(missing.path / "pkgdir/pkgdir.biu") == "pass\n");
}

TEST_CASE("Cli.BuildPackageDirectoryMissingImpl", "[cli]")
{
    // package 目录缺少 <dir>/<package name>.biu 时不能作为入口；
    // 目录名同名文件不算包根实现。
    TempDir dir;
    writeFile(dir.path / "pkgdir/package.yaml", "name: mypkg\n");
    writeFile(dir.path / "pkgdir/pkgdir.biu", "pass\n");
    CHECK(biuc::cli::runArgs({"build", "pkgdir"}, dir.path) == 1);
    CHECK(!std::filesystem::exists(dir.path / "mypkg"));
}

TEST_CASE("Cli.BuildPackageRootFileEntry", "[cli]")
{
    // 直接传入包根实现文件也能构建；入口仍规范化为包根 module。
    TempDir dir;
    writeFile(dir.path / "pkgdir/package.yaml", "name: mypkg\n");
    writeFile(dir.path / "pkgdir/mypkg.biu", "pass\n");
    CHECK(biuc::cli::runArgs({"build", "pkgdir/mypkg.biu"}, dir.path) == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "mypkg"));
    CHECK(runProgram(dir.path / "mypkg").code == 0);
}

TEST_CASE("Cli.PackageRootEntryResolution", "[cli]")
{
    // 目录入口、直接文件入口都规范化到包根 module（空 parts）；普通目录仍是
    // <dir>/<dir>.biu 的目录 module。
    TempDir dir;
    writeFile(dir.path / "pkgdir/package.yaml", "name: mypkg\n");
    writeFile(dir.path / "pkgdir/mypkg.biu", "pass\n");
    writeFile(dir.path / "plain/plain.biu", "pass\n");
    auto resolver = std::make_shared<biuc::package::ModuleResolver>(dir.path / "libs");
    std::string err;

    auto dirEntry = biuc::resolveBuildEntry(dir.path / "pkgdir", err);
    REQUIRE(dirEntry.has_value());
    CHECK(dirEntry->isDir);
    CHECK(dirEntry->implPath == dir.path / "pkgdir/mypkg.biu");
    auto dirModule = biuc::resolveEntryModulePath(dir.path / "pkgdir", dirEntry->isDir, resolver, err);
    REQUIRE(dirModule.has_value());
    CHECK(dirModule->package.name == "mypkg");
    CHECK(dirModule->parts.empty());
    CHECK(dirModule->sourceFile == dir.path / "pkgdir/mypkg.biu");
    CHECK(dirModule->isDir);

    auto fileEntry = biuc::resolveBuildEntry(dir.path / "pkgdir/mypkg.biu", err);
    REQUIRE(fileEntry.has_value());
    CHECK_FALSE(fileEntry->isDir);
    auto fileModule = biuc::resolveEntryModulePath(dir.path / "pkgdir/mypkg.biu",
                                                   fileEntry->isDir, resolver, err);
    REQUIRE(fileModule.has_value());
    CHECK(fileModule->package.name == "mypkg");
    CHECK(fileModule->parts.empty());
    CHECK(fileModule->sourceFile == dir.path / "pkgdir/mypkg.biu");
    CHECK(fileModule->isDir);

    auto plainEntry = biuc::resolveBuildEntry(dir.path / "plain", err);
    REQUIRE(plainEntry.has_value());
    CHECK(plainEntry->isDir);
    CHECK(plainEntry->implPath == dir.path / "plain/plain.biu");
    auto plainModule = biuc::resolveEntryModulePath(dir.path / "plain", plainEntry->isDir, resolver, err);
    REQUIRE(plainModule.has_value());
    CHECK(plainModule->parts == std::vector<std::u8string>{u8"plain"});
    CHECK(plainModule->sourceFile == dir.path / "plain/plain.biu");
}

TEST_CASE("Cli.BuildLibOptionDeferred", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");
    CHECK(biuc::cli::runArgs({"build", "demo.biu", "--lib"}, dir.path) == 1);
    CHECK(!std::filesystem::exists(dir.path / "demo"));
}

TEST_CASE("Cli.FmtSingleFileInPlace", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "\nlet x:Any=1\n\n\nif True:\n    pass\n\n");
    StdoutResult run = runArgsCapture({"fmt", "demo.biu"}, dir.path);
    CHECK(run.code == 0);
    CHECK(run.output.empty());
    CHECK(readFile(dir.path / "demo.biu") == "let x: Any = 1\n\nif True:\n    pass\n");
}

TEST_CASE("Cli.FmtCheckAndStdout", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "let x:Any=1\n");
    StdoutResult check = runArgsCapture({"fmt", "demo.biu", "--check"}, dir.path);
    CHECK(check.code == 1);
    CHECK(check.output.find("demo.biu") != std::string::npos);
    CHECK(readFile(dir.path / "demo.biu") == "let x:Any=1\n");

    StdoutResult out = runArgsCapture({"fmt", "demo.biu", "--stdout"}, dir.path);
    CHECK(out.code == 0);
    CHECK(out.output == "let x: Any = 1\n");
    CHECK(readFile(dir.path / "demo.biu") == "let x:Any=1\n");

    writeFile(dir.path / "clean.biu", "let x: Any = 1\n");
    StdoutResult clean = runArgsCapture({"fmt", "clean.biu", "--check"}, dir.path);
    CHECK(clean.code == 0);
    CHECK(clean.output.empty());
    CHECK(readFile(dir.path / "clean.biu") == "let x: Any = 1\n");
}

TEST_CASE("Cli.FmtDirectoryRecursion", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "let x:Any=1\n");
    writeFile(dir.path / "sub/b.biu", "let y:Any=2\n");
    writeFile(dir.path / ".hidden/c.biu", "let z:Any=3\n");
    writeFile(dir.path / ".biu_cache/d.biu", "let w:Any=4\n");
    writeFile(dir.path / "note.txt", "let x:Any=1\n");
    StdoutResult run = runArgsCapture({"fmt", "."}, dir.path);
    CHECK(run.code == 0);
    CHECK(readFile(dir.path / "a.biu") == "let x: Any = 1\n");
    CHECK(readFile(dir.path / "sub/b.biu") == "let y: Any = 2\n");
    CHECK(readFile(dir.path / ".hidden/c.biu") == "let z:Any=3\n");
    CHECK(readFile(dir.path / ".biu_cache/d.biu") == "let w:Any=4\n");
    CHECK(readFile(dir.path / "note.txt") == "let x:Any=1\n");
}

TEST_CASE("Cli.FmtDirectoryPartialFailure", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "good.biu", "let x:Any=1\n");
    writeFile(dir.path / "bad.biu", "@\n");
    StdoutResult run = runArgsCapture({"fmt", "."}, dir.path);
    CHECK(run.code == 1);
    CHECK(readFile(dir.path / "good.biu") == "let x: Any = 1\n");
    CHECK(readFile(dir.path / "bad.biu") == "@\n");
}

TEST_CASE("Cli.FmtModeAndTargetErrors", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "let x:Any=1\n");
    writeFile(dir.path / "note.txt", "let x:Any=1\n");
    CHECK(biuc::cli::runArgs({"fmt", "demo.biu", "--check", "--stdout"}, dir.path) == 1);
    CHECK(biuc::cli::runArgs({"fmt", ".", "--stdout"}, dir.path) == 1);
    CHECK(biuc::cli::runArgs({"fmt", "note.txt"}, dir.path) == 1);
    CHECK(biuc::cli::runArgs({"fmt", "missing.biu"}, dir.path) == 1);
    CHECK(readFile(dir.path / "demo.biu") == "let x:Any=1\n");
}

TEST_CASE("Cli.FmtPreservesPermissionsAndFailure", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "let x:Any=1\n");
    std::filesystem::permissions(dir.path / "demo.biu",
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write |
                                     std::filesystem::perms::group_read,
                                 std::filesystem::perm_options::replace);
    const auto before = std::filesystem::status(dir.path / "demo.biu").permissions();
    CHECK(biuc::cli::runArgs({"fmt", "demo.biu"}, dir.path) == 0);
    CHECK(readFile(dir.path / "demo.biu") == "let x: Any = 1\n");
    CHECK(std::filesystem::status(dir.path / "demo.biu").permissions() == before);

    if (::geteuid() == 0)
    {
        SKIP("需要非 root 权限才能验证只读目录下的写入失败");
    }
    writeFile(dir.path / "locked/demo.biu", "let x:Any=1\n");
    std::filesystem::permissions(dir.path / "locked",
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec,
                                 std::filesystem::perm_options::replace);
    int rc = biuc::cli::runArgs({"fmt", "locked/demo.biu"}, dir.path);
    std::filesystem::permissions(dir.path / "locked", std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
    CHECK(rc == 1);
    CHECK(readFile(dir.path / "locked/demo.biu") == "let x:Any=1\n");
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


TEST_CASE("Cli.RunSingleFile", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "let x: Any = 1\npass\n");
    StdoutResult run = runArgsCapture({"run", "a.biu"}, dir.path);
    CHECK(run.code == 0);
    CHECK(run.output.empty());
    CHECK(run.error.empty());
    CHECK_FALSE(std::filesystem::exists(dir.path / "a"));
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));
    CHECK(readFile(dir.path / "a.biu") == "let x: Any = 1\npass\n");
}

TEST_CASE("Cli.RunDirectoryModule", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "sub/sub.biu", "pass\n");
    StdoutResult run = runArgsCapture({"run", "sub"}, dir.path);
    CHECK(run.code == 0);
    CHECK(run.output.empty());
    CHECK(run.error.empty());
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));
}

TEST_CASE("Cli.RunArgsSplitting", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "pass\n");
    StdoutResult run = runArgsCapture({"run", "a.biu", "--", "--help", "--check", "value", "--"}, dir.path);
    CHECK(run.code == 0);
    CHECK(run.output.empty());
    CHECK(run.error.empty());
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));

    StdoutResult noArgs = runArgsCapture({"run", "a.biu", "--"}, dir.path);
    CHECK(noArgs.code == 0);
    CHECK(noArgs.output.empty());
    CHECK(noArgs.error.empty());
}

TEST_CASE("Cli.RunExtraArgBeforeSeparator", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "pass\n");
    StdoutResult run = runArgsCapture({"run", "a.biu", "extra", "--", "x"}, dir.path);
    CHECK(run.code == 1);
    CHECK(run.error.find("biu:") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));
}

TEST_CASE("Cli.RunCompileAndRuntimeErrors", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "bad.biu", "@\n");
    StdoutResult bad = runArgsCapture({"run", "bad.biu"}, dir.path);
    CHECK(bad.code == 1);
    CHECK(bad.error.find("biu:") != std::string::npos);
    CHECK(bad.error.find("bad.biu") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));

    writeFile(dir.path / "boom.biu", "raise 1\n");
    StdoutResult boom = runArgsCapture({"run", "boom.biu"}, dir.path);
    CHECK(boom.code == 1);
    CHECK(boom.error.find("uncaught") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));
}

TEST_CASE("Cli.RunInvalidTargetsAndOptions", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "a.biu", "pass\n");
    CHECK(runArgsCapture({"run", "missing.biu"}, dir.path).code == 1);
    CHECK(runArgsCapture({"run", "a.biu", "-o", "out"}, dir.path).code == 1);
    CHECK(runArgsCapture({"run", "a.biu", "--check"}, dir.path).code == 1);
    CHECK(runArgsCapture({"run"}, dir.path).code == 1);
    CHECK_FALSE(std::filesystem::exists(dir.path / "out"));
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));
}

TEST_CASE("Cli.RunImportDependency", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "package.yaml", "name: pkg\n");
    writeFile(dir.path / "b.biu", "from builtin import Int\n");
    writeFile(dir.path / "a.biu", "from b import Int\npass\n");
    StdoutResult run = runArgsCapture({"run", "a.biu"}, dir.path);
    CHECK(run.code == 0);
    CHECK(run.output.empty());
    CHECK(run.error.empty());
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));
}


TEST_CASE("Cli.LateModuleBindingNativeAndJit", "[cli]")
{
    TempDir dir;

    // 成功路径：函数在模块 let 之前定义，初始化后调用应可读到后置绑定。
    writeFile(dir.path / "late.biu",
              "def f() -> Any:\n"
              "    return a\n"
              "let a: Any = 42\n"
              "let x: Any = f()\n"
              "pass\n");
    const StdoutResult jit = runArgsCapture({"run", "late.biu"}, dir.path);
    CHECK(jit.code == 0);
    CHECK(jit.output.empty());
    CHECK(jit.error.empty());
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));

    const StdoutResult built = runArgsCapture({"build", "late.biu", "-o", "late"}, dir.path);
    CHECK(built.code == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "late"));
    const RunResult native = runProgram(dir.path / "late");
    CHECK(native.code == 0);
    CHECK(native.output.empty());

    // 初始化前读取路径：预分配空槽必须仍报运行期错误，build 与 run 结果一致。
    writeFile(dir.path / "late_error.biu",
              "def f() -> Any:\n"
              "    return a\n"
              "f()\n"
              "let a: Any = 42\n");
    const StdoutResult jitError = runArgsCapture({"run", "late_error.biu"}, dir.path);
    CHECK(jitError.code == 1);
    CHECK(jitError.error.find("uncaught") != std::string::npos);

    const StdoutResult builtError =
        runArgsCapture({"build", "late_error.biu", "-o", "late_error"}, dir.path);
    CHECK(builtError.code == 0);
    REQUIRE(std::filesystem::is_regular_file(dir.path / "late_error"));
    const RunResult nativeError = runProgram(dir.path / "late_error");
    CHECK(nativeError.code == 1);
    CHECK(nativeError.output.find("uncaught") != std::string::npos);

    // 后置 import 绑定：函数早于用户模块 import 创建，初始化后调用应返回该绑定。
    // 使用不含 builtin import 的用户模块，聚焦模块 closure 稳定性。
    TempDir importDir;
    writeFile(importDir.path / "package.yaml", "name: latepkg\n");
    writeFile(importDir.path / "leaf.biu", "pass\n");
    writeFile(importDir.path / "holder.biu", "import ROOT.leaf\n");
    writeFile(importDir.path / "late_import.biu",
              "def get_leaf() -> Any:\n"
              "    return leaf\n"
              "from ROOT.holder import leaf\n"
              "let packed: Any = get_leaf()\n"
              "pass\n");
    const StdoutResult jitImport = runArgsCapture({"run", "late_import.biu"}, importDir.path);
    CHECK(jitImport.code == 0);
    CHECK(jitImport.output.empty());
    CHECK(jitImport.error.empty());

    const StdoutResult builtImport =
        runArgsCapture({"build", "late_import.biu", "-o", "late_import"}, importDir.path);
    CHECK(builtImport.code == 0);
    REQUIRE(std::filesystem::is_regular_file(importDir.path / "late_import"));
    const RunResult nativeImport = runProgram(importDir.path / "late_import");
    CHECK(nativeImport.code == 0);
    CHECK(nativeImport.output.empty());
}

TEST_CASE("Cli.LateBuiltinImportNativeAndJit", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "late_builtin.biu",
              "def get_int() -> Any:\n"
              "    return Int\n"
              "from builtin import Int\n"
              "let packed: Any = get_int()\n"
              "pass\n");

    // 后置 builtin import：函数定义点保存的 Any/Int 锚点必须与 import 后的
    // builtin canonical 实例一致；run（JIT）与 build（原生）均应成功。
    const StdoutResult jit = runArgsCapture({"run", "late_builtin.biu"}, dir.path);
    CHECK(jit.code == 0);
    CHECK(jit.output.empty());
    CHECK(jit.error.empty());
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));

    const StdoutResult built =
        runArgsCapture({"build", "late_builtin.biu", "-o", "late_builtin"}, dir.path);
    CHECK(built.code == 0);
    CHECK(built.error.empty());
    REQUIRE(std::filesystem::is_regular_file(dir.path / "late_builtin"));
    const RunResult native = runProgram(dir.path / "late_builtin");
    CHECK(native.code == 0);
    CHECK(native.output.empty());
}

TEST_CASE("Cli.RunArgvShape", "[cli]")
{
    const std::vector<std::string> noArgs = biuc::cli::makeRunArgv("demo.biu", {});
    CHECK(noArgs == std::vector<std::string>{"demo.biu"});
    const std::vector<std::string> withArgs =
        biuc::cli::makeRunArgv("lib/vec", {"--help", "--check", "value"});
    CHECK(withArgs == std::vector<std::string>{"lib/vec", "--help", "--check", "value"});
}

TEST_CASE("Cli.LsInvalidArguments", "[cli]")
{
    TempDir dir;
    CHECK(runArgsCapture({"ls", "demo.biu"}, dir.path).code == 1);
    CHECK(runArgsCapture({"ls", "--bad"}, dir.path).code == 1);
    CHECK_FALSE(std::filesystem::exists(dir.path / ".biu_cache"));
}

TEST_CASE("Cli.BuildDebugInfoOption", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu", "pass\n");

    const RunResult help = runProgram(BIU_COMPILER_PATH, {"build", "--help"});
    CHECK(help.code == 0);
    CHECK(help.output.find("-g") != std::string::npos);
    CHECK(help.output.find("--debug-info") != std::string::npos);

    const StdoutResult shortFlag = runArgsCapture({"build", "demo.biu", "-g"}, dir.path);
    CHECK(shortFlag.code == 0);
    CHECK(shortFlag.error.empty());
    CHECK(std::filesystem::is_regular_file(dir.path / "demo"));
    CHECK(runProgram(dir.path / "demo").code == 0);

    const StdoutResult longFlag = runArgsCapture({"build", "demo.biu", "--debug-info", "-o", "debug.bin"}, dir.path);
    CHECK(longFlag.code == 0);
    CHECK(longFlag.error.empty());
    REQUIRE(std::filesystem::is_regular_file(dir.path / "debug.bin"));
    CHECK(runProgram(dir.path / "debug.bin").code == 0);

    // 构建选项只属于 build；run 仍拒绝该参数。
    const StdoutResult runFlag = runArgsCapture({"run", "demo.biu", "-g"}, dir.path);
    CHECK(runFlag.code == 1);
    CHECK(runFlag.error.find("Unknown argument") != std::string::npos);
}

TEST_CASE("Cli.BuildDebugInfoLineTable", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu",
              "let x: Any = 1\n"
              "def add(a: Any, b: Any) -> Any:\n"
              "    let s: Any = a\n"
              "    return s\n"
              "add(x, 2)\n");

    const StdoutResult plain = runArgsCapture({"build", "demo.biu", "-o", "plain"}, dir.path);
    CHECK(plain.code == 0);
    CHECK(plain.error.empty());
    const RunResult plainSections = runReadElf(dir.path / "plain", {"-S"});
    CHECK(plainSections.code == 0);
    CHECK(plainSections.output.find(".debug_line") == std::string::npos);

    const StdoutResult debug = runArgsCapture({"build", "demo.biu", "-g", "-o", "debug"}, dir.path);
    CHECK(debug.code == 0);
    CHECK(debug.error.empty());
    const RunResult debugSections = runReadElf(dir.path / "debug", {"-S"});
    CHECK(debugSections.code == 0);
    CHECK(debugSections.output.find(".debug_line") != std::string::npos);
    const RunResult decoded = runReadElf(dir.path / "debug", {"--debug-dump=decodedline"});
    CHECK(decoded.code == 0);
    CHECK(hasDecodedLine(decoded.output, "demo.biu", 1));
    CHECK(hasDecodedLine(decoded.output, "demo.biu", 2));
    CHECK(hasDecodedLine(decoded.output, "demo.biu", 3));
    CHECK(hasDecodedLine(decoded.output, "demo.biu", 4));
    CHECK(runProgram(dir.path / "debug").code == 0);

    const StdoutResult normalSame = runArgsCapture({"build", "demo.biu", "-o", "same"}, dir.path);
    const StdoutResult debugSame = runArgsCapture({"build", "demo.biu", "-g", "-o", "same"}, dir.path);
    CHECK(normalSame.code == debugSame.code);
    CHECK(normalSame.output == debugSame.output);
    CHECK(normalSame.error == debugSame.error);
}

TEST_CASE("Cli.BuildDebugInfoDependencyAndException", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "package.yaml", "name: pkg\n");
    writeFile(dir.path / "sub.biu", "let y: Any = 2\ny\n");
    writeFile(dir.path / "main.biu", "import ROOT.sub\nlet x: Any = 1\nx\n");

    const StdoutResult build = runArgsCapture({"build", "main.biu", "--debug-info"}, dir.path);
    CHECK(build.code == 0);
    CHECK(build.error.empty());
    const RunResult decoded = runReadElf(dir.path / "main", {"--debug-dump=decodedline"});
    CHECK(decoded.code == 0);
    CHECK(hasDecodedLine(decoded.output, "main.biu", 2));
    CHECK(hasDecodedLine(decoded.output, "sub.biu", 1));
    CHECK(runProgram(dir.path / "main").code == 0);

    writeFile(dir.path / "boom.biu", "raise 1\n");
    const StdoutResult boomBuild = runArgsCapture({"build", "boom.biu", "-g"}, dir.path);
    CHECK(boomBuild.code == 0);
    CHECK(boomBuild.error.empty());
    const RunResult boomRun = runProgram(dir.path / "boom");
    CHECK(boomRun.code == 1);
    CHECK(boomRun.output.find("uncaught") != std::string::npos);
}

TEST_CASE("Cli.BuildDebugInspectionMetadata", "[cli]")
{
    TempDir dir;
    writeFile(dir.path / "demo.biu",
              "def calc(x: Any) -> Any:\n"
              "    let y: Any = x\n"
              "    if True:\n"
              "        let z: Any = y\n"
              "        return z\n"
              "    return y\n"
              "calc(3)\n");

    const StdoutResult plain = runArgsCapture({"build", "demo.biu", "-o", "plain"}, dir.path);
    CHECK(plain.code == 0);
    CHECK(plain.error.empty());
    const RunResult plainSymbols = runReadElf(dir.path / "plain", {"-sW"});
    CHECK(plainSymbols.code == 0);
    CHECK(plainSymbols.output.find("biu_debug_metadata") == std::string::npos);

    const StdoutResult debug = runArgsCapture({"build", "demo.biu", "-g", "-o", "debug"}, dir.path);
    CHECK(debug.code == 0);
    CHECK(debug.error.empty());
    const RunResult debugSymbols = runReadElf(dir.path / "debug", {"-sW"});
    CHECK(debugSymbols.code == 0);
    CHECK(debugSymbols.output.find("biu_debug_metadata") != std::string::npos);

    CHECK(runProgram(dir.path / "plain").code == 0);
    CHECK(runProgram(dir.path / "debug").code == 0);
}
