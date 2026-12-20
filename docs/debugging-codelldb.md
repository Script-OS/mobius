# CodeLLDB 可行性评估与加载验证

> 状态：`add-debugger-service` 的评估与手工验证记录；`add-debugger-value-tree` 在同一 Python 服务上扩展通用值树（自动化验证见 `test/lldb_plugin_test.py`，纯 `lldb-20`），不改变 CodeLLDB 原生 Variables/Scopes/Watch 的结论。VSCode 语言支持由 `add-vscode-language-support` 提供；VSCode 调试入口、CodeLLDB 配置 provider 与插件自动加载由 `add-vscode-debug-session` 提供；语言调试视图最初由 `add-vscode-debug-ui` 以 CodeLLDB webview 提供，随后由 `move-vscode-debug-ui-to-sidebar` 迁移为 Run and Debug 侧栏原生 TreeView，旧 `biu ui` 命令和编辑器 webview 已移除；`add-vscode-launch-templates` 增加 `Mobius: Debug File` / `Mobius: Debug Package` launch.json 模板，并在模板启动前自动执行 `-g` 调试构建。本评估关于 CodeLLDB 执行控制与原生变量面板的结论不变。详见 [debugging.md](debugging.md) 的阶段 3 路线、[tools/vscode/README.md](../tools/vscode/README.md) 的扩展说明与 [tools/lldb/README.md](../tools/lldb/README.md) 的插件服务说明。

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
- 服务的通用值树可以返回容器/字符串/迭代器/函数/closure/class/type_spec 子值，但这些结果只存在于 LLDB Python 服务的返回值中，不会自动注入 CodeLLDB 原生 Variables/Scopes/Watch 面板；需要由 VSCode 扩展等 UI 消费服务输出（当前为 Run and Debug 侧栏原生 TreeView），自定义 DAP 适配器仍是可选的后续方向。

### 2.4 VSCode 扩展自动集成

`add-vscode-debug-session` 在现有 `tools/vscode` 扩展中把上述插件加载与调试启动接起来：

- 扩展 manifest 为 `mobius` 贡献 `breakpoints` 语言类型，允许在启动调试前从 `.biu` 编辑器设置/取消源码断点；为 CodeLLDB 的 `lldb` 类型注册配置 provider；`sourceLanguages` 包含 `mobius` 时自动向 `initCommands` 追加 `command script import`（先 `biu_lldb.py`，再 `biu_codelldb_ui.py`）和 `settings set target.max-string-summary-length 100000`，目标路径来自随包 `resources/lldb/`，并检测已有导入以避免重复；默认 `expressions: python`，保留用户 `initCommands`/`postRunCommands` 和显式 `expressions`，非 Mobius 配置不变。不再向 `postRunCommands` 追加 `biu ui`；`mobius.debug.showLanguageView` 由侧栏视图管理器在会话启动时读取。
- 构建脚本从 `tools/lldb/` 复制 `biu_lldb.py` 和 `biu_codelldb_ui.py` 并纳入 VSIX，不再复制 HTML/JS 静态资源；`mobius.lldb.pluginPath` 可以覆盖 LLDB 插件路径，插件/桥接脚本缺失或不可读时在启动前报错。
- `Mobius: Debug Current File` 保存当前 `.biu`，检查 CodeLLDB/插件/编译器，执行 `biu build <file> -g -o <storage>/debug/<hash>/<stem>`，并在普通构建输出之外启动 `lldb` launch 会话。
- 在 VSCode 1.143.1 + CodeLLDB 1.12.1 下验证：`onDebugResolve:lldb` 能激活扩展并注册 provider；断点停在 `demo.biu:8`；`biu frames`/`biu vars` 与 Python 服务（`DEBUGGER_SERVICE_VERSION=1`、`debug_frames()`）可用；普通构建输出未被覆盖；手动配置的自定义 `initCommands` 与 `expressions: native` 被保留；带空格的插件覆盖路径能加载；非 Mobius 配置不加载插件；编译失败、插件路径无效和缺少 CodeLLDB 时不启动调试会话。
- 调试入口本身不实现自定义 DAP、原生 Variables/Scopes 注入或 Mobius 表达式求值；Run and Debug 侧栏语言视图由 `move-vscode-debug-ui-to-sidebar` 提供（见 2.5）。

