# Proposal

## Why

`add-vscode-language-support` 将建立 Mobius 的 VSCode 扩展，而仓库已经提供 `biu build -g` 的调试 metadata 和纯 LLDB 的 `biu_lldb.py` 调试服务；但用户仍需手工编写 CodeLLDB 启动配置、定位插件，并在每次调试时自行确保目标带 `-g` 构建。调试服务与 CodeLLDB 之间的最后一步启动接线缺失，导致“编辑 → 调试”链路仍不完整。

## What Changes

- 在既有 `tools/vscode` 扩展中打包并定位 `biu_lldb.py`，为 `sourceLanguages` 包含 `mobius` 的 CodeLLDB `lldb` 调试配置自动注入 `command script import`，并默认设置 Python 表达式求值器，同时保留用户已有的 `initCommands`、`postRunCommands` 和显式设置。
- 增加 `Mobius: Debug Current File` 命令：保存当前 `.biu` 文件，使用配置的 `biu` 执行带 `-g` 的专用调试构建，检查 CodeLLDB 是否可用，然后启动 CodeLLDB 调试会话。
- 增加插件路径覆盖设置、扩展激活事件和 CodeLLDB 缺失/构建失败/无效输入的错误处理；不常驻安装 CodeLLDB，语言支持仍可独立使用。
- 增加扩展单元测试、VSIX 资源打包检查、VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证和开发文档。

本 change 只负责调试入口与插件加载；自定义语言帧/作用域/变量/值树面板由后续 `add-vscode-debug-ui` 提供。不实现原生 CodeLLDB Variables/Scopes 注入、自定义 DAP 适配器、Mobius 表达式求值、JIT 调试或 attach/remote 调试。

## Capabilities

### New Capabilities

- `vscode-debug-session`: Mobius VSCode 扩展的 CodeLLDB 调试配置识别、LLDB 插件自动加载、`-g` 调试构建与一键启动当前文件。

### Modified Capabilities

- （无）

## Impact

- 依赖前序 change `add-vscode-language-support` 的扩展包、共享 `biu` 调用层与资源目录；同一扩展随后由 `add-vscode-debug-ui` 继续扩展。
- 修改 `tools/vscode` 的扩展清单、TypeScript 源码与打包脚本；从 `tools/lldb/biu_lldb.py` 生成随扩展分发的资源副本，不修改插件本体。
- 更新 `tools/vscode/README.md`、`docs/debugging.md`、`docs/debugging-codelldb.md` 与 `docs/PROJECT_OVERVIEW.md`。
- 不修改编译器、运行时或 `biu` CLI；不把 CodeLLDB 变为语言支持的安装依赖。
