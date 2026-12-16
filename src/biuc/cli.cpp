// 编译器 CLI 接口实现（docs/cli.md）
//
// 程序名 `biu`，子命令：
//   pkg init <name>     在当前目录初始化 package（创建 package.yaml）
//   build <module> [-o <file>]  编译入口 module（默认生成可执行文件）
//   fmt <path> [--check] [--stdout]  格式化单个 .biu 文件或目录内全部 .biu
//   run <module> [-- <other-args>]  即时 JIT 执行入口 module
//
// 行为约定（docs/cli.md）：
//   - 退出码：0 成功；1 参数 / 输入 / 解析错误；--help / --version 退出 0。
//   - 错误统一输出 `biu: <原因>` 到 stderr。
//   - `pkg init` 不校验 name：所给名字原样写入 package.yaml；非法名（非标识符段 /
//     关键字）在消费层 resolve 期由 ModuleResolver 段校验拒绝（docs/module.md §1/§6）。
//   - `build` 入口 module 解析：`.biu` 文件，或带实现的目录 module
//     （<dir>/<dir名>.biu，docs/module.md §2）；包根 module（仅有 package.yaml）
//     无实现文件，不能作为编译入口。
//   - `build` 流程（docs/cli.md §3）：入口路径 →（包路径, 目标 ModulePath）
//     → 缓存目录 .biu_cache → ModuleResolver → CompileManager（clean 清理缓存 →
//     emit 编译 → link 链接）；解析/编译错误经 CompileManager 抛 runtime_error，
//     统一输出 `biu: <what>`。
//   - `fmt`（docs/cli.md §7、formatting.md）：只做语法解析与格式化；默认原地写回，
//     支持 --check / --stdout、目录递归与逐文件失败继续。
//   - `run`（docs/cli.md §8）：复用 build 入口解析，进程内 JIT 执行入口 init；
//     `--` 后参数只交给运行期上下文；临时目录运行且成功静默。

#include "cli.hpp"

#include "config.h"
#include "compile_manager.hpp"
#include "format.hpp"
#include "jit_backend.hpp"
#include "package.hpp"
#include "tokenizer.hpp"

#include <argparse/argparse.hpp>

#include <fstream>
#include <algorithm>
#include <atomic>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <unistd.h>

namespace biuc::cli
{
namespace
{
    // 程序版本与程序名（与项目版本一致；docs/cli.md §1）。
    constexpr const char *PROGRAM_VERSION = VERISON_STRING;
    constexpr const char *PROGRAM_NAME = "biu";

    // build 入口解析结果：implPath = 实现文件（.biu）；isDir = 目录形态入口。
    struct BuildEntry
    {
        std::filesystem::path implPath;
        bool isDir = false;
    };

    // 解析 build 入口 module（docs/cli.md §3）：返回实现文件路径；失败时
    // 填充 err 并返回 nullopt。
    std::optional<BuildEntry> resolveBuildEntry(const std::filesystem::path &modulePath, std::string &err)
    {
        namespace fs = std::filesystem;
        if (fs::is_regular_file(modulePath))
        {
            if (modulePath.extension() != ".biu")
            {
                err = "入口模块必须是 .biu 文件或带有实现的目录 module：" + modulePath.string();
                return std::nullopt;
            }
            return BuildEntry{modulePath, false};
        }
        if (fs::is_directory(modulePath))
        {
            auto impl = modulePath / (modulePath.filename().string() + ".biu");
            if (fs::is_regular_file(impl))
                return BuildEntry{impl, true};
            err = "目录 module 缺少实现文件（" + impl.string() + "），不能作为编译入口";
            return std::nullopt;
        }
        err = "找不到入口模块：" + modulePath.string();
        return std::nullopt;
    }

    // 解析入口为 (包路径, ModulePath)（docs/cli.md §3）：从入口所在目录逐级向上找
    // 最近的 package.yaml 所在目录为包根（找不到则以入口所在目录为包根）；
    // parts = 入口相对包根的分量（文件形态去掉 .biu 扩展名；目录形态保留目录名分量，
    // 且包根查找从入口的父目录起，避免「目录自身是包根 → parts 为空 → 包根 module
    // 无实现」边界）。解析失败（非法段 / file-wins 严格失败）→ nullopt。
    std::optional<package::ModulePath> resolveEntryModulePath(
        const std::filesystem::path &entry, bool isDir,
        const std::shared_ptr<package::ModuleResolver> &resolver, std::string &err)
    {
        namespace fs = std::filesystem;
        fs::path packageRoot = entry.parent_path();
        for (fs::path dir = entry.parent_path();; dir = dir.parent_path())
        {
            if (fs::is_regular_file(dir / "package.yaml"))
            {
                packageRoot = dir;
                break;
            }
            if (dir == dir.parent_path())
                break; // 已到文件系统根
        }
        fs::path rel = fs::relative(entry, packageRoot);
        if (!isDir)
            rel.replace_extension();
        std::vector<std::u8string> parts;
        for (const auto &comp : rel)
            parts.push_back(comp.u8string());
        auto name = package::ModuleResolver::readPackageName(packageRoot);
        package::ModulePath query{
            package::Package{packageRoot, name.value_or("")},
            parts,
            std::nullopt,
            isDir,
        };
        (void)err; // 失败原因统一由 cmdBuild 输出「入口模块解析失败：<module>」
        return resolver->resolveModule(query, package::Prefix::ROOT, query);
    }