### 2.5 VSCode 侧栏语言调试视图

`move-vscode-debug-ui-to-sidebar` 将原先的 CodeLLDB webview 替换为 Run and Debug 侧栏中的原生 TreeView：

- 扩展 manifest 在 `views.debug` 中贡献 `mobius.debug.languageView`（标题 `Mobius`），并提供 `Mobius: Show Language View`、`Mobius: Refresh Language View` 命令和视图标题刷新按钮。视图只在活动 Mobius 调试会话期间显示；会话识别同时检查 `sourceLanguages` 和 provider 注入的 `biu_codelldb_ui.py` import（实测 VSCode 会话配置可能不保留 `sourceLanguages`）。
- `mobius.debug.showLanguageView` 默认开启，控制会话启动时是否自动显示并聚焦视图；关闭后视图仍可在侧栏使用，`Mobius: Show Language View` 可显示/聚焦。关闭自动打开时启动调试不会自动抢占编辑器焦点。
- `biu_codelldb_ui.py` 改为只读桥接：不再注册 `biu ui`，不再读取 HTML/JS，也没有 webview host。扩展通过 CodeLLDB DAP `evaluate` 的显式 `/py` 前缀调用 `extension_message`（`refresh` / `selectFrame` / `expand` / `collapse`）；使用 `DebugAdapterTracker` 观察 stop/continue，不轮询、不依赖内部 `_pythonMessage` 事件。
- Mobius 配置的 `initCommands` 追加 `settings set target.max-string-summary-length 100000`，避免 LLDB 默认 1024 字符的字符串摘要限制截断完整的桥接状态 JSON。
- 视图以原生 TreeView、ThemeIcon/主题呈现语言帧（源码位置与当前选中标记）、`Locals` / `Closure` 和外层帧选择；值树按需展开 List/Dict/Set/Str、迭代器、函数/closure、class 对象/实例和 `type_spec`。同一 stop 内保留展开状态，新 stop 清除旧引用和展开状态；目标运行中、无 Mobius 帧、服务版本不匹配或查询失败时显示明确状态/错误，可用刷新命令重试。
- 视图只读，不执行 Mobius 表达式求值、不写变量、不注入 CodeLLDB 原生 Variables/Scopes/Watch，也不是自定义 DAP 适配器；原生调用栈、原生 Variables/Scopes/Watch 和纯 LLDB 的 `biu_lldb.py` 行为保持不变。旧 `biu ui` 命令和编辑器区 webview 已移除。

自动化验证：`test/vscode_debug_ui_test.py`（10 个纯 Python 用例，不导入 `lldb`/`codelldb`）覆盖桥接数据/生命周期与 `extension_message` 的 refresh、帧选择、展开/折叠、服务版本/错误及按 debugger 隔离；CTest 在 Python 3 可用时注册 `vscode_debug_ui_test`。`tools/vscode/test` 的 Node 测试（当前合计 58 用例）覆盖 manifest 视图/命令、桥接脚本和字符串摘要设置注入、无 `biu ui` 注入、`/py` 表达式构造/响应解析、树节点映射以及原有语言/调试/LSP 测试。

