# Proposal

## Why

仓库已经有完整的 CMake 构建/测试、CPack 打包、语言参考构建以及 VSCode/LLDB 工具入口，但这些流程都依赖本地手工执行：`master` 没有自动化验证，构建产物无法从 Actions 下载，语言参考只能在本地预览，新使用者也没有一个顶层项目入口来找到构建命令、实现文档与语言参考。

## What Changes

- 新增主 CI 工作流：在 `master` push、面向 `master` 的 `pull_request` 和 `workflow_dispatch` 上完成 C++ 编译器/运行时/MLIR 及 LLDB 测试的完整构建与测试，并运行 VSCode 扩展的 npm 测试、构建和 VSIX 打包。
- CI 将安装树 tar.gz、Debian `.deb`、LLDB 插件包和 VSCode 扩展 `.vsix` 上传为 GitHub Actions run artifacts。
- 新增独立的语言参考部署工作流：在 `master` 上的语言参考变更或手动触发时构建 mdBook 站点与 Pagefind 索引，并通过 GitHub Pages 发布。
- 为仓库根目录增加简体中文主 README，提供项目简介、构建/测试环境与命令、实现文档和语言参考入口、CI 产物说明及许可证；同步补充语言参考的发布说明。
- 不修改编译器、运行时、语言语义、CMake 构建逻辑、CPack 打包元数据或 VSCode/LLDB 功能行为。

## Capabilities

### New Capabilities

- `continuous-integration`: `master`/PR/手动触发的完整构建与测试、VSCode 扩展验证，以及 Actions 构建产物发布。
- `project-readme`: 仓库根 README 作为项目入口，说明构建、测试、文档、语言参考、工具产物和许可证。

### Modified Capabilities

- `language-reference`: 增加语言参考通过 GitHub Actions 构建并部署到 GitHub Pages 的行为。

## Impact

- 新增 `.github/workflows/build-and-test.yml`、`.github/workflows/deploy-language-reference.yml` 和仓库根 `README.md`。
- 可能更新 `language-reference/README.md` 以记录 Pages 部署方式与仓库前置设置；不修改语言参考正文 `language-reference/src/`。
- CI 使用现有 CMake/CPack、npm 和语言参考构建入口，新增对 GitHub Actions、Ubuntu 构建环境、Node.js、mdBook 与 GitHub Pages 的依赖；不改变运行时、ABI、CLI 或打包格式。
- 不创建 GitHub Release，也不发布到 VSCode Marketplace；构建产物仅作为 Actions run artifacts 输出。
