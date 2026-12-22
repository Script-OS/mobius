# Design

## Context

`add-vscode-language-support` 与 `add-vscode-debug-session` 将提供 Mobius VSCode 扩展和 CodeLLDB 调试入口。现有 `biu_lldb.py` 已提供语言帧、作用域、变量和通用值树的结构化只读服务；`docs/debugging-codelldb.md` 的评估确认 CodeLLDB 原生 Variables/Scopes/Watch 不会显示 Mobius 变量。

[CodeLLDB MANUAL](https://github.com/vadimcn/codelldb/blob/master/MANUAL.md) 的 Python Scripting 章节提供 `codelldb.create_webview`、`Webview.post_message`、`on_did_receive_message` 等 API，调试器 Python 环境中的 webview 是标准 VSCode WebviewPanel。本 change 利用这些 API 直接消费 `biu_lldb.py`，不实现自定义 DAP，也不尝试注入 CodeLLDB 原生变量面板。

## Goals / Non-Goals

**Goals:**

- 在 Mobius 调试会话中自动提供独立的 `Mobius` CodeLLDB webview，按 stop 生命周期展示语言帧、作用域、变量与通用值树。
- 只复用现有结构化调试服务，支持选择外层帧、按需展开子值、运行/空状态与错误恢复。
- 保持 `biu_lldb.py` 的纯 LLDB 兼容性和 CodeLLDB 原生面板的既有行为。

**Non-Goals:**

- 不实现原生 CodeLLDB Variables/Scopes/Watch 注入、自定义 DAP 适配器、Mobius 表达式求值/Watch、变量写入、方法调用或 JIT 调试。
- 不新增运行时调试 ABI、不改变 `biu_lldb.py` 的读取接口，也不改变纯 LLDB 使用方式。
- 不在本 change 中引入外部前端框架或网络资源。

## Decisions

### 1. 使用 CodeLLDB webview，而非自定义 DAP 或 VSCode Debug Adapter

调试 UI 放在 `tools/lldb/biu_codelldb_ui.py`（以及同目录静态 HTML/JS 资源），以 CodeLLDB 的 Python API 创建 webview。它直接 `import biu_lldb`，避免通过 DAP `evaluate` 穿越 JSON 序列化，也不接管 CodeLLDB 的执行控制与调试协议。

未选择自定义 DAP 适配器：需要重实现大量 LLDB/CodeLLDB 调试协议工作；未选择原生面板注入：CodeLLDB 没有公开的变量注入接口，且现有评估已确认其限制。该 UI 是 CodeLLDB 内的独立编辑器 webview，不影响原生面板。

### 2. UI 模块与扩展资源

UI 模块独立于 `biu_lldb.py`，只在 CodeLLDB 中加载。扩展构建时将 `biu_codelldb_ui.py` 及静态资源复制到扩展资源目录，随 VSIX 分发；Python 模块按自身 `__file__` 定位同目录 HTML/JS 资源。扩展调试 provider 在 Mobius 配置的 `initCommands` 中先加载 `biu_lldb.py`，再加载 UI 模块；在 `postRunCommands` 中按设置执行 `biu ui` 打开面板。

扩展设置 `mobius.debug.showLanguageView` 默认开启自动打开；关闭时仍加载 UI 模块，用户可在 Debug Console 执行 `biu ui` 打开或聚焦现有面板。`biu ui` 命令由 UI 模块注册，绑定到既有 `biu` command container。

### 3. 数据流与消息协议

Webview 的 HTML/JS 只负责显示和用户交互；Python bridge 负责调用结构化服务。Webview JS 通过 `acquireVsCodeApi().postMessage` 发送 `refresh`、`selectFrame`、`expand` 等消息；CodeLLDB 的 `Webview.on_did_receive_message` 将消息交给 Python bridge，bridge 再通过 `Webview.post_message` 返回 JSON 状态。

初始状态包含语言帧列表、当前选中帧和该帧的作用域/变量。用户展开变量时，bridge 根据 `variablesReference` 调用 `debug_children` 返回子节点；合成展示叶子因为引用为 0 不提供展开操作。变量值树不在启动时预先展开。

### 4. 刷新策略与 stop 生命周期

CodeLLDB 提供的 Python debugger API 没有公开的 stop/continue 回调，因此不创建后台 LLDB 线程：Webview JS 在可见时以低频定时器发送 `refresh`（约 750ms），并提供手动刷新按钮。Python bridge 先用 lldb 进程状态区分“运行中/无目标/已暂停”，暂停时再调用 `debug_frames`；从而避免在运行期查询服务，也避免 LLDB API 的跨线程重入风险。

每次刷新比较语言帧 ID/selected 状态。同一 stop 内保留展开状态，只更新需要的顶层数据；帧 ID 或 stop 状态变化后清空旧变量引用和展开状态，再加载新 stop 的数据。bridge 捕获失效引用/服务错误并向前端发送错误状态，不把旧数据显示成新值。该刷新机制可在后续若有稳定事件 API 时替换，但不改变本 change 的对外行为。

### 5. 只读边界与兼容性

UI 只使用 `biu_lldb` 的 `debug_frames`、`debug_scopes`、`debug_variables`、`debug_children` 只读函数，不调用任何求值、写入或用户代码入口。UI 加载时检查 `biu_lldb.DEBUGGER_SERVICE_VERSION`；版本不匹配或服务导入失败时显示可操作错误并停止查询。纯 LLDB 不导入 UI 模块，`biu_lldb.py` 本身不导入 CodeLLDB 特定模块。

UI 的 Python module 将 LLDB/CodeLLDB 相关导入收在运行时适配层；控制逻辑接受注入的 service/webview/state 对象，使纯 Python 单元测试不需要真实 LLDB 或 CodeLLDB。

### 6. 测试与验证

- 新增纯 Python 单元测试，使用假服务与假 `Webview` 验证消息处理、帧/作用域状态、按需子值展开、stop 切换清空、运行中/无帧/错误状态；测试不要求 CodeLLDB 或真实 LLDB。
- 扩展 Node 测试覆盖 UI 脚本/命令注入、自动打开设置和资源打包路径。
- 在 VSCode 1.143.1 + CodeLLDB 1.12.1 中手工验证：断点后在 `Mobius` 面板查看嵌套帧、选择外层帧、展开 List/Dict/Str/函数/closure/class/type_spec、继续运行后旧值清除、无 Mobius 帧/异常状态、关闭后 `biu ui` 重开、非 Mobius 会话不受影响、原生 Variables/Scopes 仍保持原状。

## Risks / Trade-offs

- **轮询带来延迟与开销** → 使用低频刷新、仅在 webview 可见时请求手动刷新，顶层数据量有限；值树展开保持按需。
- **Webview HTML/JS 与 Python 协议耦合** → 使用明确的消息 schema 单元测试覆盖主要状态转换；静态资源无外部依赖。
- **stop 切换与展开请求竞态** → bridge 在响应前校验旧引用；检测到帧/stop 变化时清空并返回刷新后的顶层状态，禁止把旧子值写入新树。
- **CodeLLDB Python API/版本差异** → 当前以 1.12.1 验证；UI 只依赖已文档化的 `create_webview`/`Webview` API，版本不匹配时安全报错。
- **大容器/长字符串** → 通过按需展开和可见性刷新限制一次性处理的子值数量。
- **自动打开 webview 影响焦点** → 提供 `mobius.debug.showLanguageView` 关闭自动打开，保留 `biu ui` 手动打开。
- **原生面板预期** → 文档明确 Custom webview 不是原生 Variables 注入；该限制来自 CodeLLDB/缺 DWARF DI，本 change 不扩大范围。

## Migration Plan

1. 在前序 change 的扩展和调试 provider 上增加 UI 资源复制、UI 脚本加载与 `mobius.debug.showLanguageView` 设置。
2. 实现 Python bridge 与静态 webview，先验证帧/作用域，再接值树按需展开和 stop 刷新。
3. 增加 Python/Node 测试与 VSIX 资源检查，完成 VSCode/CodeLLDB 手工验证。
4. 回滚时移除 UI 脚本/资源、provider 中的 UI 加载/自动打开设置；调试会话与纯 LLDB 插件继续工作。
