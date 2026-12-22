# Proposal

## Why

Mobius 已经具备 `biu ls` LSP 服务（诊断、格式化、full semantic tokens）、`biu fmt`、`biu build` / `biu run` 以及调试检查能力，但 Visual Studio Code 中还没有 Mobius 语言扩展。用户无法获得 `.biu` 的语法高亮、缩进/注释等语言配置，也无法开箱使用现有语言服务器和编译命令。语言完整名称是 **Mobius**；本 change 建立该扩展及其语言支持，是 VSCode 集成三个独立 change 中的第一个。

## What Changes

- 在 `tools/vscode/` 新增 TypeScript VSCode 扩展：`displayName` 为 `Mobius`，语言 ID 为 `mobius`，绑定 `.biu` 文件；CLI 名称仍是 `biu`。
- 增加 Mobius TextMate 语法与 VSCode 语言配置：注释、字符串、整数/浮点、关键字、内建类型/值、装饰器、运算符，以及括号配对、缩进、折叠等编辑行为。
- 实现 `biu ls` 的 LSP 客户端：stdio 启动、full 文档同步、编译诊断、整文档格式化、full semantic tokens；支持 `mobius.compilerPath` 设置、语言服务器重启和清晰错误提示。
- 增加当前文件的构建与运行命令：`Mobius: Build Current File`、`Mobius: Run Current File`，处理保存、工作目录、输出展示与失败提示。
- 增加扩展构建、单元测试、VSIX 打包说明和 VSCode 1.143.1 手工冒烟验证；不改动编译器、LSP 服务或运行时。

本 change 不实现 CodeLLDB 调试启动、Mobius 调试面板或自定义 DAP，这些分别由后续 `add-vscode-debug-session` 和 `add-vscode-debug-ui` 负责。也不补充补全、悬停、跳转、代码操作，不发布到 VSCode Marketplace，不支持多根工作区。

## Capabilities

### New Capabilities

- `vscode-language-support`: Mobius VSCode 扩展的语言身份/贡献、语法与语言配置、`biu ls` LSP 客户端、编译运行命令及编译器路径设置。

### Modified Capabilities

- （无）

## Impact

- 新增 `tools/vscode/` 扩展包（`package.json`、TypeScript 源码、TextMate grammar、language configuration、测试与构建脚本、README）；npm 依赖与 lockfile 随扩展提交。
- 依赖现有 `biu ls`、`biu build`、`biu run` 和 VSCode 语言客户端 API；不修改 `src/`、`biu_lldb.py` 或 `biu` CLI 行为。
- 更新 `tools/vscode/README.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md`（以及必要的扩展开发/使用文档）。
- 不引入 CodeLLDB 安装依赖；语言支持可独立工作。
