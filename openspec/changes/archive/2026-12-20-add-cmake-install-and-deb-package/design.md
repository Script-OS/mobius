# Design

## Context

- 根 `CMakeLists.txt` 已定义 `compiler`（输出名 `biu`）和 `biu_rt`（共享库，VERSION 0.1.0、SOVERSION 0），并调用 `include(CPack)`，但没有任何 `install()` 规则；现有 CPack 只能生成空内容的归档。
- `biu` 把运行时路径编译成常量：`native_backend.cpp` 使用 `BIU_RT_INCLUDE_DIR` 编译生成的 C 启动文件，并在 `BIU_RT_LIBRARY_DIR` 下检查/链接 `libbiu_rt.so`；`jit_backend.cpp` 从同一库目录加载 `libbiu_rt.so`。生成的 C 只包含 `startup.h`，而 `startup.h` 只再包含 `runtime.h`。
- 当前构建产物的 RUNPATH 包含构建目录和 `/usr/lib/llvm-20/lib`。MLIR 20 的库位于 `/usr/lib/llvm-20/lib`，未登记到 ldconfig；安装时若裸用 CMake 默认行为去掉 RPATH，安装后的 `biu` 会找不到 `libMLIR`。
- 目标环境为 Ubuntu 22.04 amd64，使用当前系统的 LLVM/MLIR 20 包；`biu build` 在运行期还会调用系统 `cc` 和 libc 开发文件。仓库没有 LICENSE 文件，当前 git 身份可作为包维护者元数据。参见 `proposal.md` 和 `specs/distribution-packaging/spec.md`。

## Goals / Non-Goals

**Goals:**

- 通过 `cmake --install` 生成可运行的 prefix 安装树，且安装后的 `biu` 不依赖源码树或构建目录。
- 通过 `cpack -G DEB` 生成针对 Ubuntu 22.04 amd64 的可安装 `mobius` 包。
- 让构建树中的开发/测试工作流、现有 CLI 和生成的原生程序行为保持不变。

**Non-Goals:**

- 不拆分独立 `-dev` 包、公开 C/C++ 开发 API 或 CMake package export。
- 不打包 VSCode 扩展、VSIX、LLDB 插件或 CodeLLDB 依赖。
- 不提供 RPM、AppImage、Flatpak、源码包、跨发行版/交叉编译或 Debian 政策级 lint 认证。
- 不新增 LICENSE/版权文件，不改变包名或项目版本来源。
- 不把所有 runtime 内部头文件作为公共头文件安装。

## Decisions

### 1. 使用 GNUInstallDirs 的安装布局

引入 `GNUInstallDirs`，按 prefix 安装：

- `compiler`：`${CMAKE_INSTALL_BINDIR}/biu`。
- `biu_rt`：`${CMAKE_INSTALL_LIBDIR}/libbiu_rt.so*`。安装规则使用 CMake 共享库目标的默认版本/链接名行为，保留 `libbiu_rt.so` 链接名，因为 `biu build` 以 `-lbiu_rt` 链接生成程序，JIT 也按该名称加载。
- 生成 C 所需头文件：`${CMAKE_INSTALL_INCLUDEDIR}/mobius/startup.h` 与 `runtime.h`。当前生成模板只包含这两个头文件；其他 runtime 内部头文件不安装，避免无意中把它变成公开开发接口。
- 不安装 `unit_test`、测试辅助程序、构建目录内容或 `tools/vscode` 资源。

CMake 默认 prefix 保持项目现有行为，打包时由 CPack 将安装前缀设为 `/usr`。安装后的路径定位不依赖配置时写死的绝对 prefix，因而 `cmake --install --prefix <dir>` 也能工作。

### 2. 安装后的 runtime 路径解析使用可执行文件位置

新增一个供 `native_backend` 和 `jit_backend` 共用的 runtime 路径解析层。它根据运行时实际可执行文件位置解析已安装 prefix，再定位 `<prefix>/<includedir>/mobius` 与 `<prefix>/<libdir>`；在 Linux 上可从 `/proc/self/exe` 取得规范可执行路径（符号链接会先解析）。解析结果优先用于已安装的布局。

