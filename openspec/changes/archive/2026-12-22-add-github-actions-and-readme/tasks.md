# Tasks

## 1. 主 CI 工作流

- [x] 1.1 创建 `.github/workflows/build-and-test.yml` 的触发器、权限和 job 骨架：工作流名为 `Build and Test`，在 `master` push、目标分支为 `master` 的 `pull_request` 和 `workflow_dispatch` 运行；设置 `permissions: contents: read`；包含 `build`（`runs-on: ubuntu-24.04`、`container: ubuntu:22.04`（`options: --cap-add=SYS_PTRACE --security-opt seccomp=unconfined`））与 `vscode`（`runs-on: ubuntu-24.04`）两个独立 job，使用 design 固定的 actions 主版本（checkout@v7、setup-node@v7）。验证：用 PyYAML 解析两个 workflow 或运行 `actionlint`，确认触发器、job 名称、容器镜像和权限符合 spec，且 PR 运行不包含 Pages/Release 写权限。
- [x] 1.2 在 `build` job 中实现 Ubuntu 22.04 容器准备与 C++ 依赖安装：在 checkout 前安装 `git`、`ca-certificates`、`curl`、`wget`、`lsb-release`、`software-properties-common`、`gnupg` 等容器基础工具；checkout 后安装 `build-essential`、GCC 13（Ubuntu toolchain 源）、CMake 3.31.10（通过 `python3 -m pip`，避免使用 Ubuntu 22.04 自带的旧 CMake）、Ninja、Python 3、`python3-pip`、`dpkg-dev`、`file`、PCRE2、yaml-cpp、`libmimalloc-dev`（头文件）、GMP 开发包；通过 apt.llvm.org 安装 LLVM/MLIR 20（`llvm-20-dev`、`libmlir-20-dev`、`mlir-20-tools`、`lldb-20`）；从固定标签构建安装 Catch2 v3.14.0、argparse v3.1 与 mimalloc v2.1.1（共享库安装到 `/usr/local` 并运行 `ldconfig`），并配置 Git URL 重写（`git@github.com:` → HTTPS）以获取 `lsp-framework` 的测试子模块。验证：检查 workflow 中所有依赖步骤和固定版本存在；在本地 Ubuntu 22.04 容器中执行相同依赖安装，确认 `cmake --version >= 3.30`、`gcc-13 --version`、`cc --version`、`llvm-config-20 --version`、`lldb-20 --version` 以及 `find_package` 所需的 Catch2/argparse/yaml-cpp/LLVM 配置可用；另确认运行时解析到 `/usr/local` 的 mimalloc 2.1.1。
- [x] 1.3 在 `build` job 中实现 C++ 构建、测试和打包：以 Release 和 `gcc-13`/`g++-13` 配置 Ninja 构建目录，构建全部目标，运行完整 CTest；随后以 `DESTDIR` + `--prefix /usr` 生成安装树 tar.gz，并用现有 `cpack -G DEB` 生成 Debian 包，复制到统一 `dist/` 目录并检查缺失即失败。验证：在本地构建环境（或 1.2 的容器）执行相同命令，确认完整 CTest 通过、tar.gz 包含安装布局、`.deb` 可由 `dpkg-deb` 读取。
- [x] 1.4 在 `vscode` job 中实现 VSCode 扩展验证与工具产物：使用 Node 24 和 npm 缓存，执行 `npm --prefix tools/vscode ci`、`npm --prefix tools/vscode test`、`npm --prefix tools/vscode run package`；生成包含 `biu_lldb.py`、`biu_codelldb_ui.py` 和 `tools/lldb/README.md` 的版本化 LLDB 插件 tar.gz，并把 VSIX 复制到统一 `dist/`。验证：运行上述 npm 命令确认测试与打包通过，检查生成的 VSIX 和 LLDB 插件 tar 包内容完整。
- [x] 1.5 在 `build` 和 `vscode` job 中加入 Actions artifacts 上传：`mobius-linux-x86_64` 包含安装树 tar.gz 与 `.deb`，`mobius-lldb-plugin` 包含 LLDB 插件包，`mobius-vscode` 包含 `.vsix`；使用 `actions/upload-artifact@v7`，设置 `if-no-files-found: error` 和 30 天保留期。验证：解析 workflow 确认 artifact 名称、路径和失败策略正确，三个 artifact 覆盖用户要求的全部产物，且工作流不创建 GitHub Release。

