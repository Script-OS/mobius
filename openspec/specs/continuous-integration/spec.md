# continuous-integration Specification

## Purpose

为 Mobius 仓库提供自动化的 `master`/PR/手动构建测试与 GitHub Actions 构建产物发布能力，使每次变更都经过完整验证并产生可下载的编译器、打包、LLDB 插件和 VSCode 扩展产物。

## Requirements

### Requirement: 主 CI 工作流触发

仓库 MUST 提供主 CI 工作流；它在推送到 `master`、目标分支为 `master` 的 `pull_request` 以及 `workflow_dispatch` 时运行。工作流 MUST 对同一次运行执行完整 C++ 构建测试与 VSCode 扩展构建测试，任一必需任务失败时整体 MUST 失败。

#### Scenario: master 推送触发完整验证

- **WHEN** 变更被推送到 `master`
- **THEN** 主 CI 工作流运行 C++ 构建测试任务和 VSCode 扩展验证任务，并仅在所有必需任务成功时报告成功

#### Scenario: 面向 master 的 PR 触发完整验证

- **WHEN** 创建或更新目标分支为 `master` 的 pull request
- **THEN** 主 CI 工作流按与 `master` 推送相同的必需任务执行完整验证

#### Scenario: 手动触发

- **WHEN** 维护者通过 `workflow_dispatch` 手动启动主 CI
- **THEN** 工作流执行完整构建测试和产物输出

### Requirement: C++ 完整构建与测试环境

主 CI 的 C++ 任务 MUST 在兼容现有发行目标的 Ubuntu 22.04 amd64 环境中运行，并安装构建所需的 GCC 13、CMake ≥ 3.30、Ninja、PCRE2、yaml-cpp、mimalloc、GMP、LLVM/MLIR 20、LLDB 20、Catch2 v3、argparse v3.1 与 Python 3 等依赖。配置 MUST 使用 Release 构建，构建 MUST 覆盖仓库全部目标，测试 MUST 运行 CTest 注册的全部用例，包括 MLIR 冒烟/生成测试、LLDB 插件测试与 Python 调试 UI 测试。任一构建或测试失败 MUST 使该任务失败。

#### Scenario: 完整 C++ 构建和测试

- **WHEN** 主 CI 的 C++ 任务开始
- **THEN** 它在 Ubuntu 22.04 amd64 环境中安装所需依赖，配置 Release 构建，构建全部目标，并运行完整 CTest 套件

#### Scenario: C++ 测试失败

- **WHEN** 任一 CTest 用例或构建目标失败
- **THEN** C++ 任务以非零状态失败，工作流不得报告成功

### Requirement: VSCode 扩展构建与测试

主 CI MUST 运行 `tools/vscode` 扩展的既有 npm 测试、类型检查/构建和 VSIX 打包入口。测试或打包失败 MUST 使工作流失败。扩展构建 MUST NOT 依赖 CMake C++ 构建任务成功，两个任务可以独立运行。

#### Scenario: VSCode 扩展测试与打包

- **WHEN** 主 CI 的 VSCode 扩展任务开始
- **THEN** 它安装锁定依赖，运行扩展测试和构建，并生成 VSIX

#### Scenario: VSCode 扩展步骤失败

- **WHEN** 扩展测试、类型检查、构建或 VSIX 打包失败
- **THEN** VSCode 扩展任务失败，工作流不得报告成功

### Requirement: CI 构建产物发布

主 CI 成功完成后 MUST 将以下产物上传为可下载的 GitHub Actions run artifacts：与现有安装布局一致的安装树 tar.gz、现有 CPack 配置产生的 Debian `.deb`、包含 `biu_lldb.py` 与 `biu_codelldb_ui.py` 的 LLDB 插件包，以及由 VSCode 扩展打包入口生成的 `.vsix`。期望产物缺失或上传失败 MUST 使工作流失败。产物 MUST NOT 上传为 GitHub Release，也不发布到 VSCode Marketplace。

#### Scenario: 安装树与 Debian 包产物

- **WHEN** C++ 任务完成构建和测试并成功生成安装树与 Debian 包
- **THEN** 对应 tar.gz 与 `.deb` 作为 Actions run artifact 可下载，安装树包含 `biu`、`libbiu_rt`、runtime 头文件和项目许可证

#### Scenario: LLDB 插件与 VSCode 扩展产物

- **WHEN** 工作流完成 LLDB 插件打包和 VSCode 扩展打包
- **THEN** LLDB 插件包（包含 `biu_lldb.py`、`biu_codelldb_ui.py` 和插件说明）与扩展 `.vsix` 作为 Actions run artifacts 可下载

#### Scenario: 期望产物缺失

- **WHEN** 任一必需产物没有生成
- **THEN** 产物上传步骤失败，工作流不得报告成功
