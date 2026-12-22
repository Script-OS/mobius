# Proposal

## Why

Mobius 语言调试视图目前通过 CodeLLDB Python webview API 创建为编辑器区的 `Mobius` 面板。它占用编辑器区域，外观和交互与 VSCode 原生 Run and Debug 侧栏中的 Variables/Call Stack 分离；用户已明确希望将语言调试视图移到主侧栏，并尽量接近原生调试面板。

VSCode 的 `views` / TreeView API 只能在扩展侧栏中创建视图，而 CodeLLDB 的 Python `create_webview` 不能创建侧栏视图。因此需要把当前 UI 从 CodeLLDB webview 迁移为扩展自有的 Run and Debug 侧栏 TreeView，同时保留既有的只读 Python 调试服务和数据/生命周期语义。现在 `biu_lldb` 只读服务与 CodeLLDB 调试入口已经稳定，适合进行这次原生侧栏呈现的改造。

## What Changes

- 在 VSCode 的 Run and Debug 侧栏中新增标题为 `Mobius` 的原生 TreeView；仅在 Mobius 调试会话活动时显示，使用 VSCode 原生树控件、主题和图标，风格接近原生调试视图。
- 保留 `biu_codelldb_ui.py` 作为只读 Python 桥接模块（移除 webview host 和 `biu ui` 命令）；扩展通过 CodeLLDB 的 DAP Python 求值通道调用其只读命令，并由 DAP stop/continue 事件驱动刷新。
- 视图继续显示语言帧、外层帧选择、Locals/Closure、变量名/类型/值和按需值树；数据源仍是既有的结构化只读服务。
- `mobius.debug.showLanguageView` 改为控制 Mobius 调试会话启动时是否自动显示/聚焦侧栏视图；新增 `Mobius: Show Language View` 和刷新命令，并提供视图刷新按钮。
- **BREAKING**：移除编辑器区 CodeLLDB `Mobius` webview、`biu_codelldb_ui.html` / `biu_codelldb_ui.js` 资源、`biu ui` 命令以及 `postRunCommands` 中的 `biu ui` 注入。手动打开改由 VSCode 命令 `Mobius: Show Language View` 完成。
- 保持只读边界：不求值 Mobius 表达式、不写变量、不执行用户代码，也不向原生 Variables/Scopes/Watch 注入内容；非 Mobius 会话和纯 LLDB 会话不受影响。
- 更新 Node/Python 测试、VSCode 手动验证步骤、文档与 VSIX 资源清单。

## Capabilities

### New Capabilities

无。

### Modified Capabilities

- `vscode-debug-ui`: 将编辑器区 CodeLLDB webview 面板要求改为 Run and Debug 侧栏原生 TreeView；自动打开设置、手动打开方式和非 Mobius 会话边界随之调整。

## Impact

- 受影响代码/配置：`tools/vscode/package.json`（views/commands/menus/setting）、`src/extension.ts`、`src/debugProvider.ts`、`src/core/debug.ts`，以及新增的调试视图管理/TreeDataProvider 与纯逻辑模块；`tools/lldb/biu_codelldb_ui.py`（移除 webview host，新增扩展只读消息入口）、`tools/lldb/biu_lldb.py`（提供当前 debugger 的只读访问入口）；删除 `biu_codelldb_ui.html` / `biu_codelldb_ui.js`；构建脚本、`.gitignore`、Node/Python 测试和 `docs/`。
- 用户可见行为：语言调试视图从编辑器区移到 Run and Debug 主侧栏；`biu ui` 不再可用，改用 `Mobius: Show Language View`；`mobius.debug.showLanguageView` 的语义改为侧栏视图自动显示/聚焦。
- 依赖/接口：扩展通过 CodeLLDB 的 DAP `evaluate`（显式 `/py` 前缀）调用随包只读桥接，并注册 `DebugAdapterTracker` 观察 stop/continue；不新增 npm 依赖。仍需要 CodeLLDB；纯 LLDB 下 `biu_lldb` 行为不变。
- 视图是单独的原生 TreeView，不会替换或注入 CodeLLDB 原生 Variables/Scopes/Watch；同时显示多个调试会话不在本次范围，当前以活动 Mobius 会话为准。