构建树和安装树必须明确区分：配置时记录构建树中 `biu` 的位置及其源码头文件/构建库目录。运行时若当前可执行文件就是构建树中的二进制，则沿用现有构建路径；否则按安装布局解析，并在缺少安装资源时给出可操作错误，避免把开发机器上的源码树路径误用为运行时依赖。

没有采用“把 `CMAKE_INSTALL_PREFIX` 写死进二进制”的方案：CPack 的 `/usr` 前缀、CMake 默认 `/usr/local` 前缀以及 `cmake --install --prefix` 都可能不同，固定绝对路径会导致同一个二进制的路径失效。

### 3. 安装 RPATH 保留依赖搜索路径

安装后的 `biu` 需要同时找到：

- 同一安装 prefix 中的 `libbiu_rt.so.0`（非标准 prefix 时默认 loader 搜索不到）；
- 不在 ldconfig 中的 `/usr/lib/llvm-20/lib` 下的 `libMLIR.so.20.1`。

因此为安装后的编译器保留链接时库路径，并加入 `$ORIGIN/../<libdir>` 形式的安装前缀内库路径；不修改系统 `/etc/ld.so.conf`。安装后通过 `readelf -d` 验证 RUNPATH 同时覆盖这两个来源。生成的 Mobius 原生程序仍由编译器按解析出的 runtime 库目录写入 rpath，行为不变。

### 4. CPack DEB 配置与元数据

在 CMake 中加入 CPack DEB 配置（可以放入独立 `cmake/MobiusPackaging.cmake` 以保持根文件简洁）：

- 默认生成器设为 `DEB`，打包安装前缀 `/usr`，包文件使用 Debian 标准命名 `DEB-DEFAULT`，产出 `mobius_<version>_<arch>.deb`。
- 包名取 `mobius`，版本取 `project(VERSION)`，当前为 `0.1.0`；架构由目标系统导出为 `amd64`。
- 维护者使用当前 git 身份 `azurity <12014505+azurity@users.noreply.github.com>`，作为可配置的 CMake 元数据保存，不在构建时查询 git，避免依赖构建机器状态；描述使用项目/编译器的简短说明。
- 依赖用 CPack 的 `dpkg-shlibdeps` 生成 ELF 共享库依赖，并显式补充非 ELF 依赖：`gcc` 与 `libc6-dev`（`biu build` 运行期调用 `cc` 并需要 libc 头文件）。当前环境的 `libmimalloc.so.2` 可来自未登记的 `/usr/local/lib`，因此显式声明 `libmimalloc2.0`；最终检查生成的 `Depends` 是否包含 `libmlir-20`、`libllvm20` 等实际解析到的包，必要时固定这些包名。
- 不设置或伪造项目许可证，也不新增 LICENSE 文件。`CPACK_RESOURCE_FILE_LICENSE` 不用于声称项目采用 CMake 的通用许可证；包检查时确认没有误导性的许可证声明。
- 选择 CPack DEB 而不是 debhelper：当前目标是单一核心二进制包，直接复用 CMake 安装树即可；不引入 `debian/` 控制文件、源码包和维护者脚本的额外政策合规工作。

### 5. 打包与验证流程

- 打包使用独立的 Release 构建目录（`-DCMAKE_BUILD_TYPE=Release`），以减小调试符号体积；不改变 CMake 的默认构建类型。
- 先运行现有构建树测试，再安装到临时 prefix；在临时安装环境中执行 `biu --version`、`biu build`（含 `-g`）和 `biu run`，确认生成的头文件、库和原生程序都来自安装树。
- 用 `cpack -G DEB` 生成包，检查 `dpkg-deb --info` 的包名、版本、架构、维护者、描述和依赖，以及 `dpkg-deb --contents` 的文件清单；必要时在隔离的根目录/容器中解包并运行安装后的 `biu`，避免源码树路径掩盖缺失资源。
- 文档记录 `cmake --install`、`cpack -G DEB`、Ubuntu 22.04/amd64 限制、LLVM/MLIR 20 与 C 工具链依赖，以及验证命令。

