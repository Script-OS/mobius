# CodeLLDB 可行性评估与加载验证

> 状态：`add-debugger-service` 的评估与手工验证记录；`add-debugger-value-tree` 在同一 Python 服务上扩展通用值树（自动化验证见 `test/lldb_plugin_test.py`，纯 `lldb-20`），不改变 CodeLLDB 原生 Variables/Scopes/Watch 的结论。VSCode 语言支持由 `add-vscode-language-support` 提供；VSCode 调试入口、CodeLLDB 配置 provider 与插件自动加载由 `add-vscode-debug-session` 提供；CodeLLDB `Mobius` 语言调试视图由 `add-vscode-debug-ui` 提供。本评估关于 CodeLLDB 执行控制与原生变量面板的结论不变。详见 [debugging.md](debugging.md) 的阶段 3 路线、[tools/vscode/README.md](../tools/vscode/README.md) 的扩展说明与 [tools/lldb/README.md](../tools/lldb/README.md) 的插件服务说明。

## 1. 验证环境与配置

- 验证日期：2026-12-18
- VSCode：1.143.1（Linux x86_64）
- CodeLLDB：`vadimcn.vscode-lldb` 1.12.1
- 调试对象：`biu build demo.biu -g -o demo` 生成的原生可执行文件，使用 `test/lldb_plugin_test.py` 中同一类最小程序（`outer` / `inner` / `captured` / `local_text`）
- 断点：VSCode 源文件断点 `demo.biu:8`（`return captured`）