    // biu pkg init <name>（docs/cli.md §2）
    int cmdPkgInit(const std::string &name, const std::filesystem::path &cwd)
    {
        // 名字原样写入 package.yaml，不做校验；非法名（非标识符段/关键字）在消费层
        // resolve 期由 ModuleResolver 段校验拒绝（docs/module.md §1/§6）。
        auto yaml = cwd / "package.yaml";
        if (std::filesystem::exists(yaml))
        {
            std::cerr << "biu: " << yaml.string() << " 已存在，不覆盖\n";
            return 1;
        }

        std::ofstream out(yaml);
        if (!out)
        {
            std::cerr << "biu: 无法创建 " << yaml.string() << "\n";
            return 1;
        }
        out << "name: " << name << "\n";
        if (!out)
        {
            std::cerr << "biu: 写入 " << yaml.string() << " 失败\n";
            return 1;
        }

        std::cout << "已初始化 package '" << name << "'（" << yaml.string() << "）\n";
        return 0;
    }

    // biu build <module> [-o <file>]（docs/cli.md §3）
    int cmdBuild(const std::string &module, const std::string &output, const std::filesystem::path &cwd)
    {
        const std::filesystem::path cwdAbs = std::filesystem::absolute(cwd);
        std::filesystem::path entry = module;
        if (entry.is_relative())
            entry = cwdAbs / entry;

        // ① 入口路径解析：实现文件 + 形态（.biu 文件 / 目录 module）
        std::string err;
        auto be = resolveBuildEntry(entry, err);
        if (!be)
        {
            std::cerr << "biu: " << err << "\n";
            return 1;
        }

        // ② 输出路径：默认 cwd/<入口名>（文件取 stem；普通目录取目录名；目录自身
        //    含 package.yaml 时取 package 的合法 name）；-o 精确覆盖。
        std::filesystem::path outPath;
        if (output.empty())
        {
            std::filesystem::path name;
            if (be->isDir)
            {
                const std::filesystem::path packageDir = be->implPath.parent_path();
                name = packageDir.filename();
                if (std::filesystem::is_regular_file(packageDir / "package.yaml"))
                {
                    auto packageName = package::ModuleResolver::readPackageName(packageDir);
                    if (!packageName)
                    {
                        std::cerr << "biu: package 名无效：" << (packageDir / "package.yaml").string() << "\n";
                        return 1;
                    }
                    const std::u8string segment(packageName->begin(), packageName->end());
                    if (!package::ModuleResolver::isValidSegment(segment))
                    {
                        std::cerr << "biu: package 名不合法：" << *packageName << "\n";
                        return 1;
                    }
                    name = *packageName;
                }
            }
            else
            {
                name = be->implPath.stem();
            }
            outPath = cwdAbs / name;
        }
        else
        {
            outPath = output;
            if (outPath.is_relative())
                outPath = cwdAbs / outPath;
        }
        outPath = std::filesystem::absolute(outPath).lexically_normal();
        const std::filesystem::path entryAbs = std::filesystem::absolute(entry).lexically_normal();
        std::error_code ec;
        if (outPath == entryAbs)
        {
            std::cerr << "biu: 输出路径不能是入口 module：\n" << outPath.string() << "\n";
            return 1;
        }
        if (std::filesystem::is_directory(outPath, ec))
        {
            std::cerr << "biu: 输出路径是目录：" << outPath.string() << "\n";
            return 1;
        }
        if (outPath.parent_path().empty() || !std::filesystem::is_directory(outPath.parent_path(), ec))
        {
            std::cerr << "biu: 输出目录不存在：" << outPath.parent_path().string() << "\n";
            return 1;
        }

        // ③ 包路径与目标 ModulePath：包根 = 最近的 package.yaml 目录（无则入口所在目录）；
        //    parts = 入口相对包根的分量（文件形态去掉 .biu 扩展名，目录形态保留目录名）
        auto resolver = std::make_shared<package::ModuleResolver>(cwdAbs);
        auto mp = resolveEntryModulePath(entry, be->isDir, resolver, err);
        if (!mp)
        {
            std::cerr << "biu: 入口模块解析失败：" << module << "\n";
            return 1;
        }

        // ④ CompileManager：缓存目录 .biu_cache（当前工作目录下）→ clean 清理缓存 →
        //    emit 提交编译（返回可等待完成对象，.wait() 同步等待完成）→ link 生成并链接可执行文件
        try
        {
            CompileManager manager(cwdAbs / ".biu_cache", resolver);
            manager.clean();
            auto done = manager.emit(*mp);
            done.wait();
            manager.link(*mp, outPath);
        }
        catch (const std::runtime_error &e)
        {
            std::cerr << "biu: " << e.what() << "\n";
            return 1;
        }

        std::cout << "已生成：" << outPath.string() << "\n";
        return 0;
    }

