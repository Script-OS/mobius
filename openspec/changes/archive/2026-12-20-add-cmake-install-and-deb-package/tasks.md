# Tasks

## 1. CMake 安装与运行时自包含

- [x] 1.1 引入 `GNUInstallDirs` 并添加安装规则：将 `compiler` 安装到 `${CMAKE_INSTALL_BINDIR}`、`biu_rt` 安装到 `${CMAKE_INSTALL_LIBDIR}`（保留版本化文件与 `.so`/`.so.0` 链接名）、`src/biu_rt/startup.h` 与 `src/biu_rt/runtime.h` 安装到 `${CMAKE_INSTALL_INCLUDEDIR}/mobius`；不安装测试目标。执行 `cmake --install <build> --prefix <tmp>` 与 `DESTDIR=<staging>`，检查文件清单、库链接名及测试/源码文件未进入安装树。
- [x] 1.2 新增 runtime 路径解析层，并在 `native_backend.cpp` 与 `jit_backend.cpp` 中替换对编译时源码/构建目录常量的直接使用：配置时记录构建树中 `biu` 的路径和构建用 runtime 目录，运行时按 `/proc/self/exe` 区分构建树与安装布局；安装布局下定位 `<prefix>/<includedir>/mobius` 与 `<prefix>/<libdir>`，资源缺失时报告可操作路径错误。验证构建树中的 `build/biu build` 与 `build/biu run` 仍成功。
- [x] 1.3 为 runtime 路径解析添加单元测试，覆盖构建树模式、安装 prefix 模式、缺失文件/错误路径和符号链接后的可执行文件路径；将测试纳入现有 `unit_test`，运行相关 CTest 用例通过。
- [x] 1.4 为安装后的 `biu` 配置 RPATH/RUNPATH：包含安装 prefix 内库目录的 `$ORIGIN` 相对路径，并保留链接路径中的 MLIR/LLVM 运行时目录；执行安装后用 `readelf -d` 确认能解析 `libbiu_rt.so.0` 与 `libMLIR.so.20.1`，并从临时 prefix 运行安装后的 `biu` 完成 `build`、`build -g` 与 `run`。
- [x] 1.5 新增或补充安装文档（`docs/packaging.md`）：记录 `cmake --install`、prefix/`DESTDIR` 用法、安装文件布局、非标准 prefix 与除源码树运行的验证方式；在 `docs/PROJECT_OVERVIEW.md` 的构建章节加入链接，并按文档命令核对安装树。

## 2. Debian 包配置

- [x] 2.1 添加 CPack DEB 配置：默认生成器 `DEB`、打包安装前缀 `/usr`、包名 `mobius`、版本取项目版本（当前 `0.1.0`）、架构 `amd64`、维护者 `azurity <12014505+azurity@users.noreply.github.com>`、包描述与 `devel` 分类、Debian 标准文件名 `DEB-DEFAULT`。执行 `cpack -G DEB` 生成 `mobius_0.1.0_amd64.deb`，并用 `dpkg-deb --info` 核对包名、版本、架构、维护者和描述。
- [x] 2.2 配置 Debian 依赖：启用 CPack 的 `dpkg-shlibdeps` 自动依赖，并显式补充 `gcc`、`libc6-dev` 和 `libmimalloc2.0`；检查最终 `dpkg-deb --info` 的 `Depends` 包含 `libmlir-20`、`libllvm20`、运行时共享库与 C 工具链/libc 开发文件，且不包含 VSCode/CodeLLDB。若 `dpkg-shlibdeps` 未解析到 MLIR/LLVM 包，显式固定相应依赖并重新验证。
- [x] 2.3 检查生成的包内容：用 `dpkg-deb --contents` 确认包含 `/usr/bin/biu`、`libbiu_rt.so*` 链接与 `/usr/include/mobius/startup.h`、`runtime.h`，不包含测试程序或 VSCode/LLDB 资源；确认没有引入 LICENSE 或误导性的版权/许可证声明。
- [x] 2.4 在 `docs/packaging.md` 增加 DEB 章节，说明 `cpack -G DEB`、Ubuntu 22.04 amd64 与 LLVM/MLIR 20 依赖、C 工具链依赖、无 LICENSE 的分发边界和包验证命令；更新 `docs/PROJECT_OVERVIEW.md` 的打包命令与 `docs/roadmap.md` 对应记录，并按文档生成和检查包。

## 3. Release 构建正确性

- [x] 3.1 修复 `src/biuc/mlir_util.hpp` 中 `irCallTyped` 的 `TypeRange` 悬空生命周期：结果类型保存在生存期覆盖 `LLVM::CallOp` 创建的显式局部数组中，再用 `ArrayRef` 构造 `TypeRange`。在 Release 下复验 `Def.MlirStructure`、`Cli.BuildUncaughtException` 与 CLI `biu build` 生成合法 MLIR，确认不再出现 `!builtin<>` 或未注册 `llvm.call`。
- [x] 3.2 调整 `test/lldb_plugin_test.py` 的“非 Mobius 帧”场景：不再固定选择 Release 下会被内联的静态 `run_module_impl`，改选稳定存在的导出 C 帧 `biu_runtime_run_module_with_args`；在 Debug 与 Release 下分别运行 `lldb_plugin_test`，确认该错误分支通过。
- [x] 3.3 在独立的 Release 构建目录重新配置并构建，运行完整 CTest（含新增路径解析用例与 Release MLIR 回归），再验证构建树中的 `biu build`/`biu run` 无回归。

## 4. 集成验证

- [x] 4.1 从全新 Release 构建执行 `cmake --install` 到临时 prefix，确认安装后的 `biu` 使用安装树中的 runtime，完成普通构建、`-g` 构建和 `run`，并用 `ldd` 或路径检查确认生成物加载安装 prefix 下的 `libbiu_rt`。
- [x] 4.2 将 `cpack -G DEB` 生成的包解包到隔离目录（或干净容器），在满足依赖的 Ubuntu 22.04 amd64 环境运行解包后的 `bin/biu` 完成 `.biu` 构建与运行，确认不依赖源码树，并检查包依赖与文件清单符合规格。

## Workflow follow-up

- 实现与验证完成后按项目流程审阅并归档本 change。
