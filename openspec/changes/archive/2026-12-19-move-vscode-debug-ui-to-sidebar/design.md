# Design

## Context

当前实现由 `tools/lldb/biu_codelldb_ui.py` 中的两部分组成：

- `DebugUiBridge` 读取 `biu_lldb` 的只读结构化服务，维护语言帧、选中帧、作用域、变量、展开状态和 stop 键。
- `UiHost` / `CodeLldbRuntime` 通过 CodeLLDB 的 Python `create_webview` API 创建编辑器区 `Mobius` 面板；扩展在 Mobius 配置的 `postRunCommands` 中注入 `biu ui` 来打开它。

约束和现状：

- CodeLLDB 的 Python `create_webview` API 只能创建编辑器区 WebviewPanel，不能贡献 VSCode 主侧栏视图。
- VSCode 扩展 API 可以在 `views.debug` 容器中贡献原生 TreeView；CodeLLDB 自身也用这种方式贡献 `Modules` 和 `Excluded Callers` 视图。TreeView 由扩展宿主拥有，数据需要通过 VSCode 调试 API 获取。
- 之前的规格要求：保留用户显式 `expressions` 设置；不向原生 Variables/Scopes/Watch 注入；纯 `biu_lldb` 在纯 LLDB 下行为不变；非 Mobius 会话不受影响；UI 只能调用只读服务。
- 扩展宿主可以通过 `DebugSession.customRequest('evaluate', ...)` 在调试器 Python 解释器中调用随包桥接函数；CodeLLDB 支持显式 `/py` 前缀，因此不依赖会话默认的 `expressions` 设置。扩展还可以通过公开的 `DebugAdapterTracker` 观察 DAP `stopped` / `continued` 事件。
- 现有 `DebugUiBridge` 的语义（stop 键、每帧展开缓存、引用清理、错误状态、服务版本检查）已经由 Python 测试覆盖，适合继续复用，而不是在 TypeScript 中重写数据逻辑。

## Goals / Non-Goals

**Goals:**

- 将语言调试视图从编辑器区移动到 Run and Debug 主侧栏，使用原生 TreeView 呈现，尽量贴近原生 Variables/Call Stack 的外观和交互。
- 保留现有的语言帧、外层帧选择、Locals/Closure、变量摘要、按需值树、stop 刷新和只读边界。
- 保持 `mobius.debug.showLanguageView` 的自动打开能力，但改为控制侧栏视图的自动显示/聚焦。
- 移除编辑器区 CodeLLDB webview 及其 `biu ui` 入口，提供 VSCode 命令作为手动打开入口。
- 保持非 Mobius 会话和 CodeLLDB 原生面板不受影响。

**Non-Goals:**

- 不把 Mobius 数据合并进原生 Variables、Call Stack 或 Watch 视图；它仍是独立的语言调试视图。
- 不实现自定义 DAP 适配器、Mobius 表达式求值、变量写入、JIT 或 attach/remote 调试。
- 不把 Python 桥接的数据模型整体移植到 TypeScript，也不重写只读服务的值树规则。
- 不处理同时显示多个 Mobius 调试会话的选择/聚合；首版跟随 VSCode 的活动调试会话。
- 不保留编辑器区 webview 作为并行入口，也不保留 `biu ui` 作为兼容命令。

## Decisions

### 1. 在 `views.debug` 中贡献独立 TreeView

在扩展 manifest 的 `contributes.views.debug` 中增加一个 `Mobius` 视图，使用自定义 context key（例如 `mobius.debug.sessionActive`）在 Mobius 调试会话活动时显示。视图使用 `vscode.window.createTreeView` 注册 TreeDataProvider，启用 `showCollapseAll`，并在视图标题提供刷新命令。

选择的理由：

- 原生 TreeView 自动继承 VSCode 的主题、字体、缩进、展开/折叠、焦点和键盘行为，外观最接近原生调试面板。
- 独立视图不会替换 CodeLLDB 的 Variables/Scopes/Watch，符合既有的原生面板边界。
- 使用 `views.debug` 容器而不是新的活动栏容器，视图直接出现在 Run and Debug 主侧栏。

未选择的方案：

- **Run and Debug 中的 WebviewView**：可以复用部分 HTML/JS，但仍需自定义 HTML/CSS 来模仿原生视图，且不如 TreeView 原生。用户明确选择了原生 TreeView。
- **注入原生 Variables 视图**：需要改变 CodeLLDB 或提供独立树，超出受支持的扩展 API，也违反“不替代/不修改原生面板”的要求。
- **单独的活动栏容器**：会引入新的侧栏入口，不能满足“主侧栏、接近 Run and Debug”的目标。

视图可见性由“是否存在活动 Mobius 会话”决定；`mobius.debug.showLanguageView` 只决定会话启动时是否自动聚焦/展开该视图。关闭自动打开时视图仍可在 Run and Debug 中找到，也可通过命令聚焦。这样比旧 webview 的“未自动打开时必须手动创建”更符合原生调试视图的使用方式。

