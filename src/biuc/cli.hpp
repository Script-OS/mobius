// 编译器 CLI 接口（docs/cli.md）
//
// 程序名 `biu`（CMake target 名 `compiler`，OUTPUT_NAME "biu"），命令行解析
// 使用 argparse（v3.1，header-only，CMake 目标 argparse::argparse）。
// 子命令：
//   biu pkg init <name>        在当前目录初始化 package（创建 package.yaml）
//   biu build <module> [-o <file>]  编译入口 module（默认生成可执行文件）
//   biu run <module> [-- <other-args>]  即时 JIT 执行入口 module
//   biu ls                    启动 stdio language server
//   biu fmt <path> [--check] [--stdout]  格式化单个 .biu 文件或目录内全部 .biu
//
// build 流程（docs/cli.md §3）：入口路径 →（包路径, 目标 ModulePath）→ .biu_cache →
// ModuleResolver → CompileManager（clean 清理缓存 → emit 编译 → link 链接）。
// fmt 流程见 docs/cli.md §7 / docs/formatting.md；run 流程见 docs/cli.md §8 / docs/compile.md §7.2。
//
// 实现位置：src/biuc/cli.hpp / cli.cpp；测试基准（oracle）：docs/cli.md，
// 单元测试见 test/cli_test.cpp。

#ifndef BIUC_CLI_HPP
#define BIUC_CLI_HPP

#include <filesystem>
#include <string>
#include <vector>

namespace biuc::cli
{
    // 执行 CLI 命令并返回进程退出码（0 = 成功；1 = 参数 / 输入 / 解析错误；
    // docs/cli.md §4）。
    //
    // args：命令行参数，**不含程序名**（首个元素为子命令，如 "pkg" / "build"）。
    // cwd ：命令执行的工作目录（默认进程当前目录）——`pkg init` 在此目录创建
    //       package.yaml，`build` 以此解析相对入口路径。显式传入便于测试
    //       （不修改全局进程当前目录）。
    int runArgs(const std::vector<std::string> &args,
                const std::filesystem::path &cwd = std::filesystem::current_path());

    // 构造 run 的运行期参数数组：[调用时给出的 module 原文] + post-`--` 参数。
    // 该形状与 build 产物的 OS argv 一样包含 argv[0] 的程序名槽位；供 CLI 与单测共享。
    std::vector<std::string> makeRunArgv(const std::string &module,
                                         const std::vector<std::string> &programArgs);

    // main() 包装：将 argc/argv 转为参数向量（跳过 argv[0]）后调用 runArgs。
    int run(int argc, char *argv[]);
} // namespace biuc::cli

#endif // BIUC_CLI_HPP
