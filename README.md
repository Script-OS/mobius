# Mobius

[![Build and Test](https://github.com/Script-OS/mobius/actions/workflows/build-and-test.yml/badge.svg?branch=master)](https://github.com/Script-OS/mobius/actions/workflows/build-and-test.yml)
[![Deploy Language Reference](https://github.com/Script-OS/mobius/actions/workflows/deploy-language-reference.yml/badge.svg?branch=master)](https://github.com/Script-OS/mobius/actions/workflows/deploy-language-reference.yml)

Mobius 是一个以 `.biu` 为源文件的编程语言实现项目，当前版本 **0.1.0**（开发中）。仓库包含 C++20 编译器前端、MLIR 20 中间表示与原生构建后端、C 运行时、CLI、语言服务器、VSCode 扩展和 LLDB 调试插件。

- 语言参考（GitHub Pages）：<https://script-os.github.io/mobius/>
- 仓库：<https://github.com/Script-OS/mobius>
- 许可：[MIT License](LICENSE)

## 当前能力与边界

- **编译器与语言实现**：`.biu` 源文件经词法分析、语法解析、语义检查/转换、`$IR` 与 MLIR 生成，最终由 `biu build` 构建为原生可执行文件；`biu run` 提供 JIT 运行路径。语言前端、宏语句、表达式、控制流、声明、模块/import、内置类型和异常处理等按模块逐步实现，**当前完成度与已知限制以语言参考和 [路线图](docs/roadmap.md) 为准**。
- **运行时**：`libbiu_rt` 提供 GC、类型系统、内置类型与容器、异常、调试元数据和原生/JIT 执行支持。
- **CLI**：`biu` 提供 `pkg init`、`build`、`run`、`fmt` 和 `ls` 子命令；`biu ls` 通过 stdio 提供语言服务器能力。详细接口见 [CLI 文档](docs/cli.md)。
- **编辑器与调试工具**：`tools/vscode` 提供 VSCode 扩展（TextMate 高亮、语言配置、`biu ls` 客户端、构建/运行/调试入口和调试视图）；`tools/lldb` 提供 `biu_lldb.py` 与 `biu_codelldb_ui.py`。调试功能需要 CodeLLDB（可选依赖），纯语言支持不需要。
- **语言参考**：位于 `language-reference/`，由 mdBook 与 Pagefind 构建；在线版本见 <https://script-os.github.io/mobius/>。

> Mobius 仍处于早期开发阶段。未实现、实验性或留空能力集中收录于 [路线图](docs/roadmap.md) 和语言参考的“实现状态与未覆盖特性”附录，不应视为稳定功能。

## 环境要求

主 CI 的 C++ 任务在 Ubuntu 24.04 runner 上使用 `ubuntu:22.04` 容器，目标发行环境为 Ubuntu 22.04 amd64。

### C++ 构建

- CMake ≥ 3.30（CI 固定 3.31.10）
- GCC 13（`gcc-13` / `g++-13`）、Ninja、Python 3
- LLVM/MLIR 20（`llvm-20-dev`、`libmlir-20-dev`、`mlir-20-tools`、`lldb-20`；默认 `MLIR_ROOT=/usr/lib/llvm-20`）
- PCRE2、yaml-cpp 0.7、GMP 开发包，以及 mimalloc 2.1.1（CI 从固定标签构建安装到 `/usr/local`；头文件由 Ubuntu 的 `libmimalloc-dev` 提供）
- `dpkg-dev`（`dpkg-deb` / `dpkg-shlibdeps`）与 `file`：CPack Debian 打包所需
- Catch2 v3.14.0、argparse v3.1
- Git（CMake `FetchContent` 首次配置会获取 `lsp-framework`，需要网络）

### VSCode 扩展、语言参考

- Node.js 24 与 npm（VSCode 扩展测试/打包和语言参考 Pagefind 构建）
- mdBook v0.4.18（语言参考构建）
- Python 3（语言参考本地预览；CTest 的 Python 调试 UI/LLDB 插件测试）
- VSCode `^1.140.0`；调试需要 CodeLLDB（当前验证 1.12.1），语言功能不需要

## 构建与测试

推荐使用独立的 Release 构建目录：

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc-13 -DCMAKE_CXX_COMPILER=g++-13
cmake --build build-release
ctest --test-dir build-release --output-on-failure
```

`ctest` 会注册并运行 Catch2 单元测试、MLIR 冒烟/生成测试、Python 调试 UI 测试和 LLDB 插件测试；环境中缺少 Python 或 LLDB 时，对应测试不会注册。首次 CMake 配置需要网络下载 `lsp-framework`。

## 安装与打包

```bash
cmake --install build-release --prefix "$HOME/.local/opt/mobius"
(cd build-release && cpack -G DEB)
```

安装布局、运行时自包含和 Debian 包检查见 [docs/packaging.md](docs/packaging.md)。CI 中的安装树 tar.gz 使用 `DESTDIR` + `--prefix /usr` 生成，`.deb` 由现有 CPack 配置生成。

## 工具与调试

### VSCode 扩展

在仓库根目录执行：

```bash
npm --prefix tools/vscode ci
npm --prefix tools/vscode test
npm --prefix tools/vscode run package
```

`npm run package` 生成 `tools/vscode/mobius-language-0.1.0.vsix`。调试入口需要安装 CodeLLDB，语言高亮、语言服务器和构建/运行命令不依赖 CodeLLDB。完整说明见 [tools/vscode/README.md](tools/vscode/README.md)。

### LLDB 插件

`tools/lldb/biu_lldb.py` 为 LLDB 提供 Mobius 语言层变量与调用栈查看命令；`biu_codelldb_ui.py` 为 VSCode 调试视图提供只读桥接。使用方法、支持范围和限制见 [tools/lldb/README.md](tools/lldb/README.md)。

## 语言参考

- 在线版本（GitHub Pages）：<https://script-os.github.io/mobius/>
- 源码目录：`language-reference/src/`
- 本地构建与预览：

```bash
npm --prefix language-reference ci
npm --prefix language-reference run build
python3 -m http.server 8000 --directory language-reference/book
```

语言参考构建需要 mdBook v0.4.18 与 Node.js 24。生成物 `language-reference/book/` 和 `node_modules/` 已被版本控制忽略；GitHub Pages 的触发方式与仓库前置设置见 [language-reference/README.md](language-reference/README.md)。

## 文档入口

- [项目全景概览](docs/PROJECT_OVERVIEW.md)：架构、模块、实现状态与构建系统
- [路线图](docs/roadmap.md)：未处理/留空事项总表
- [CLI 文档](docs/cli.md)
- [安装与打包](docs/packaging.md)
- [VSCode 扩展](tools/vscode/README.md)
- [LLDB 插件](tools/lldb/README.md)
- [语言参考](language-reference/README.md)
- [调试](docs/debugging.md)

## CI 与构建产物

仓库包含两个 GitHub Actions 工作流：

- [Build and Test](.github/workflows/build-and-test.yml)：在 `master` push、目标为 `master` 的 pull request 和 `workflow_dispatch` 上运行。`build` job 在 `ubuntu:22.04` 容器中构建/测试 C++ 并生成安装包；`vscode` job 独立运行扩展测试、VSIX 打包和 LLDB 插件归档。
- [Deploy Language Reference](.github/workflows/deploy-language-reference.yml)：在 `master` 上语言参考或该工作流变更时运行，也支持 `workflow_dispatch`；构建 mdBook + Pagefind 站点并部署到 GitHub Pages。仓库 Settings → Pages 的 Source 必须设为 **GitHub Actions**。

`Build and Test` 上传三个 Actions run artifact（保留 30 天）：

| Artifact | 内容 |
|---|---|
| `mobius-linux-x86_64` | `mobius-0.1.0-linux-x86_64.tar.gz` 与 `mobius_0.1.0_amd64.deb` |
| `mobius-lldb-plugin` | `mobius-lldb-plugin-0.1.0.tar.gz`，含 `biu_lldb.py`、`biu_codelldb_ui.py` 和插件 README |
| `mobius-vscode` | `mobius-language-0.1.0.vsix` |

这些产物只作为 GitHub Actions run artifacts 提供，不会创建 GitHub Release，也不会发布到 VSCode Marketplace。CI 不依赖宿主预装的 C++ 依赖，而是在 Ubuntu 22.04 容器中安装上述固定版本依赖。

## 许可证

本项目采用 [MIT License](LICENSE)，版权声明为 `Copyright (c) 2026 Script-OS`。