## 2. 语言参考 GitHub Pages 部署

- [x] 2.1 创建 `.github/workflows/deploy-language-reference.yml`：工作流名为 `Deploy Language Reference`，在 `master` push 且 `language-reference/**` 或该 workflow 变更时运行，并支持 `workflow_dispatch`；工作流权限为 `contents: read`、`pages: write`、`id-token: write`，Pages `concurrency` 不取消进行中的部署。`build` job 使用 Node 24、npm 缓存、mdBook v0.4.18 官方 Linux 发布包，执行 `npm --prefix language-reference ci` 与 `npm --prefix language-reference run build`，再用 `actions/configure-pages@v6`、`actions/upload-pages-artifact@v5` 上传 `language-reference/book`；`deploy` job 设置 `needs: build`、`environment: github-pages` 并使用 `actions/deploy-pages@v5`。验证：解析 YAML/运行 `actionlint`，检查触发器、路径过滤、权限和 job 依赖；在本地执行语言参考构建，确认 `language-reference/book/index.html` 与 Pagefind 索引存在。
- [x] 2.2 更新 `language-reference/README.md` 增加 GitHub Pages 部署说明：说明 master 自动部署、手动 `workflow_dispatch`、仓库 Settings → Pages 必须把 Source 设为 GitHub Actions，以及生成物不入库。验证：逐项检查说明与 workflow 行为一致，确认本地构建后 `git status` 不出现 `language-reference/book/` 和 `node_modules/`。

## 3. 根 README

- [x] 3.1 创建仓库根 `README.md`（简体中文）：包含项目简介与 0.1.0 版本、主要语言/编译器/运行时/工具能力、Ubuntu 22.04 构建环境与依赖（CMake ≥ 3.30、GCC 13、LLVM/MLIR 20、Catch2、argparse 等）、Node.js 24 与 mdBook 0.4.18（语言参考和 VSCode 扩展）、CMake 配置/构建/测试命令、安装与打包链接、语言参考 Pages 入口和本地构建命令、`docs/PROJECT_OVERVIEW.md` 与 `tools/vscode` / `tools/lldb` 文档入口、CI 工作流及三个 artifact 说明、MIT 许可证与版权信息；可包含 CI 状态徽章。验证：检查所有相对链接目标存在、命令与仓库脚本/CMake 入口一致、Pages 地址使用仓库默认项目站点 URL，且没有把未实现能力写为可用。

## 4. 集成验证

- [x] 4.1 静态验证两个 GitHub Actions 工作流：运行 `actionlint`（可用本地二进制或官方容器）或等价的 YAML/Actions 表达式检查，确认没有语法错误、无效 action 版本、容器 job 配置错误、权限缺失或 `/` 路径错误。
- [x] 4.2 在本地用 `ubuntu:22.04` 容器（与 workflow 相同的 `--cap-add=SYS_PTRACE --security-opt seccomp=unconfined` 权限）执行 1.2/1.3 的依赖安装、C++ 配置、完整构建、CTest、安装树和 `.deb` 生成命令，确认 CI 环境不是依赖宿主预装依赖才能通过；检查 CTest 注册并运行了 `lldb_plugin_test` 与 `vscode_debug_ui_test`，并检查生成的 tar.gz 与 `.deb`。
- [x] 4.3 在本地运行 `npm --prefix tools/vscode ci`、`npm --prefix tools/vscode test`、`npm --prefix tools/vscode run package`、LLDB 插件归档和 `npm --prefix language-reference run build`，确认 VSCode 扩展、LLDB 插件包和语言参考构建产物均成功生成；再按 README 和 workflow 交叉检查 GitHub Actions 产物路径、名称与文档说明。
- [x] 4.4 运行 `openspec validate add-github-actions-and-readme --strict`，确认 proposal、specs、design、tasks 通过严格校验；检查 Git 工作区没有提交生成站点、`node_modules`、VSIX 或测试构建产物。

## Workflow follow-up

- 合并后把仓库 Settings → Pages 的 Source 设置为 GitHub Actions，并推送到 `master` 或手动触发两个 workflow，验证主 CI 的完整测试、Artifacts 下载和语言参考 Pages 部署。
- 实现完成后使用 `openspec-verify-change` 核对实现与 specs、design、tasks 的一致性，审查通过后再归档本变更。