    // run 的临时运行目录：位于系统临时目录，不写 cwd 的 .biu_cache；析构兜底清理，
    // 显式 cleanup 用于把清理失败报告给 CLI。
    struct RunTempDir
    {
        std::filesystem::path path;

        RunTempDir()
        {
            std::error_code ec;
            const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
            if (ec)
                throw std::runtime_error("无法确定系统临时目录：" + ec.message());
            static std::atomic<unsigned long> sequence{0};
            path = base / ("biu-run-" + std::to_string(static_cast<long long>(getpid())) + "-" +
                           std::to_string(sequence.fetch_add(1)));
            std::filesystem::create_directories(path, ec);
            if (ec)
                throw std::runtime_error("无法创建临时运行目录 " + path.string() + "：" + ec.message());
        }

        ~RunTempDir()
        {
            if (!path.empty())
            {
                std::error_code ec;
                std::filesystem::remove_all(path, ec);
            }
        }

        bool cleanup(std::error_code &ec)
        {
            ec.clear();
            std::filesystem::remove_all(path, ec);
            if (!ec)
                path.clear();
            return !ec;
        }

        RunTempDir(const RunTempDir &) = delete;
        RunTempDir &operator=(const RunTempDir &) = delete;
    };

    // biu run <module> [-- <other-args>]（docs/cli.md §8）
    int cmdRun(const std::string &module, const std::vector<std::string> &programArgs,
               const std::filesystem::path &cwd)
    {
        const std::filesystem::path cwdAbs = std::filesystem::absolute(cwd);
        std::filesystem::path entry = module;
        if (entry.is_relative())
            entry = cwdAbs / entry;

        std::string err;
        auto be = resolveBuildEntry(entry, err);
        if (!be)
        {
            std::cerr << "biu: " << err << "\n";
            return 1;
        }
        auto resolver = std::make_shared<package::ModuleResolver>(cwdAbs);
        auto mp = resolveEntryModulePath(entry, be->isDir, resolver, err);
        if (!mp)
        {
            std::cerr << "biu: 入口模块解析失败：" << module << "\n";
            return 1;
        }

        try
        {
            RunTempDir temp;
            const std::filesystem::path tempPath = temp.path;
            int runtimeCode = 1;
            try
            {
                CompileManager manager(temp.path, resolver);
                manager.clean();
                auto done = manager.emit(*mp);
                done.wait();
                const ReachableModuleSet reachable = manager.collectReachableModules(*mp);
                runtimeCode = runJitModules(reachable.modules, reachable.entryName,
                                            makeRunArgv(module, programArgs));
            }
            catch (const std::exception &e)
            {
                std::cerr << "biu: " << e.what() << "\n";
                runtimeCode = 1;
            }

            std::error_code cleanupEc;
            if (!temp.cleanup(cleanupEc))
            {
                std::cerr << "biu: 无法清理临时运行目录 " << tempPath.string() << "："
                          << cleanupEc.message() << "\n";
                return 1;
            }
            return runtimeCode;
        }
        catch (const std::exception &e)
        {
            std::cerr << "biu: " << e.what() << "\n";
            return 1;
        }
    }

    std::string readFmtFile(const std::filesystem::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            throw std::runtime_error("无法读取文件：" + path.string());
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (in.bad())
            throw std::runtime_error("读取文件失败：" + path.string());
        return content;
    }

