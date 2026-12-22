# Design

## Context

动机见 `proposal.md`；行为契约见 `continuous-integration`、`language-reference` 和 `project-readme` 三个 delta spec。

当前仓库的约束：

- 仓库没有 `.github/` 工作流，也没有根目录 `README.md`；`origin` 为 `https://github.com/Script-OS/mobius.git`，默认分支为 `master`。
- 构建与测试入口已经存在：CMake ≥ 3.30、Ninja、GCC 13、LLVM/MLIR 20、GCC 工具链依赖、Catch2 3 与 argparse；完整 CTest 当前包含 1088 个用例，另有 VSCode 扩展的独立 npm 测试。
- 现有发行打包目标是 Ubuntu 22.04 amd64，CPack 生成 `mobius_<version>_amd64.deb`；CMake 安装树包含 `biu`、`libbiu_rt`、runtime 头文件和许可证。
- `tools/lldb` 提供 `biu_lldb.py` 与 `biu_codelldb_ui.py`；`tools/vscode` 通过 `npm run build` / `npm run package` 生成 `.vsix`，并把 LLDB 插件复制进扩展资源。
- 语言参考使用 mdBook v0.4.18 与 Pagefind 1.6.0 构建，输出目录 `language-reference/book/` 被版本控制忽略。
- GitHub 已宣布 Ubuntu 22.04 runner 进入弃用期并将在 2027-04-17 停止支持；如果直接把 C++ 任务绑定到 `ubuntu-22.04` runner，CI 会面临运行器退役风险。

## Goals / Non-Goals

**Goals:**

- 在 `master` push、面向 `master` 的 PR 和手动触发时自动验证 C++ 编译/运行时/MLIR/LLDB 测试以及 VSCode 扩展测试、构建。
- 每次成功运行都产生明确、可下载的 Actions artifacts：安装树 tar.gz、Debian `.deb`、LLDB 插件包和 VSCode `.vsix`。
- 用独立工作流构建并发布语言参考到 GitHub Pages，且保持语言参考构建不依赖 CMake/`biu`。
- 增加简体中文根 README，作为项目、构建、文档、语言参考和产物的入口。
- 保持发行目标 Ubuntu 22.04 amd64 与现有 Debian 包语义不变。

**Non-Goals:**

- 不修改编译器、运行时、语言语义、CMake 构建逻辑、CPack 元数据或 VSCode/LLDB 功能行为。
- 不创建 GitHub Release，不发布 VSCode Marketplace，不推送容器镜像。
- 不在主 CI 中部署语言参考；Pages 部署只由独立工作流负责。
- 不新增 CI 专用构建脚本、不改变 `language-reference/src/` 正文。
- 不把 `language-reference/book/` 或 `tools/vscode` 生成的产物提交到版本库。

## Decisions

### 1. 使用两个独立工作流

新增：

- `.github/workflows/build-and-test.yml`：`push` 到 `master`、`pull_request` 目标为 `master`、`workflow_dispatch`；包含 `build`（C++ 构建/测试/安装包）和 `vscode`（扩展测试/VSIX、LLDB 插件包）两个独立 job。
- `.github/workflows/deploy-language-reference.yml`：`push` 到 `master` 且 `language-reference/**` 或该工作流变更、`workflow_dispatch`；包含 `build` 和 `deploy` 两个 job。

主工作流和部署工作流分离，使 PR 不会触发部署，也让 Docs 构建失败不会阻塞编译器的错误定位。PR 验证使用 `pull_request` 而不是 `pull_request_target`，不授予额外写权限。

### 2. C++ 任务用 Ubuntu 22.04 容器承载在受支持 runner 上

`build` job 设置 `runs-on: ubuntu-24.04` 和 `container: ubuntu:22.04`。这样既保留 `.deb` 与现有 Ubuntu 22.04 发行目标的一致性，又不依赖正在弃用的 `ubuntu-22.04` runner。容器在无特权 Docker 默认配置下会阻止 `personality`/ptrace，导致 `lldb_plugin_test` 无法启动被调试程序；因此为该 job 的容器增加 `options: --cap-add=SYS_PTRACE --security-opt seccomp=unconfined`，权限只作用于本次 GitHub 托管 runner 的临时容器。容器内提前安装 `git`、CA 证书等基础工具，再执行 checkout；其余依赖在 checkout 后安装。

