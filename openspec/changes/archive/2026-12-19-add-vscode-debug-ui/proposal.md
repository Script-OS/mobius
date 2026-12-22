# Proposal

## Why

前序 change 将提供 Mobius VSCode 语言支持与 CodeLLDB 调试入口，仓库也已经具备语言帧/作用域/变量/通用值树的只读调试服务，并在 `docs/debugging-codelldb.md` 中确认 CodeLLDB 原生 Variables/Scopes/Watch 不会显示 Mobius 变量。缺少的是把这些结构化数据呈现在调试界面中的语言专用 UI；当前用户只能依赖 Debug Console 命令或 Python 表达式。

## What Changes

- 增加 CodeLLDB Python 调试 UI 模块：在调试器的 Python 环境中调用现有 `biu_lldb` 结构化服务，通过 CodeLLDB 的 webview API 显示 Mobius 调试视图。
- 调试视图提供语言帧列表、Locals/Closure 作用域、变量列表和可逐层展开的值树；支持选择语言帧、按需展开子值、显示运行中/无 Mobius 帧/错误状态。
- 扩展调试配置 provider 在 Mobius 调试会话中加载随包分发的 UI 脚本，并默认打开/聚焦 Mobius 调试面板；提供自动打开开关与重新打开入口。
- 处理 stop 生命周期：stop/continue 后刷新，停止切换后清除旧引用和展开状态，服务失效错误可见且不显示陈旧值。
- 增加 Python UI 控制逻辑的自动化测试、扩展配置测试、VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证及文档。

本 change 不实现原生 CodeLLDB Variables/Scopes 注入、自定义 DAP 适配器、Mobius 表达式求值/Watch、变量写入、JIT 调试或新的运行时调试 ABI；调试面板是独立的语言视图，而非接管 CodeLLDB 原生面板。

## Capabilities

### New Capabilities

- `vscode-debug-ui`: Mobius VSCode 调试会话的语言调试视图，包括 CodeLLDB webview 加载、语言帧/作用域/变量/值树显示、按需展开与 stop 生命周期刷新。

### Modified Capabilities

- （无）

## Impact

- 依赖 `add-vscode-language-support` 的扩展包和 `add-vscode-debug-session` 的调试配置 provider/插件加载链路。
- 新增 Python UI 模块及静态 webview 资源（位于 `tools/lldb` 并随扩展资源分发），扩展清单/源码增加 UI 加载与自动打开配置。
- 更新 `tools/vscode/README.md`、`tools/lldb/README.md`、`docs/debugging.md`、`docs/debugging-codelldb.md` 与 `docs/PROJECT_OVERVIEW.md`。
- 不修改 `biu_lldb.py` 的读取 ABI、编译器、运行时或 CLI；纯 LLDB 用户不受影响。