    void writeFmtFileAtomic(const std::filesystem::path &path, const std::string &content)
    {
        const std::filesystem::path temp = path.string() + ".biu_fmt_tmp_" + std::to_string(static_cast<long long>(getpid()));
        std::error_code ec;
        std::filesystem::remove(temp, ec);
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out)
                throw std::runtime_error("无法写入临时文件：" + temp.string());
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
            out.flush();
            if (!out)
            {
                std::filesystem::remove(temp, ec);
                throw std::runtime_error("写入临时文件失败：" + temp.string());
            }
        }
        const auto targetStatus = std::filesystem::status(path, ec);
        if (!ec)
            std::filesystem::permissions(temp, targetStatus.permissions(), ec);
        std::filesystem::rename(temp, path, ec);
        if (ec)
        {
            std::filesystem::remove(temp, ec);
            throw std::runtime_error("无法替换文件 " + path.string() + "：" + ec.message());
        }
    }

    std::vector<std::filesystem::path> collectBiuFiles(const std::filesystem::path &dir)
    {
        std::vector<std::filesystem::path> files;
        std::error_code ec;
        std::filesystem::directory_iterator it(dir, ec);
        if (ec)
            throw std::runtime_error("无法读取目录 " + dir.string() + "：" + ec.message());
        std::vector<std::filesystem::directory_entry> entries;
        for (const auto &entry : it)
            entries.push_back(entry);
        std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.path() < b.path(); });
        for (const auto &entry : entries)
        {
            const std::filesystem::path path = entry.path();
            if (entry.is_directory(ec))
            {
                if (ec)
                    throw std::runtime_error("无法读取路径 " + path.string() + "：" + ec.message());
                const std::string name = path.filename().string();
                if (name == ".biu_cache" || (!name.empty() && name.front() == '.') || entry.is_symlink(ec))
                    continue;
                auto nested = collectBiuFiles(path);
                files.insert(files.end(), nested.begin(), nested.end());
            }
            else if (entry.is_regular_file(ec))
            {
                if (path.extension() == ".biu")
                    files.push_back(path);
            }
            else if (ec)
                throw std::runtime_error("无法读取路径 " + path.string() + "：" + ec.message());
        }
        return files;
    }

    int cmdFmt(const std::string &input, bool check, bool toStdout, const std::filesystem::path &cwd)
    {
        if (check && toStdout)
        {
            std::cerr << "biu: --check 与 --stdout 不能同时使用\n";
            return 1;
        }
        const std::filesystem::path cwdAbs = std::filesystem::absolute(cwd);
        std::filesystem::path target = input;
        if (target.is_relative())
            target = cwdAbs / target;
        target = std::filesystem::absolute(target).lexically_normal();
        std::error_code ec;
        const bool isFile = std::filesystem::is_regular_file(target, ec);
        if (ec)
        {
            std::cerr << "biu: 无法读取目标 " << target.string() << "：" << ec.message() << "\n";
            return 1;
        }
        const bool isDir = !isFile && std::filesystem::is_directory(target, ec);
        if (!isFile && !isDir)
        {
            std::cerr << "biu: 目标不是 .biu 文件或目录：" << target.string() << "\n";
            return 1;
        }
        if (isFile && target.extension() != ".biu")
        {
            std::cerr << "biu: fmt 只接受 .biu 文件或目录：" << target.string() << "\n";
            return 1;
        }
        if (isDir && toStdout)
        {
            std::cerr << "biu: --stdout 只接受单个 .biu 文件\n";
            return 1;
        }

        std::vector<std::filesystem::path> files;
        try
        {
            if (isFile)
                files.push_back(target);
            else
                files = collectBiuFiles(target);
        }
        catch (const std::exception &e)
        {
            std::cerr << "biu: " << e.what() << "\n";
            return 1;
        }

        bool failed = false;
        bool changed = false;
        for (const auto &file : files)
        {
            try
            {
                const std::string source = readFmtFile(file);
                const std::string formatted = formatSource(file.string(), source);
                if (toStdout)
                {
                    std::cout << formatted;
                    continue;
                }
                if (formatted == source)
                    continue;
                changed = true;
                if (check)
                {
                    std::cout << file.string() << "\n";
                    continue;
                }
                writeFmtFileAtomic(file, formatted);
            }
            catch (const std::exception &e)
            {
                std::cerr << "biu: " << e.what() << "\n";
                failed = true;
            }
        }
        if (failed || (check && changed))
            return 1;
        return 0;
    }

    std::vector<std::string> toArgs(int argc, char *argv[])
    {
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i)
            args.emplace_back(argv[i]);
        return args;
    }
} // namespace

