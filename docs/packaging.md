# Mobius 安装与打包

本文档描述 Mobius 核心编译器与运行时的安装、暂存和 Debian 打包流程。当前目标平台为 **Ubuntu 22.04 amd64**；包内容限定为 `biu`、`libbiu_rt`、生成原生程序所需的 runtime 头文件，以及项目许可证文件。VSCode 扩展、VSIX、LLDB 插件和 CodeLLDB 继续独立分发，不进入 Debian 包。

项目采用 MIT License，版权声明为 `Copyright (c) 2026 Script-OS`（见仓库根目录 [LICENSE](../LICENSE)）。CMake 安装树和 Debian 包都以 `copyright` 文件分发该许可证文本。

## 1. 前置条件

从源码构建与安装需要：

- CMake ≥ 3.30、Ninja、GCC 13；
- PCRE2、yaml-cpp、mimalloc、GMP 开发包；
- LLVM/MLIR 20（当前安装于 `/usr/lib/llvm-20`，详见 [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §8）。

运行安装后的 `biu` 需要系统提供 LLVM/MLIR 20 共享库和 runtime 的系统依赖（PCRE2、yaml-cpp、GMP、mimalloc 等）。`biu build` 还会在运行期调用系统 C 链接驱动 `cc`，因此目标环境需要 C 编译器和 libc 开发文件。

生成 Debian 包还需要 CMake 自带的 CPack、`dpkg-deb` 与 `dpkg-shlibdeps`（Ubuntu 的 `dpkg-dev` 包）。包安装目标系统需要满足 `Depends` 中的 LLVM/MLIR 20、runtime 共享库以及 C 工具链/libc 开发文件依赖。

## 2. CMake 安装

推荐使用独立的 Release 构建目录：

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc-13 -DCMAKE_CXX_COMPILER=g++-13
cmake --build build-release
cmake --install build-release --prefix "$HOME/.local/opt/mobius"
```

本项目的 C++20 代码和 `lsp-framework` 依赖需要 GCC 13；Ubuntu 22.04 默认的 GCC 11 不支持（例如 `std::format`）。若当前 `cc`/`c++` 已是 GCC 13，可省略显式编译器参数。

`cmake --install` 遵循配置时或命令行指定的安装前缀，并支持 `DESTDIR` 暂存：

```bash
# 暂存到构造 Debian 包或测试用的根目录
DESTDIR=/tmp/mobius-stage cmake --install build-release --prefix /usr
```

安装只写入以下内容（具体库目录由 `GNUInstallDirs` 的 `CMAKE_INSTALL_LIBDIR` 决定；当前构建为 `lib`）：

```text
<prefix>/bin/biu
<prefix>/<libdir>/libbiu_rt.so.<version>
<prefix>/<libdir>/libbiu_rt.so.<soversion>   -> libbiu_rt.so.<version>
<prefix>/<libdir>/libbiu_rt.so               -> libbiu_rt.so.<soversion>
<prefix>/<includedir>/mobius/startup.h
<prefix>/<includedir>/mobius/runtime.h
<prefix>/share/doc/mobius/copyright
```

`libbiu_rt.so` 链接名保留在安装树中，因为 `biu build` 以 `-lbiu_rt` 链接用户生成的原生程序，JIT 也按该名称加载运行时库。`share/doc/mobius/copyright` 与仓库根 `LICENSE` 内容一致。安装规则不包含 `unit_test`、测试辅助程序、源码树、VSCode 扩展或 LLDB 资源。

## 3. 安装后的运行时自包含

已安装的 `biu` 根据自身可执行文件位置（Linux 下为 `/proc/self/exe`）推导安装前缀，定位 `<prefix>/<includedir>/mobius` 和 `<prefix>/<libdir>`。因此它可以安装到非 `/usr` 的任意 prefix，且运行 `build`、`build -g`、`run` 和 JIT 时不依赖源码树或构建目录。

构建树中的 `build/biu` 与 `unit_test` 仍然使用 CMake 注入的源码头文件目录和构建库目录；`biu run` 的现有构建树行为不变。两种模式通过实际可执行文件是否位于构建树内区分。

安装后的 `biu` 会带有包含 `$ORIGIN/../<libdir>` 的 RUNPATH，以在非标准 prefix 下找到 `libbiu_rt.so.0`；同时保留链接时的 MLIR 运行时目录（当前为 `/usr/lib/llvm-20/lib`），不修改系统 ld.so 配置。可执行文件与 runtime 头文件/库必须保持相对布局；如果缺少所需文件，`biu` 会报告具体缺失路径，提示重新执行完整安装。

## 4. 安装验证

在仓库外的工作目录使用安装后的编译器验证构建与 JIT：

```bash
prefix="$HOME/.local/opt/mobius"
work=$(mktemp -d)
printf 'pass\n' > "$work/demo.biu"

(cd "$work" && "$prefix/bin/biu" run demo.biu)
(cd "$work" && "$prefix/bin/biu" build demo.biu -o demo && ./demo)
(cd "$work" && "$prefix/bin/biu" build demo.biu -g -o demo-g && ./demo-g)
```

检查安装布局和动态库搜索路径：

```bash
find "$prefix" -maxdepth 4 \( -type f -o -type l \) -printf '%P %y %l\n' | sort
cmp LICENSE "$prefix/share/doc/mobius/copyright"
readelf -d "$prefix/bin/biu" | grep -E 'RUNPATH|RPATH|NEEDED'
ldd "$work/demo" | grep biu_rt
```

预期 `find` 列出 `bin/biu`、`lib` 下的 runtime 库及链接名、`include/mobius` 下的两个头文件，以及 `share/doc/mobius/copyright`；`cmp` 成功；`biu` 的 RUNPATH 包含 `$ORIGIN/../lib`（或对应 libdir）和 MLIR 目录；生成的可执行文件加载安装 prefix 下的 `libbiu_rt`。

## 5. Debian 包

在 Ubuntu 22.04 amd64 构建环境中，使用 Release 构建生成 `.deb`：

```bash
cd build-release
cpack -G DEB
```

CPack 默认生成器已设为 `DEB`，包文件使用 Debian 标准命名；当前项目版本为 `0.1.0`、目标架构为 `amd64` 时，输出为 `build-release/mobius_0.1.0_amd64.deb`。包安装前缀为 `/usr`，包内容为：

```text
/usr/bin/biu
/usr/lib/libbiu_rt.so.0.1.0
/usr/lib/libbiu_rt.so.0
/usr/lib/libbiu_rt.so
/usr/include/mobius/startup.h
/usr/include/mobius/runtime.h
/usr/share/doc/mobius/copyright
```

依赖由 `dpkg-shlibdeps` 自动生成，并显式包含 `gcc`、`libc6-dev`、`libmimalloc2.0` 和 `libllvm20`。最终 `Depends` 包含 LLVM/MLIR 20 包（`libllvm20`、`libmlir-20`）、runtime 共享库（如 `libatomic1`、`libc6`、`libgcc-s1`、`libgmp10`、`libpcre2-8-0`、`libstdc++6`、`libyaml-cpp0.7`）以及上述 C 工具链/libc 开发文件；不依赖 VSCode 或 CodeLLDB。包内包含 `/usr/share/doc/mobius/copyright`，其内容是仓库根 `LICENSE`（MIT License，`Copyright (c) 2026 Script-OS`）；不包含测试程序、源码或 VSCode/LLDB 资源。CPack 的许可证资源指向该仓库 `LICENSE`，不使用 CMake 通用许可证。

检查包元数据、依赖和内容：

```bash
dpkg-deb --info build-release/mobius_0.1.0_amd64.deb
dpkg-deb -f build-release/mobius_0.1.0_amd64.deb Depends Package Version Architecture Maintainer
dpkg-deb --contents build-release/mobius_0.1.0_amd64.deb
```

在满足依赖的目标环境中安装并运行：

```bash
sudo apt install ./build-release/mobius_0.1.0_amd64.deb
biu --version
```

也可以用 `dpkg-deb -x` 解包到隔离目录进行只读检查，并用解包后的 `bin/biu` 构建、运行 `.biu` 文件：

```bash
root=$(mktemp -d)
dpkg-deb -x build-release/mobius_0.1.0_amd64.deb "$root"
cmp LICENSE "$root/usr/share/doc/mobius/copyright"
"$root/usr/bin/biu" --version
```