手工验证（VSCode 1.143.1 + CodeLLDB 1.12.1）：从 Explorer 侧栏启动会话时自动切换并聚焦 `Mobius` 视图；原生 TreeView 的语言帧、源码位置、选中标记、外层帧选择与 `Locals`/`Closure`；按需展开 List/Str/迭代器/class/type_spec/函数（其余类型由 Python 桥接测试覆盖），运行中显示非暂停状态，新 stop 后旧展开与旧值清除；无 Mobius 帧、查询错误、服务版本不匹配时显示状态，刷新可恢复；隐藏视图后 `Mobius: Show Language View` 重新显示并聚焦；关闭自动打开后不自动聚焦但可手动打开；非 Mobius 配置不显示视图；`biu ui` 返回未知子命令；保留显式 `expressions: native` 的手动 launch 配置仍可通过 `/py` 读取数据；原生 Variables/Scopes 与调用栈保持既有显示。

### 2.6 VSCode 调试 launch 模板与自动构建

`add-vscode-launch-templates` 在扩展中提供 `Mobius: Debug File` / `Mobius: Debug Package` 两套 launch.json 模板，并让模板入口在启动前自动构建：

- File 模板使用 `program: "${file}"`，Package 模板使用 `program: "${workspaceFolder}"`；两者使用 `type: "lldb"`、`request: "launch"`、`sourceLanguages: ["mobius"]`、`cwd: "${workspaceFolder}"`，不要求用户手写 LLDB 插件/桥接 `initCommands`。
- 扩展在变量替换后、CodeLLDB 启动前识别 `.biu` 文件或目录 module，执行 `biu build <入口> -g -o <storage debug output>`，并用生成的调试可执行文件替换 `program`；调试产物仍位于扩展 storage。
- 入口 `.biu` 文档（Package 为同名实现文件）已打开时会在构建前保存。Package 入口目录必须包含同名 `.biu` 实现；入口无效、编译器不可用或构建失败时会在启动前报错并中止，不使用旧产物。已指向已有可执行文件的手动 Mobius 配置不触发构建。
- 创建初始 `launch.json` 时选择 CodeLLDB 只生成 CodeLLDB 自己的启动配置；扩展不提供 Mobius initial 模板选择或追加 Mobius 配置。Mobius 模板通过 Add Configuration 按钮或 `launch.json` JSON 补全添加。
- `launch.json` 的 Add Configuration 按钮会触发 `configurations` 数组内的 JSON suggestion；扩展通过 `onCommand:debug.addConfiguration` 激活，即使此前只打开 `launch.json`，suggestions 中也会直接出现 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个条目，选择后直接插入，不再显示 File/Package 选择器。普通 Ctrl+Space 补全同样直接显示这两个条目且仍需扩展已激活；未新增 `onLanguage:jsonc` 或 `workspaceContains` 宽泛激活，也不修改 CodeLLDB snippets/dynamic provider。
- 既有 `Mobius: Debug Current File`、非 Mobius `lldb` 配置、LLDB 插件/桥接、侧栏语言视图和 CodeLLDB 原生面板保持不变。

手工验证（VSCode 1.143.1 + CodeLLDB 1.12.1）：新建 `launch.json` 并选择 CodeLLDB 时只生成一个 CodeLLDB 启动配置，扩展不弹出 File/Package 选择；Add Configuration 冷启动与普通 `launch.json` 补全都直接出现 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个条目；选择后直接插入配置并保留已有配置/注释，不显示 File/Package 选择器，取消不修改文档。CodeLLDB 自带条目仍并列，非 Mobius 工作区不出现 Mobius。File 模板在 `debug.saveBeforeStart: never` 下自动保存未保存的 `.biu`，命中断点并显示侧栏语言帧；Package 模板构建目录 module 后同样命中断点。编译错误、缺失编译器和删除同名 Package 实现时均在启动前报错并中止，错误文本进入 `Mobius` 输出通道；编译器路径缺失时已有预构建可执行文件仍能命中断点，手动配置不触发构建；非 Mobius 配置不显示 Mobius 视图，原生面板、侧栏视图和 `Mobius: Debug Current File` 保持正常。

### 2.7 语言服务器按需启动

`enable-vscode-add-configuration-templates` 将 Mobius 语言服务器改为按需启动：