std::vector<std::string> makeRunArgv(const std::string &module,
                                     const std::vector<std::string> &programArgs)
{
    std::vector<std::string> argv;
    argv.reserve(programArgs.size() + 1);
    argv.push_back(module);
    argv.insert(argv.end(), programArgs.begin(), programArgs.end());
    return argv;
}

int runArgs(const std::vector<std::string> &args, const std::filesystem::path &cwd)
{
    // 解析器构造（docs/cli.md §1；argparse v3.1，嵌套子命令 add_subparser）。
    // 默认 exit_on_default_arguments=true：--help / --version 打印后 std::exit(0)。
    argparse::ArgumentParser biu(PROGRAM_NAME, PROGRAM_VERSION);
    biu.add_description("Mobius（.biu）编译器命令行工具");

    argparse::ArgumentParser pkg("pkg");
    pkg.add_description("包管理功能");

    argparse::ArgumentParser init("init");
    init.add_description("在当前目录初始化 package（创建 package.yaml）");
    init.add_argument("name").help("package 名（原样写入 package.yaml）");
    pkg.add_subparser(init);

    argparse::ArgumentParser build("build");
    build.add_description("编译：入口解析（包路径 + ModulePath）→ CompileManager（clean/emit/link）→ 当前目录生成可执行文件");
    build.add_argument("module").help("入口模块文件路径：.biu 文件，或带有实现的目录 module");
    build.add_argument("-o", "--output").help("输出可执行文件路径（默认当前目录下入口 module stem）").default_value(std::string{});

    argparse::ArgumentParser fmt("fmt");
    fmt.add_description("格式化单个 .biu 文件或目录内全部 .biu 文件（默认原地写回）");
    fmt.add_argument("path").help(".biu 文件或目录路径");
    fmt.add_argument("--check").help("只检查不写文件；有差异或错误时退出 1").flag();
    fmt.add_argument("--stdout").help("只格式化单个 .biu 文件并输出到 stdout；不写文件").flag();

    argparse::ArgumentParser run("run");
    run.add_description("即时解析并 JIT 执行入口 module；`--` 后的参数交给程序运行期上下文");
    run.add_argument("module").help("入口模块文件路径：.biu 文件，或带有实现的目录 module");
    // argparse v3.1 不把裸 `--` 当自动终止符：显式声明字面量 `--` 选项并启用 remaining()，
    // 由 parser 原样捕获其后参数（含 --help / --check 等选项样式 token）。空默认值使
    // 未提供 `--` 时也能取得空向量。
    run.add_argument("--")
        .remaining()
        .default_value(std::vector<std::string>{})
        .help("`--` 后的程序运行期参数（原样传递，不解析为编译器选项）");

    biu.add_subparser(pkg);
    biu.add_subparser(build);
    biu.add_subparser(run);
    biu.add_subparser(fmt);

    try
    {
        // 本版本 argparse 的 vector 重载按 argv 风格解析：arguments[0] 被当作
        // 程序名跳过（parse_args_internal 从下标 1 开始；空向量会触发对 end
        // 迭代器的 std::next，属未定义行为）。runArgs 的 args 不含程序名，
        // 故在解析前补上程序名占位。
        std::vector<std::string> fullArgs{PROGRAM_NAME};
        fullArgs.insert(fullArgs.end(), args.begin(), args.end());
        biu.parse_args(fullArgs);
    }
    catch (const std::runtime_error &e)
    {
        // 解析错误（未知参数 / 缺必选参数 / 未知子命令等）统一输出并返回 1。
        std::cerr << "biu: " << e.what() << "（--help 查看用法）\n";
        return 1;
    }

    if (biu.is_subcommand_used(pkg))
    {
        if (pkg.is_subcommand_used(init))
            return cmdPkgInit(init.get<std::string>("name"), cwd);
        std::cerr << "biu pkg: 缺少子命令（可用：init；--help 查看用法）\n";
        return 1;
    }
    if (biu.is_subcommand_used(build))
        return cmdBuild(build.get<std::string>("module"), build.get<std::string>("output"), cwd);
    if (biu.is_subcommand_used(run))
        return cmdRun(run.get<std::string>("module"),
                      run.get<std::vector<std::string>>("--"), cwd);
    if (biu.is_subcommand_used(fmt))
        return cmdFmt(fmt.get<std::string>("path"), fmt.get<bool>("--check"), fmt.get<bool>("--stdout"), cwd);

    std::cerr << "biu: 缺少子命令（可用：pkg、build、run、fmt；--help 查看用法）\n";
    return 1;
}

int run(int argc, char *argv[])
{
    return runArgs(toArgs(argc, argv));
}
} // namespace biuc::cli