### 6. Release 打包基线的必要修复

完成打包配置后，Release 构建的全量 CTest 有 233/997 个失败（同一源码的 Debug 构建 997/997 通过）：生成的 MLIR 中 `llvm.call` 结果类型显示为 `!builtin<>`，部分操作以未注册/通用形式打印，随后在 JIT、CLI 构建和 MLIR 结构测试中解析/验证失败。

根因在 `irCallTyped`：`mlir::TypeRange results = resultType ? mlir::TypeRange{resultType} : mlir::TypeRange{}` 中的花括号构造会产生临时 `initializer_list`，`TypeRange` 只保存该临时数组的指针；该局部变量在下一语句使用前临时数组已销毁。Debug 构建未复用这块栈内存时偶然得到正确结果，Release 构建复用后暴露为悬空类型/未注册操作。最小独立探针确认：把 `TypeRange{...}` 直接作为完整表达式参数传给 builder 调用是安全的，存入局部变量再跨语句使用才会产生该问题。

修复方式是把单元素结果类型保存在生存期覆盖 `builder.create<mlir::LLVM::CallOp>` 的显式局部数组中，再用 `llvm::ArrayRef` 构造 `TypeRange`。该修复不改变语言语义或生成 IR 的结构，只消除悬空引用；由于 Release 是本 change 的打包基线，它是 Release 交付的前提，并通过目标 Release 用例与完整 CTest 验证。

Release 全量测试还暴露了 `test/lldb_plugin_test.py` 的一处测试假设：该用例固定选择静态 `run_module_impl` 作为“非 Mobius 帧”，但 Release 优化会让该静态函数内联，栈上不再有独立帧。测试改为选择稳定导出的 `biu_runtime_run_module_with_args`，仍覆盖 `biu vars` 对非 Mobius 帧的错误路径；插件与产品行为不变。

## Risks / Trade-offs

- [安装后的 `biu` 依赖目标系统的 MLIR/LLVM 20 安装位置] → 安装 RPATH 保留链接路径；文档明确 Ubuntu 22.04 amd64 和 LLVM 20 依赖，并通过 `readelf`/安装后运行验证。
- [`dpkg-shlibdeps` 可能漏掉来自 `/usr/local/lib` 的 mimalloc 或本地 `libbiu_rt`] → 显式补充 `libmimalloc2.0` 和 C 工具链/libc 开发依赖，检查最终 `Depends`，不把本地 libbiu_rt 误报为外部依赖。
- [运行时路径解析可能破坏构建树测试或误用源码树] → 以构建树中 `biu` 的实际可执行路径区分两种模式，并为本机/安装两种解析添加单元测试与安装后 smoke 验证。
- [Debian 政策层面的缺项：没有 LICENSE/copyright、未提供源码包、不属于 Debian 仓库] → 本 change 明确只生成内部可安装二进制包；若面向公开分发，再单独决定许可证和源码包策略，不伪造许可信息。
- [安装后的包在自定义 prefix 或移动后可能找不到库] → 通过可执行文件位置解析安装资源，并在安装 smoke 中验证非默认 prefix；标准交付仍以 `/usr` 包为准。
- [运行时头文件只安装生成程序所需的两个] → 若后续生成代码引入新的头文件依赖，必须同步安装并增加安装后构建测试，避免只在本机源码树中通过。

## Migration Plan

- 先加入安装规则和 runtime 路径解析，再配置 CPack DEB 元数据与依赖，最后补文档与安装/打包验证。
- 构建树目标保持原路径和行为；回滚时移除安装/CPack 配置及路径解析层即可恢复原状态，不涉及数据或格式迁移。
