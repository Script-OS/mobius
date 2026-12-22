# Proposal

## Why

项目目前可以构建 `biu` 和 `libbiu_rt.so`，但 CMake 没有安装规则，`include(CPack)` 只会生成空内容的默认归档，无法把编译器交付到没有源码树的机器。现有 `biu` 还把运行时头文件目录和 `libbiu_rt.so` 目录编译成源码/构建目录路径；即使单纯复制二进制，安装后的编译器也无法在外部构建 `.biu` 程序，因此需要同时解决安装布局、运行时资源定位和 Debian 包生成。

目标首版产物是 Ubuntu 22.04 amd64 的核心 `.deb`，供 `biu` 用户直接安装使用；VSCode 扩展和 LLDB 调试资源继续走独立分发路线，不并入本包。

打包验证采用 Release 构建时，发现现有编译器在 Release 下会生成含 `!builtin<>` 类型和未注册操作的无效 MLIR（Debug 构建通过全量测试）。为使 Release 打包基线可用，本 change 同时修复该类型范围生命周期缺陷。

## What Changes

- 为 CMake 增加遵循 `GNUInstallDirs` 的安装规则，将 `biu`、版本化 runtime 共享库及生成原生程序所需 runtime 头文件安装到标准 prefix 布局；不安装测试程序、测试辅助文件、源码或 VSCode/LLDB 资源。
- 使安装后的 `biu` 在脱离源码/构建树时仍能定位已安装的 runtime 头文件和 `libbiu_rt.so`，覆盖 `biu build`、`biu run`、`-g` 调试构建、JIT 和生成原生程序的运行时链接；构建树内的现有行为保持不变。
- 配置 CPack 的 DEB 生成：包名 `mobius`、版本 `0.1.0`、维护者沿用当前 git 配置、目标架构 `amd64`、标准 `.deb` 文件名、包描述与分类，以及 Ubuntu 22.04 运行所需依赖（含 LLVM/MLIR 20、运行时共享库，以及生成原生程序所需的 C 编译器和 libc 开发文件）。
- 修复 Release 构建下 `irCallTyped` 的 `mlir::TypeRange` 临时量悬空问题，使 Release 生成的 MLIR 与 Debug 一致，并让 Release 全量测试通过。
- 增加安装与打包说明文档，补充 `cmake --install`、`cpack -G DEB`、依赖前提和验证方式。
- 本 change 不新增 LICENSE 文件，不把所有 VSCode 扩展或 LLDB 插件资源放入 deb，不引入跨发行版/交叉编译承诺，也不改变现有构建树下的 CLI 行为。

## Capabilities

### New Capabilities

- `distribution-packaging`: CMake 安装布局、安装后 runtime 自包含、Debian 包生成与依赖元数据。

### Modified Capabilities

- 无。

## Impact

- 受影响代码：`CMakeLists.txt` 的安装与 CPack 配置；`src/biuc/` 中 runtime 头文件/库路径解析（包括原生后端与 JIT 后端）及相关测试；`src/biuc/mlir_util.hpp` 的 Release MLIR 类型范围生命周期修复；必要时新增独立的 path resolution/packaging 辅助模块。
- 受影响文档：`docs/PROJECT_OVERVIEW.md`、`docs/roadmap.md`，以及新的安装/打包文档（或现有构建说明中的安装与打包章节）。
- 目标产物：Ubuntu 22.04 amd64 的 `mobius` `.deb`；包内包含 `/usr/bin/biu`、版本化 `libbiu_rt` 和必要头文件。
- 依赖：沿用当前系统的 LLVM/MLIR 20、PCRE2、yaml-cpp、GMP、mimalloc 等运行时依赖；生成的本地可执行文件还需要系统 C 工具链与 libc 开发文件。不新增项目源码依赖，不新增已跟踪的许可证文件。