工作区 `.vscode/launch.json` 使用以下配置；验证时把插件路径替换成本机 `tools/lldb/biu_lldb.py` 的绝对路径：

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Mobius (CodeLLDB)",
      "type": "lldb",
      "request": "launch",
      "program": "${workspaceFolder}/demo",
      "args": [],
      "cwd": "${workspaceFolder}",
      "terminal": "console",
      "expressions": "python",
      "initCommands": [
        "command script import /path/to/tools/lldb/biu_lldb.py"
      ]
    }
  ]
}
```

`initCommands` 在调试器启动时加载 LLDB Python 插件；`expressions: "python"` 选择 Python 表达式求值器。CodeLLDB 的 `lldb.consoleMode` 默认为 `commands`，因此在这个默认模式下，Debug Console 里直接输入的是 LLDB 命令；要输入 Python 表达式，需要加 `?` 前缀。例如：

```text
biu frames
biu vars
biu print captured
?__import__('biu_lldb').DEBUGGER_SERVICE_VERSION
?__import__('json').dumps(__import__('biu_lldb').debug_frames())
```

本次验证通过临时 VSCode 探测扩展驱动真实 VSCode 窗口：在上述工作区设置源断点、启动 CodeLLDB，并在 stop 后通过调试器 DAP 请求和 Debug Console 执行这些命令、Python 服务及原生作用域查询。

## 2. 验证结果

### 2.1 断点与语言命令

- 源码断点命中，DAP `stopped` 事件的 reason 为 `breakpoint`；
- LLDB 顶层帧为 `biu_def$.demo$inner$0`，源码位置为 `demo.biu:8`；
- Debug Console 执行 `biu frames` 能列出 `biu_def$.demo$inner$0`、`biu_def$.demo$outer$0`、`biu_module$init$.demo`，不包含运行期 C 帧；
- `biu vars` 能列出 `local_text`、`captured`、模块绑定等可见变量；
- `biu print captured` 返回 `captured: builtin.Any = 1`。

因此，通过 `initCommands` 加载插件后，现有 `biu` 命令在 CodeLLDB 的调试器中可正常调用。

### 2.2 结构化 Python 服务

在 CodeLLDB 调试器 Python 环境中调用插件模块级服务：

- `DEBUGGER_SERVICE_VERSION` 返回 `1`；
- `debug_frames()` 返回 3 个 Mobius 语言帧，首项为选中的 `biu_def$.demo$inner$0`（`line = 8`）；
- `debug_scopes(frame_id)` 返回 `Locals` 与 `Closure` 两个作用域；
- `debug_variables(scope_ref)` 在 `Locals` 中返回 `local_text`，在 `Closure` 中返回 `captured`、模块绑定等；值与类型摘要与 `biu vars` 一致。

服务不依赖 CodeLLDB 专属的 Python 包；插件核心只使用标准 Python 与 `lldb` 模块，纯 `lldb-20` 集成测试仍然通过。

`add-debugger-value-tree` 后，同一服务的 `debug_variables` / `debug_children` 还会返回值树子值（List/Dict/Set/Str、内建迭代器、函数/closure、class 对象与 type_spec），类型/值文本保留泛型实参。CodeLLDB 中仍通过 Python 表达式调用同一 API，例如 `?__import__('biu_lldb').debug_children(<value_reference>)`；纯 `lldb-20` 集成测试覆盖值树。该扩展没有改变原生 Variables/Scopes/Watch 的显示路径。

### 2.3 原生 Variables/Scopes/Watch 的实际行为

在同一个 Mobius 源码断点上查询 CodeLLDB 的 DAP 原生 `scopes` 与 `variables`：

| 原生作用域 | 实际内容 |
|---|---|
| `Local` | 空 |
| `Static` | 空 |
| `Global` | 空 |
| `Registers` | 仅有 `General Purpose Registers`、`Floating Point Registers`、`Advanced Vector Extensions`、`Memory Protection Extensions` 等寄存器组 |

没有出现 `local_text`、`captured` 或模块绑定。原生调用栈也仍显示 `biu_call_impl`、`biu_call`、`biu_invoke_impl`、`biu_invoke`、`run_module_impl` 等运行期 C 帧。

原因是 Mobius 变量保存在运行时 `var_desc`、帧槽和 closure 中，阶段 2/3 的调试 metadata 明确不生成 DWARF variable/type DIE；CodeLLDB 的 Variables/Scopes/Watch 面板消费的是 LLDB 原生 frame variables/SBValue 与表达式求值结果。CodeLLDB 也没有公开的“向原生 Variables 面板注入任意第三方语言变量”的接口。

因此：

- 原生 Variables/Scopes 面板不能直接显示 Mobius 变量和 closure 作用域；
- 原生 Watch/Evaluate 不能解析 `captured`、`p.x` 等 Mobius 表达式；
- 在 `expressions: "python"` 模式下的 Python 表达式可以调用本插件服务（例如 `?__import__('biu_lldb').debug_frames()`），但这只是调用 Python 服务，不是 Mobius 表达式求值；
- 原生调用栈不会自动过滤运行期 C 帧；语言帧视图由 `biu frames` 或本插件服务提供；
- 服务的通用值树可以返回容器/字符串/迭代器/函数/closure/class/type_spec 子值，但这些结果只存在于 LLDB Python 服务的返回值中，不会自动注入 CodeLLDB 原生 Variables/Scopes/Watch 面板；需要由 webview、自定义 DAP 适配器或 VSCode 扩展消费服务输出。

### 2.4 VSCode 扩展自动集成

`add-vscode-debug-session` 在现有 `tools/vscode` 扩展中把上述插件加载与调试启动接起来：

- 扩展 manifest 为 `mobius` 贡献 `breakpoints` 语言类型，允许在启动调试前从 `.biu` 编辑器设置/取消源码断点；为 CodeLLDB 的 `lldb` 类型注册配置 provider；`sourceLanguages` 包含 `mobius` 时自动向 `initCommands` 追加 `command script import`（先 `biu_lldb.py`，再 `biu_codelldb_ui.py`），目标路径来自随包 `resources/lldb/`，并检测已有导入以避免重复；默认 `expressions: python`，保留用户 `initCommands`/`postRunCommands` 和显式 `expressions`，非 Mobius 配置不变。默认在 `postRunCommands` 追加 `biu ui`，由 `mobius.debug.showLanguageView` 控制自动打开，关闭时仍加载 UI 脚本。
- 构建脚本从 `tools/lldb/` 复制 `biu_lldb.py`、`biu_codelldb_ui.py`、`biu_codelldb_ui.html` 和 `biu_codelldb_ui.js` 并纳入 VSIX；`mobius.lldb.pluginPath` 可以覆盖 LLDB 插件路径，插件和 UI 资源缺失/不可读时在启动前报错。
- `Mobius: Debug Current File` 保存当前 `.biu`，检查 CodeLLDB/插件/编译器，执行 `biu build <file> -g -o <storage>/debug/<hash>/<stem>`，并在普通构建输出之外启动 `lldb` launch 会话。
- 在 VSCode 1.143.1 + CodeLLDB 1.12.1 下验证：`onDebugResolve:lldb` 能激活扩展并注册 provider；断点停在 `demo.biu:8`；`biu frames`/`biu vars` 与 Python 服务（`DEBUGGER_SERVICE_VERSION=1`、`debug_frames()`）可用；普通构建输出未被覆盖；手动配置的自定义 `initCommands` 与 `expressions: native` 被保留；带空格的插件覆盖路径能加载；非 Mobius 配置不加载插件；编译失败、插件路径无效和缺少 CodeLLDB 时不启动调试会话。
- 调试入口本身不实现自定义 DAP、原生 Variables/Scopes 注入或 Mobius 表达式求值；独立的 `Mobius` webview 语言视图由 `add-vscode-debug-ui` 提供。

### 2.5 CodeLLDB 语言调试视图

`add-vscode-debug-ui` 在插件服务之上增加独立的 CodeLLDB webview 语言视图：

- UI 模块 `tools/lldb/biu_codelldb_ui.py` 与静态资源 `biu_codelldb_ui.html` / `biu_codelldb_ui.js` 随扩展分发；provider 按顺序加载插件与 UI 模块，`mobius.debug.showLanguageView` 默认开启并在 `postRunCommands` 追加 `biu ui`，关闭时仍加载 UI 脚本。
- `biu ui` 创建/聚焦标题为 `Mobius` 的 webview；同一调试会话重复执行会复用已有面板，关闭后可重新创建。
- Webview 只负责渲染与交互，消息（`refresh` / `selectFrame` / `expand` / `collapse`）由 Python bridge 处理；bridge 只调用 `debug_frames` / `debug_scopes` / `debug_variables` / `debug_children`，只读查询服务版本并在版本不匹配/服务缺失时停止调试数据查询。
- 视图显示服务返回的语言帧（`debug_frames` 已省略运行期 C 帧）、源码位置与面板内选中标记；选择外层语言帧显示该帧的 `Locals` / `Closure` 与变量。面板选择不改变 LLDB 当前选中帧，`biu` 命令仍作用于 LLDB 选中帧。
- 值树按需展开 List/Dict/Set/Str、迭代器、函数/closure、class 对象/实例和 `type_spec`；合成展示叶子（字符串字符、class mixin、type_spec raw/typeArg）不提供展开引用。同一 stop 内保留展开状态，新 stop 清除旧引用和展开状态。
- Webview JS 在可见时约 750ms 执行一次刷新并提供手动刷新按钮；目标运行中、无目标/进程、无 Mobius 帧、服务版本不匹配或查询失败时显示明确状态/错误，不把旧数据静默显示成新值。刷新失败后可手动重试恢复。
- 原生 CodeLLDB Variables/Scopes/Watch、原生调用栈和纯 LLDB 的 `biu_lldb.py` 行为保持不变；该 webview 不是原生面板注入，不是自定义 DAP 适配器，不执行 Mobius 表达式求值或变量写入。

自动化验证：`test/vscode_debug_ui_test.py`（12 个纯 Python 用例，不导入 `lldb`/`codelldb`）覆盖 `biu ui` 命令注册、webview 创建/聚焦/复用/释放、帧与作用域、外层帧选择、按需值树与子值顺序、stop 生命周期、运行/无目标/无帧/查询错误、服务版本和资源加载；CTest 在 Python 3 可用时注册 `vscode_debug_ui_test`。`tools/vscode/test` 的 Node 测试覆盖 UI 脚本/静态资源注入、`mobius.debug.showLanguageView` 开关和非 Mobius 配置边界。

手工验证（VSCode 1.143.1 + CodeLLDB 1.12.1）：自动打开 `Mobius` 面板；嵌套的 `inner` / `outer` / module init 语言帧与隐藏 C 帧；选择外层帧查看 Locals/Closure；按需展开 List/Dict/Set/Str、迭代器、函数/closure、class 对象/实例与 `type_spec`；继续到下一 stop 后旧展开清除并显示新帧/作用域；`biu ui` 关闭后重开与重复执行复用；关闭自动打开后不自动出现、可手动 `biu ui`；非 Mobius 会话不出现面板；CodeLLDB 原生 Variables/Scopes 保持既有显示（Local/Static/Global/Registers），原生调用栈仍显示运行期 C 帧。

## 3. 可行性结论

**推荐部分**：CodeLLDB 可以作为执行控制/DAP 宿主，承担 launch/attach、源码断点、单步、原生调用栈、寄存器/内存查看、DAP 传输和 LLDB Python 插件加载。它通过 `initCommands` 加载 `biu_lldb.py` 后，现有 `biu` 命令和新的结构化 Python 服务都可调用。

**不可行部分**：把 CodeLLDB 当作 Mobius 变量/作用域/表达式 UI 的现成实现不可行。原生 Variables/Scopes 为空不是配置遗漏，而是缺少原生变量物化/DWARF DI 与语言变量注入路径。若直接依赖原生面板，需要另行设计完整 DWARF 变量/类型/词法块 DI 或原生变量物化；否则应消费本插件的结构化服务，在 CodeLLDB webview、自定义 DAP 适配器或 VSCode 扩展中渲染语言视图。

## 4. 插件侧已提供的能力

`add-debugger-service` 在插件侧增加了传输中立的结构化服务：

- 语言帧：名称、源码位置、选中标记、stop 内帧句柄；
- `Locals` / `Closure` 作用域与 Mobius 词法遮蔽；
- 变量类型/值摘要和子值引用；
- 用户 class 数据成员的按需递归展开；
- 按进程/stop/线程隔离的引用生命周期，继续运行后旧引用失效；
- 现有命令与服务的同源实现。

`add-debugger-value-tree` 在同一服务上扩展只读值树：

- List/Dict/Set/Str、内建迭代器、函数、closure、class 对象和 type_spec 的稳定顺序子值；
- Dict 的 key/value 条目、Str 的 Unicode 字符、迭代器容器/位置、函数 closure/self、closure 捕获与父链、class mixin、type_spec raw/typeArg；
- 类型/值显示包含实际的泛型实参，畸形/过深/循环类型有界降级；
- 真实子值保留 stop 内引用，合成展示叶子无子值引用；`biu members` / `biu print p.x` 仍走 class-only 成员 ABI。

这些能力是后续 UI/DAP 集成的输入；上述调试服务 change 不实现 DAP 适配器、原生变量注入或 Mobius 表达式求值。VSCode 语言支持由 `add-vscode-language-support` 提供；VSCode 调试入口、插件自动加载与 `Mobius: Debug Current File` 由 `add-vscode-debug-session` 提供；`add-vscode-debug-ui` 在独立的 CodeLLDB webview 中消费同一服务呈现 `Mobius` 语言视图，不注入原生 CodeLLDB 面板。

## 5. 后续仍需的独立工作

阶段 3 不应作为一个“完整 debugger”change 一次交付，后续至少需要以下独立工作：

1. **Mobius 表达式求值**：解析并求值变量引用、成员路径、字面量、运算符与函数调用，供 Watch/Evaluate、条件断点或语言专用输入框使用；不能复用 CodeLLDB 的 C++/Python 求值器；
2. **原生面板注入/自定义 DAP（可选后续）**：`add-vscode-debug-ui` 已实现 CodeLLDB webview 的 `Mobius` 语言面板；若坚持使用 CodeLLDB 原生 Variables 面板，则还需要原生变量物化/完整 DWARF DI 的独立设计，自定义 DAP 适配器也仍可作为独立后续方向；
3. **可选的原生栈过滤/线程扩展**：当前 CodeLLDB 原生调用栈会显示运行期 C 帧；界面层若要过滤，应消费语言帧或实现自有栈视图。

本评估的结论与验证输入对应 CodeLLDB 1.12.1 的本机行为；后续 CodeLLDB 版本或扩展 API 变化需要重新验证。
