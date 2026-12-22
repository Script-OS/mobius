# distribution-packaging Specification

## Purpose

为 Mobius 编译器提供可重复的 CMake 安装、脱离源码树的安装后运行时环境，以及 Ubuntu 22.04 amd64 的 Debian 包。

## Requirements

### Requirement: CMake 安装布局

`cmake --install` MUST 遵循配置的安装前缀与 `DESTDIR` 暂存，将 `biu` 安装到可执行目录、将带版本与 SONAME 的 `libbiu_rt` 安装到库目录、将生成原生程序所需的 runtime 头文件（至少 `startup.h` 和 `runtime.h`）安装到 include 目录下的 Mobius 子目录；安装 MUST NOT 包含测试程序、测试资源、源码树、VSCode 扩展或 LLDB 扩展资源。

#### Scenario: 标准前缀安装

- **WHEN** 用户在构建后执行 `cmake --install <build> --prefix <prefix>`
- **THEN** `<prefix>/bin/biu`、`<prefix>/<libdir>` 下的版本化 `libbiu_rt` 及其链接名、`<prefix>/<includedir>/mobius/startup.h` 与 `runtime.h` 存在，测试程序不在安装树中

#### Scenario: DESTDIR 暂存

- **WHEN** 用户在构建后以 `DESTDIR=<staging>` 执行安装
- **THEN** 安装文件写入 `<staging>/<prefix>/...`，且测试程序与源码文件不被写入

### Requirement: 安装后的运行时自包含

安装后的 `biu` MUST 在源码树和构建目录不可用时定位已安装的 runtime 头文件与 `libbiu_rt`，并 MUST 使 `biu build`（含 `-g`）、`biu run`、JIT 和生成的原生程序正常使用该运行时库；生成的原生程序 MUST 动态链接已安装的 `libbiu_rt`。构建树中直接运行的 `biu` MUST 继续使用构建配置的 runtime 目录并保持既有行为。

#### Scenario: 安装后构建与运行

- **WHEN** 在只有安装前缀和系统依赖的环境中，用户用安装后的 `biu` 构建并运行 `.biu` 文件
- **THEN** 构建、链接和运行均成功，生成的可执行文件动态加载已安装的 `libbiu_rt`

#### Scenario: 安装后调试构建

- **WHEN** 在只有安装前缀和系统依赖的环境中，用户对 `.biu` 文件执行 `biu build -g`
- **THEN** 构建成功，调试可执行文件使用已安装的 runtime 并保持与普通构建相同的运行行为

#### Scenario: 安装后 JIT 运行

- **WHEN** 用户在只有安装前缀和系统依赖的环境中执行 `biu run`
- **THEN** JIT 使用已安装的 `libbiu_rt` 成功执行入口 module

#### Scenario: 构建树行为保持

- **WHEN** 用户在构建树中运行 `build/biu` 构建或运行 `.biu` 文件
- **THEN** 继续使用构建配置的 runtime 头文件和库目录，既有构建行为不变

### Requirement: Debian 包生成与内容

`cpack -G DEB` MUST 生成包名 `mobius`、版本与项目版本一致（当前 `0.1.0`）、架构 `amd64` 的 `.deb`，文件名遵循 Debian 命名，且包元数据包含维护者和包描述；包内容 MUST 与 CMake 安装布局一致，包含 `biu`、`libbiu_rt` 及必要 runtime 头文件，并 MUST NOT 包含测试程序或 VSCode/LLDB 资源。生成的包 MUST 可被 `dpkg-deb` 读取，安装后应可按安装布局运行。

#### Scenario: 生成标准包

- **WHEN** 用户在构建目录执行 `cpack -G DEB`
- **THEN** 生成名为 `mobius_0.1.0_amd64.deb` 或等价 Debian 标准命名的包，且 `dpkg-deb --info` 可读

#### Scenario: 检查包内容与元数据

- **WHEN** 用户检查生成的 `.deb` 的元数据和文件清单
- **THEN** 包含 `/usr/bin/biu`、`/usr/lib/.../libbiu_rt.so*`、`/usr/include/mobius/startup.h` 与 `runtime.h`，不含测试程序和 VSCode/LLDB 资源

#### Scenario: 安装包后使用

- **WHEN** 用户在有系统依赖的 Ubuntu 22.04 amd64 环境安装该包并使用 `/usr/bin/biu` 构建或运行 `.biu` 文件
- **THEN** 安装后的编译器、runtime 头文件和运行时库解析正常

### Requirement: Debian 包依赖

生成的 `.deb` MUST 声明在 Ubuntu 22.04 amd64 上运行所需的依赖，至少覆盖 LLVM/MLIR 20、运行时共享库，以及 `biu build` 生成并链接原生程序所需的 C 编译器和 libc 开发文件；依赖 MUST 不要求安装 VSCode 扩展或 CodeLLDB。

#### Scenario: 检查依赖元数据

- **WHEN** 用户执行 `dpkg-deb --info` 检查包依赖
- **THEN** `Depends` 覆盖 MLIR/LLVM 20、运行时共享库、C 编译器和 libc 开发文件，且不包含 VSCode/CodeLLDB

#### Scenario: 目标环境安装

- **WHEN** 在满足包依赖的 Ubuntu 22.04 amd64 环境安装该 `.deb`
- **THEN** 安装成功，用户可以执行安装后的 `biu` 完成 `.biu` 文件的构建和运行

### Requirement: 项目许可证与 Debian 版权信息

`cmake --install` 与 `cpack -G DEB` MUST 以仓库根目录的 `LICENSE` 为唯一项目许可证来源，将完整文本安装到 `<prefix>/share/doc/mobius/copyright`（Debian 包内 `/usr/share/doc/mobius/copyright`）；CPack 的许可证资源 MUST 指向该 `LICENSE`，包构建 MUST NOT 用 CMake 通用许可证替代。

#### Scenario: CMake 安装许可证

- **WHEN** 用户在构建后执行 `cmake --install <build> --prefix <prefix>`
- **THEN** `<prefix>/share/doc/mobius/copyright` 存在，且其内容与仓库根目录的 `LICENSE` 完全一致

#### Scenario: Debian 包包含许可证

- **WHEN** 用户执行 `cpack -G DEB` 并检查生成的 `.deb` 内容或解包后的文件
- **THEN** 包内存在 `/usr/share/doc/mobius/copyright`，其内容保留 `MIT License` 标题和 `Copyright (c) 2026 Script-OS` 版权行，并与仓库 `LICENSE` 一致

#### Scenario: 不使用通用许可证

- **WHEN** 用户检查生成的 CPack 配置和包内容
- **THEN** 项目许可证资源指向仓库根目录的 `LICENSE`，包内不以 CMake 的通用许可证文本作为项目许可证