### 2. 继续使用 Python 只读桥接，通过 DAP evaluate 调用

保留 `biu_codelldb_ui.py` 的 `DebugUiBridge` 以及 `CodeLldbRuntime` 的服务/进程状态/stop 键部分，删除 webview host 相关代码。为扩展增加一个只读入口，例如：

```python
def extension_message(message_type, frame_id=None, value_reference=None):
    ...
```

它构造已有 bridge 消息（`refresh`、`selectFrame`、`expand`、`collapse`），调用 `handle_message`，返回状态。`biu_lldb.py` 增加一个只读的 public `current_debugger` 访问入口，避免桥接模块跨模块使用私有插件全局变量。

扩展通过 CodeLLDB 的 DAP `evaluate` 请求调用 `extension_message`，使用显式 `/py` 前缀，例如：

```text
?/py __import__('json').dumps(__import__('biu_codelldb_ui').extension_message('refresh'))
```

选择理由：

- `/py` 前缀使 Python 求值独立于用户配置的 `expressions`（`simple`/`python`/`native`），从而保留显式 `expressions` 设置的要求。
- 复用已经测试过的数据、展开和 stop 状态语义，扩展只需要负责视图映射、会话生命周期和异步调用。
- 只使用公开的 DAP `evaluate` 请求和 `DebugAdapterTracker`，不依赖 CodeLLDB 内部的 `_pythonMessage` 请求或自定义事件。
- bridge 的停止状态由 DAP `stopped` / `continued` 事件驱动，扩展不需要在调试器运行期间轮询。

未选择的方案：

- **在 TypeScript 中重写 bridge**：需要复制 stop 键、展开缓存、失效引用清理、服务版本与错误状态等逻辑，增加回归风险，且与现有 Python 测试脱节。
- **使用 CodeLLDB `_pythonMessage` 双向通道**：它可以绕过 evaluate，通过内部请求/事件把状态推给扩展，但依赖未公开的 adapter 协议，版本兼容性更差。
- **保留 CodeLLDB webview 作为数据端**：扩展无法可靠地取得另一个 webview 的实时状态，最终会出现两套 UI 或脆弱的同步机制。

DAP evaluate 的响应可能是被引号包裹的 JSON 字符串（CodeLLDB 将 Python 字符串作为 `char[n]` 返回）。扩展必须用独立的纯函数解析：先解析外层 JSON，如果结果是字符串再解析一次，并校验基本状态结构。这个解析逻辑与 DAP 表达式构造一起放在可单测的 core 模块中。

CodeLLDB/LLDB 默认的 `target.max-string-summary-length` 为 1024，DAP evaluate 返回的 Python 字符串结果会被截断，完整 bridge 状态无法解析。因此 Mobius 配置的 `initCommands` 还会追加 `settings set target.max-string-summary-length 100000`；它排在用户命令之后，保证桥接状态 JSON 可以完整返回。该设置只作用于 Mobius 调试会话，可能让原生 CodeLLDB 面板中的长字符串摘要显示得更长，这是有意的实现权衡。

### 3. 扩展负责会话与 stop 生命周期

在扩展侧增加一个调试视图管理器，负责：

- 监听 `onDidStartDebugSession`、`onDidTerminateDebugSession`、`onDidChangeActiveDebugSession`，识别活动 Mobius 会话。识别时同时检查 `configuration.sourceLanguages` 和 `initCommands` 中已注入的 `biu_codelldb_ui.py`：实测 VSCode/CodeLLDB 的 `session.configuration` 可能不保留 `sourceLanguages`，而 provider 注入的桥接脚本 import 会保留。
- 设置/清除视图可见性 context key；会话启动且自动打开开启时聚焦视图。活动会话结束后视图隐藏。
- 注册 `DebugAdapterTrackerFactory('lldb')`，只对 Mobius 会话安装 tracker；从 `onDidSendMessage` 观察 DAP `stopped` 和 `continued` 事件。
- 在 `stopped` 时记录 thread id，立即清除上一 stop 的树状态并进入 loading，随后通过 DAP `stackTrace` 获取用于 evaluate 的 frame id，再发起 `refresh`；在 `continued` 时切换为 running 并清除帧/作用域/展开状态。
- 所有 Python 调用串行化；成功响应带 stop generation，旧 generation 的响应被丢弃，避免“继续运行后迟到的旧帧/旧值”写回。
- 手动刷新、帧选择、值节点展开/折叠都通过同一命令队列调用桥接；`stop` 切换后旧的 value reference 不再被使用。

DAP tracker 也不需要在扩展里解析 `_pythonMessage` 或复制 CodeLLDB 的 webview 消息分发。视图只从自己的 bridge 状态渲染。

### 4. TreeView 的数据模型和交互

视图的根节点由以下部分组成：

