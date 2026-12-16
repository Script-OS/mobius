// 编译器 CLI 入口（docs/cli.md）
//
// 程序名 `biu`：命令行解析与子命令分派见 src/biuc/cli.cpp
//（argparse；pkg init / build / run / ls / fmt）。本文件仅保留薄入口。

#include "cli.hpp"

int main(int argc, char *argv[])
{
    return biuc::cli::run(argc, argv);
}
