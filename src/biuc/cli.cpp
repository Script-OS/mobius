// 编译器 CLI 接口实现（docs/cli.md）
//
// 程序名 `biu`，子命令：
//   pkg init <name>     在当前目录初始化 package（创建 package.yaml）
//   build <module> [-o <file>]  编译入口 module（默认生成可执行文件，当前未实现）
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
//     统一输出 `biu: <what>`；可执行文件生成未实现（docs/roadmap.md §1）。

#include "cli.hpp"

#include "config.h"
#include "compile_manager.hpp"
#include "package.hpp"
#include "tokenizer.hpp"

#include <argparse/argparse.hpp>

#include <fstream>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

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

    std::vector<std::string> toArgs(int argc, char *argv[])
    {
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i)
            args.emplace_back(argv[i]);
        return args;
    }
} // namespace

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

    biu.add_subparser(pkg);
    biu.add_subparser(build);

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

    std::cerr << "biu: 缺少子命令（可用：pkg、build；--help 查看用法）\n";
    return 1;
}

int run(int argc, char *argv[])
{
    return runArgs(toArgs(argc, argv));
}
} // namespace biuc::cli