- 激活时仅在已有 `.biu` 文档时连接 `biu ls`；否则监听文本打开事件，在首个 `.biu` 文档打开时启动。
- 仅打开 `launch.json`、使用 Add Configuration、打开调试视图或解析调试配置不会启动语言服务器；`mobius.compilerPath` 或工作区目录变化仅在当前有 `.biu` 文档时自动重启。
- `Mobius: Restart Language Server` 在没有 `.biu` 文档时也可显式启动或重启。

手工验证（VSCode 1.143.1 + CodeLLDB 1.12.1）：在只打开 `launch.json` 的冷启动窗口中触发 Add Configuration，扩展按 `onCommand:debug.addConfiguration` 激活，Process Explorer 中未出现 `biu ls`；随后打开 `.biu`，Process Explorer 中出现 `biu ls`。同一冷启动窗口中 Add Configuration suggestions 直接包含 `Mobius: Debug File`、`Mobius: Debug Package` 与 CodeLLDB 自带条目；非 Mobius 工作区不出现 Mobius。另在只打开 `launch.json` 的窗口中执行 `Mobius: Restart Language Server`，`biu ls` 正常出现；直接打开 `.biu` 触发 `onLanguage:mobius` 激活时也能立即启动语言服务器。

## 3. 可行性结论

**推荐部分**：CodeLLDB 可以作为执行控制/DAP 宿主，承担 launch/attach、源码断点、单步、原生调用栈、寄存器/内存查看、DAP 传输和 LLDB Python 插件加载。它通过 `initCommands` 加载 `biu_lldb.py` 后，现有 `biu` 命令和新的结构化 Python 服务都可调用。

**不可行部分**：把 CodeLLDB 当作 Mobius 变量/作用域/表达式 UI 的现成实现不可行。原生 Variables/Scopes 为空不是配置遗漏，而是缺少原生变量物化/DWARF DI 与语言变量注入路径。若直接依赖原生面板，需要另行设计完整 DWARF 变量/类型/词法块 DI 或原生变量物化；否则应消费本插件的结构化服务，在 VSCode 扩展侧栏（当前实现）或自定义 DAP 适配器中渲染语言视图。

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

这些能力是后续 UI/DAP 集成的输入；上述调试服务 change 不实现 DAP 适配器、原生变量注入或 Mobius 表达式求值。VSCode 语言支持由 `add-vscode-language-support` 提供；VSCode 调试入口、插件自动加载与 `Mobius: Debug Current File` 由 `add-vscode-debug-session` 提供；`move-vscode-debug-ui-to-sidebar` 通过 VSCode 扩展在 Run and Debug 侧栏原生 TreeView 中消费同一服务（`biu_codelldb_ui.py` 只读桥接），不注入原生 CodeLLDB 面板。

## 5. 后续仍需的独立工作

阶段 3 不应作为一个“完整 debugger”change 一次交付，后续至少需要以下独立工作：

1. **Mobius 表达式求值**：解析并求值变量引用、成员路径、字面量、运算符与函数调用，供 Watch/Evaluate、条件断点或语言专用输入框使用；不能复用 CodeLLDB 的 C++/Python 求值器；
2. **原生面板注入/自定义 DAP（可选后续）**：当前已由 Run and Debug 侧栏原生 TreeView 提供 `Mobius` 语言视图；若进一步要求 Mobius 数据进入 CodeLLDB 原生 Variables/Scopes/Watch，仍需原生变量物化/完整 DWARF DI 的独立设计，自定义 DAP 适配器也仍可作为独立后续方向；
3. **可选的原生栈过滤/线程扩展**：当前 CodeLLDB 原生调用栈会显示运行期 C 帧；界面层若要过滤，应消费语言帧或实现自有栈视图。

本评估的结论与验证输入对应 CodeLLDB 1.12.1 的本机行为；后续 CodeLLDB 版本或扩展 API 变化需要重新验证。