依赖策略：

- 清理并安装基础工具：`build-essential`、GCC 13（Ubuntu 工具链源）、CMake 3.31.10（通过 `python3 -m pip` 安装，Ubuntu 22.04 自带 CMake 低于项目最低要求）、Ninja、PCRE2、yaml-cpp、`libmimalloc-dev`（头文件）、GMP、Python 3、`python3-pip`、`dpkg-dev`、`file`（CPack shlibdeps 需要）。
- 通过 apt.llvm.org 安装 LLVM/MLIR 20（含 `llvm-20-dev`、`libmlir-20-dev`、`mlir-20-tools`、`lldb-20`），使 CTest 的 MLIR 与 LLDB 测试真正运行。
- 从固定版本构建安装 Catch2 v3.14.0；从固定 `v3.1` 标签构建安装 argparse（`argparse::argparse` 配置目标）。
- 从固定 `v2.1.1` 标签构建安装 mimalloc 共享库到 `/usr/local` 并运行 `ldconfig`；Ubuntu 22.04 apt 的 `libmimalloc2.0` 2.0.5 会在容器中导致 GC/JIT 测试失败，而当前验证环境使用 `/usr/local` 的 2.1.1。`libmimalloc-dev` 仍从 apt 安装以提供 `<mimalloc.h>` 头文件。
- FetchContent 拉取的 `lsp-framework` 测试子模块使用 `git@github.com:` SSH URL（即使其测试构建关闭也会被拉取）；依赖步骤通过 `git config --global url."https://github.com/".insteadOf "git@github.com:"` 重写为 HTTPS，避免无 SSH 密钥的容器配置失败。
- 不在首版 CI 引入依赖缓存，避免缓存失效掩盖环境问题；Node 依赖使用 `actions/setup-node` 的 npm 缓存。