- 状态节点：`正在加载`、`目标正在运行`、`当前停点没有 Mobius 语言帧`、服务错误等；错误时提供明确信息，用户可以通过刷新命令重试。
- `语言帧` 分组：按服务顺序显示帧名称，description 显示源码位置；使用原生调试栈帧图标/选中标记区分当前帧；点击帧节点触发 `selectFrame`，随后刷新 Locals/Closure。
- `Locals`、`Closure` 作用域：按服务返回顺序显示；作用域节点展开后显示变量。
- 变量节点：label 为变量名，description 为类型/值摘要；只有 `expandable` 的节点显示折叠箭头。展开时按需调用 `expand` 获取子值，折叠可调用 `collapse` 保持桥接状态一致；合成叶子不可展开。

视图使用 VSCode 原生 TreeItem、ThemeIcon、主题颜色和 TreeView 交互；不使用自定义 webview HTML/CSS。帧分组和作用域默认展开，值节点默认折叠，完整值树不会被预先构建或请求。

节点 ID 包含会话/stop generation 和稳定的路径/引用信息，使新 stop 后的树节点被当作新节点，避免把上一 stop 的展开状态错误地继承到新帧。

### 5. 移除旧 webview 入口与资源

以下内容随本次改造删除：

- `biu_codelldb_ui.html`、`biu_codelldb_ui.js` 源文件及扩展打包资源。
- `UiHost`、`run_ui_command`、`load_webview_html`、`cmd_ui`、`__lldb_init_module` 及 `CodeLldbRuntime.create_webview`。
- Python 模块的 `biu ui` 命令注册；扩展不再向 `postRunCommands` 注入 `biu ui`。
- 扩展 provider 对 HTML/JS 资源的可读性检查；只检查并加载 `biu_codelldb_ui.py` 桥接脚本。

新增 VSCode 命令：

- `Mobius: Show Language View`（聚焦 Run and Debug 中的 `Mobius` 视图）。
- `Mobius: Refresh Language View`（刷新当前 Mobius 视图）。

`mobius.debug.showLanguageView` 保留设置键，但描述改为控制会话启动时侧栏视图是否自动显示/聚焦。旧的 `biu ui` 命令不再存在，属于本次的 breaking change；文档和手动验证步骤需要明确迁移到新命令。保留 `biu_codelldb_ui.py` 文件名以减少 provider、构建和测试路径的改动，但模块的职责改为后端只读桥接。

## Risks / Trade-offs

- **[DAP evaluate 在用户显式 `expressions` 设置下不可用或格式不同]** → 使用 `?/py` 显式选择 Python；将表达式构造和响应解析做成纯函数并单测；在 VSCode 1.143.1 + CodeLLDB 1.12.1 下用 `expressions: native` 和默认设置手工验证。
- **[LLDB 字符串摘要长度限制截断 bridge JSON]** → Mobius 配置的 `initCommands` 追加 `settings set target.max-string-summary-length 100000`，并在 Node 单测中验证注入幂等；手工验证完整帧/作用域/值树返回。该设置可能使原生面板中的长字符串摘要更长，接受为 Mobius 调试会话的权衡。
- **[DAP evaluate 请求需要 frame id，且 frame id 只在停止时可用]** → 在 `stopped` 事件后通过 `stackTrace` 获取并缓存 frame id；只在该 stop 内发请求，`continued` 后清除。
- **[TreeView 展开依赖异步 bridge 调用，快速展开/继续运行可能产生竞态]** → 串行化命令、使用 stop generation 丢弃旧响应、在新 stop 清空树状态，并在树节点 ID 中加入 generation。
- **[Native TreeView 不是原生 Variables 的两列表格，视觉上不可能完全一致]** → 使用原生 label/description、ThemeIcon 和主题，目标定位为“接近原生调试面板”，而不是复制 CodeLLDB 原生 Variables 的内部实现。
- **[移除 `biu ui` 和编辑器 webview 破坏已有使用方式]** → 在 proposal 中明确标记 breaking change；新增清晰命令和视图标题入口；文档说明迁移。本期不做双入口兼容。
- **[扩展通过 DAP evaluate 调用 Python 需要桥接模块已加载]** → provider 继续为 Mobius 配置注入 `command script import`；调用失败时视图显示可操作错误，而不是静默显示旧数据。
- **[调试器 Python 调用可能产生较多往返]** → 仅在 stop、手动刷新、帧选择和节点展开时调用；不轮询；bridge 只返回已展开子树，避免一次性构建完整值树。
- **[视图仅在活动 Mobius 会话中可见，会话结束后可能留下树状态]** → 会话终止时清空状态并清除 context key；重新启动时以新的会话/stop generation 重建。

## Migration Plan

1. 扩展发布时替换 VSIX；用户重新安装/重载后，旧的编辑器区 `Mobius` webview 不再出现。
2. 现有 `biu ui` 用户改为通过 Run and Debug 侧栏的 `Mobius` 视图或命令 `Mobius: Show Language View` 查看语言调试信息；`mobius.debug.showLanguageView` 保持配置键，但含义改为侧栏视图自动聚焦。
3. 若需要回退，重新安装上一版本 VSIX 并恢复旧 webview 资源即可；本改动不涉及持久化数据或调试协议迁移。

## Open Questions

无。
