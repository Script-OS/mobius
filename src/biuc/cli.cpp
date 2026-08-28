// 编译器 CLI 接口实现（docs/cli.md）
//
// 程序名 `biu`，子命令：
//   pkg init <name>     在当前目录初始化 package（创建 package.yaml）
//   build <module> [-o <file>]  编译入口 module（默认生成可执行文件，当前未实现）
//
// 行为约定（docs/cli.md）：
//   - 退出码：0 成功；1 参数 / 输入 / 解析错误；--help / --version 退出 0。
//   - 错误统一输出 `biu: <原因>` 到 stderr。
//   - `pkg init` 的 name 校验 = IdentifierRE 整段匹配 + 非关键字（{macro, pass}），
//     与 ModuleResolver 段校验一致（docs/module.md §1/§6；isValidSegment 为私有，
//     此处复刻其 3 步判定）。
//   - `build` 入口 module 解析：`.biu` 文件，或带实现的目录 module
//     （<dir>/<dir名>.biu，docs/module.md §2）；包根 module（仅有 package.yaml）
//     无实现文件，不能作为编译入口。
//   - `build` 当前执行到入口 module 的词法 + 语法解析（CompileContext +
//     parseTopLevel）并报告错误；可执行文件生成未实现（docs/roadmap.md §1）。

#include "cli.hpp"

#include "config.h"
#include "compile.hpp"
#include "tokenizer.hpp"
#include "utils/regexp.hpp"

#include <argparse/argparse.hpp>

#include <fstream>
#include <format>
#include <iostream>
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

    // package 名校验（docs/cli.md §2）：非空、IdentifierRE 整段匹配、非关键字
    //（关键字集合与 ModuleResolver 默认词表一致：{macro, pass}）。
    bool isValidPackageName(const std::u8string &name)
    {
        if (name.empty())
            return false;
        regexp::MatchResult result;
        if (!regexp::regexp_match(name, result, constants::IdentifierRE))
            return false;
        if (result.empty() || result[0].first != 0 || result[0].second != name.size())
            return false;
        static const std::set<std::u8string> keywords{u8"macro", u8"pass"};
        return !keywords.contains(name);
    }

    // 解析 build 入口 module（docs/cli.md §3）：返回实现文件路径；失败时
    // 填充 err 并返回 nullopt。
    std::optional<std::filesystem::path> resolveBuildEntry(const std::filesystem::path &modulePath, std::string &err)
    {
        namespace fs = std::filesystem;
        if (fs::is_regular_file(modulePath))
        {
            if (modulePath.extension() != ".biu")
            {
                err = "入口模块必须是 .biu 文件或带有实现的目录 module：" + modulePath.string();
                return std::nullopt;
            }
            return modulePath;
        }
        if (fs::is_directory(modulePath))
        {
            auto impl = modulePath / (modulePath.filename().string() + ".biu");
            if (fs::is_regular_file(impl))
                return impl;
            err = "目录 module 缺少实现文件（" + impl.string() + "），不能作为编译入口";
            return std::nullopt;
        }
        err = "找不到入口模块：" + modulePath.string();
        return std::nullopt;
    }

    // biu pkg init <name>（docs/cli.md §2）
    int cmdPkgInit(const std::string &name, const std::filesystem::path &cwd)
    {
        std::u8string u8name(reinterpret_cast<const char8_t *>(name.data()), name.size());
        if (!isValidPackageName(u8name))
        {
            std::cerr << "biu: 无效的 package 名 '" << name
                      << "'（需匹配标识符 _*\\p{L}[\\p{L}\\d_]* 且非关键字 macro/pass）\n";
            return 1;
        }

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
        std::filesystem::path entry = module;
        if (entry.is_relative())
            entry = cwd / entry;

        std::string err;
        auto source = resolveBuildEntry(entry, err);
        if (!source)
        {
            std::cerr << "biu: " << err << "\n";
            return 1;
        }

        try
        {
            CompileContext ctx(source->string());
            auto ast = ctx.parseTopLevel();
            (void)ast;
        }
        catch (const std::runtime_error &e)
        {
            std::cerr << "biu: " << e.what() << "\n";
            return 1;
        }

        std::cout << "解析通过：" << module;
        if (!output.empty())
            std::cout << "（-o " << output << " 已接收）";
        std::cout << "；可执行文件生成未实现（见 docs/roadmap.md）\n";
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
    init.add_argument("name").help("package 名（标识符，非关键字 macro/pass）");
    pkg.add_subparser(init);

    argparse::ArgumentParser build("build");
    build.add_description("编译：默认生成可执行文件（当前实现到入口 module 解析阶段）");
    build.add_argument("module").help("入口模块文件路径：.biu 文件，或带有实现的目录 module");
    build.add_argument("-o", "--output").help("输出文件名（代码生成未实现，当前预留）").default_value(std::string{});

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