构建路径使用现有 `build-release` 约定：

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc-13 -DCMAKE_CXX_COMPILER=g++-13
cmake --build build-release
ctest --test-dir build-release --output-on-failure
```

测试完成后以 `DESTDIR` + `--prefix /usr` 生成安装树并打包，使用现有 `cpack -G DEB` 生成 `.deb`；不改变 CMake/CPack 配置。

### 3. Actions 产物分为三个稳定 artifact

- `mobius-linux-x86_64`：安装树 tar.gz（`usr/bin/biu`、`usr/lib/libbiu_rt*`、`usr/include/mobius/*.h`、`usr/share/doc/mobius/copyright`）与 CPack 生成的 `mobius_<version>_amd64.deb`。
- `mobius-lldb-plugin`：包含 `biu_lldb.py`、`biu_codelldb_ui.py` 和插件 README 的版本化 tar.gz。
- `mobius-vscode`：`npm run package` 生成的 `mobius-language-<version>.vsix`。

三个 artifact 使用 `actions/upload-artifact@v7` 上传，`if-no-files-found: error`，保留期 30 天。所有触发（包括 PR 和手动触发）都上传，方便审查 PR 的产物；产物不进入 GitHub Release。LLDB 插件包在 `vscode` job 中从源文件直接归档，因为它是 Python 文件、无需依赖 C++ 构建，也与扩展打包共享 checkout。C++ 任务只负责编译器/运行时/安装树/`.deb`。

### 4. VSCode 扩展验证使用独立 Node job

`vscode` job 使用 `ubuntu-24.04`、`actions/setup-node@v7`（Node 24）和锁定文件缓存，执行现有入口：

```bash
npm --prefix tools/vscode ci
npm --prefix tools/vscode test
npm --prefix tools/vscode run package
```

`npm run package` 已包含类型检查与构建，并调用 `vsce package` 生成 VSIX；不另写构建逻辑。LLDB 测试 `lldb_plugin_test` / `vscode_debug_ui_test` 仍由 C++ job 的 CTest 覆盖，VSCode job 负责 Node 测试和 VSIX/LLDB 插件归档。

### 5. 语言参考 Pages 工作流使用 build/deploy 双 job

触发条件为 `master` push 且变更路径包含 `language-reference/**` 或 `.github/workflows/deploy-language-reference.yml`，以及 `workflow_dispatch`。`build` job：

- 使用 `ubuntu-24.04`、Node 24、npm 缓存；
- 安装 mdBook v0.4.18（官方 Linux x86_64 发布包，避免从源码构建）；
- 执行 `npm --prefix language-reference ci` 与 `npm --prefix language-reference run build`；
- 使用 `actions/configure-pages@v6` 与 `actions/upload-pages-artifact@v5` 上传 `language-reference/book`。

`deploy` job 设置 `needs: build` 和 `environment: github-pages`，使用 `actions/deploy-pages@v5`。工作流级权限设置为 `contents: read`、`pages: write`、`id-token: write`，与 GitHub Pages 官方 actions 的权限要求一致；工作流设置 `concurrency: { group: pages, cancel-in-progress: false }`，避免并发部署互相取消。

GitHub Pages 的仓库设置需要人工把 Source 设为 GitHub Actions；实现时在 `language-reference/README.md` 记录这一前置条件和手动部署方式，不尝试由工作流修改仓库设置。

### 6. 根 README 作为入口而不复制实现文档

新增根 `README.md`（简体中文），包含：项目定位与当前版本、主要能力、环境要求、CMake 构建/测试命令、安装与打包链接、语言参考构建命令与 `https://script-os.github.io/mobius/` 入口、`docs/` 与 `tools/` 文档链接、CI 工作流与三个 artifact 的说明、MIT 许可证与版权信息。状态或限制性描述直接链接语言参考/实现文档，避免长期维护第二份完整规范。

README 可放 CI 状态徽章，但徽章只是入口装饰；核心要求是命令、链接和产物说明准确。`language-reference/README.md` 同步补充 Pages 部署章节和 Source 设置。

## Risks / Trade-offs

- [Ubuntu 22.04 runner 退役] → 不在 runner 标签上绑定 22.04，而是在受支持的 Ubuntu 24.04 runner 上使用 `ubuntu:22.04` 容器；同时记录容器内需要先安装 `git` 再 checkout。
- [LLDB 测试需要容器调试权限] → 在 build job 的 `ubuntu:22.04` 容器上显式设置 `--cap-add=SYS_PTRACE` 和 `--security-opt seccomp=unconfined`；这只影响临时 CI 容器，不改变本地构建或发行环境。
- [apt mimalloc 2.0.5 与验证环境不一致] → CI 从固定 `v2.1.1` 标签源码构建并安装 mimalloc 共享库到 `/usr/local`；Ubuntu 22.04 的 `libmimalloc-dev` 只提供头文件。CPack 的 `libmimalloc2.0` 依赖保持不变（本变更不修改打包元数据）。
- [apt.llvm.org 或 GitHub 源下载失败] → 固定 LLVM/MLIR 20、Catch2 v3.14.0、argparse v3.1 和 mdBook v0.4.18 版本；失败应在对应安装步骤清晰暴露，不静默跳过测试。
- [Catch2/argparse 每次源码构建耗时] → 首版优先保证环境可复现；后续如需要可增加按版本键控的缓存，不改变产物契约。
- [PR 也上传 artifacts 占用存储] → artifact 名称固定、保留 30 天；不在 PR 部署或发布，避免扩大权限边界。
- [仓库未把 Pages Source 设为 GitHub Actions 时部署失败] → 在 `language-reference/README.md` 和根 README 明确前置设置；部署 job 使用 `build` 依赖，构建失败不会进入部署。
- [README 与实现文档漂移] → README 只保留稳定入口与命令，具体语言/工具限制链接现有文档；实现任务包含链接与命令交叉检查。
- [Actions 主版本未来升级] → 当前实现固定官方 action 的现有主版本（checkout v7、setup-node v7、upload-artifact v7、configure-pages v6、upload-pages-artifact v5、deploy-pages v5）；后续升级应单独评审。

## Migration Plan

没有运行时、ABI、CLI 或持久化格式迁移。合并后：

1. 在仓库 Settings → Pages → Build and deployment 中将 Source 设置为 GitHub Actions（人工一次性操作）。
2. 推送到 `master` 触发主 CI 和语言参考部署；也可通过 `workflow_dispatch` 手动验证。
3. 从 Actions run 的 Artifacts 下载安装树 tar.gz、`.deb`、LLDB 插件包和 VSIX；从 Pages URL 访问语言参考。
4. 若需回滚，删除两个工作流和根 README 即可恢复原状；已生成的历史 artifacts 不受影响。
