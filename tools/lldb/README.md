# Mobius LLDB Python 插件

`biu_lldb.py` 给 LLDB 增加 Mobius 语言层变量/调用栈查看命令。它把 `biu build -g` 嵌入的调试检查 metadata（见 [docs/compile.md](../../docs/compile.md) §11.7）和运行期只读 ABI（见 [docs/runtime/debug.md](../../docs/runtime/debug.md)）组合起来；不生成 DWARF 变量 DIE，也不调用表达式求值。VSCode 扩展在 Run and Debug 侧栏提供的 `Mobius` 语言调试视图由同目录的只读桥接 `biu_codelldb_ui.py` 提供数据，复用同一只读服务；原生 TreeView 呈现由扩展负责。

## 要求

- 使用 `biu build -g`（或 `--debug-info`）构建原生可执行文件；
- 使用可加载 Python 插件的 LLDB（当前验证环境为 `lldb-20`）；
- 插件通过 `libbiu_rt` 导出的 `biu_debug_*` 符号读取运行期帧；运行时库需由同一工程构建；
- 使用 VSCode 侧栏 `Mobius` 语言调试视图时需要 CodeLLDB（当前验证版本 1.12.1）；`biu_lldb.py` 本身不依赖 `codelldb` 包，纯 LLDB 仍可加载。

## 加载

```text
(lldb) command script import /path/to/tools/lldb/biu_lldb.py
```

插件注册 `biu` 命令容器及四个子命令：

```text
(lldb) help biu
(lldb) biu frames
(lldb) biu vars
(lldb) biu print <name>
(lldb) biu print <obj>.<member>
(lldb) biu members <name>
```

加载不会自动修改目标、断点或 LLDB 配置；也可以把 `command script import` 放到自己的 `.lldbinit`。

VSCode 扩展加载语言调试视图桥接时，先加载插件，再加载桥接模块：

```text
(lldb) command script import /path/to/tools/lldb/biu_codelldb_ui.py
```

桥接模块不注册 LLDB 命令、不创建 webview，也不读取 HTML/JS 静态资源。VSCode 扩展通过 CodeLLDB DAP `evaluate`（显式 `/py` 前缀）调用桥接；手动加载桥接仅用于排查，视图本身显示在扩展的 Run and Debug 侧栏中。

## 使用

```text
$ biu build demo.biu -g -o demo
$ lldb-20 ./demo
(lldb) command script import /path/to/tools/lldb/biu_lldb.py
(lldb) breakpoint set --file demo.biu --line 8
(lldb) run
(lldb) biu frames
(lldb) biu vars
(lldb) biu print captured
```

命令作用于**当前选中的 LLDB 栈帧**。要查看外层 Mobius 帧，先选中它（例如 `frame select 5` 或 LLDB 的栈帧选择命令），再执行 `biu vars` / `biu print`。

- `biu frames`：按由内向外顺序列出当前线程中带调试 metadata 的 Mobius 函数帧及源码位置；运行期 C 帧不显示。
- `biu vars`：列出当前选中 Mobius 帧在暂停源码位置可见的帧变量，以及当前 closure 链上可读的用户绑定；同名变量按 Mobius 词法遮蔽规则只显示最内层的一个。
- `biu print <name>`：按词法顺序（激活帧作用域由内向外，再 closure 链由内向外）查找并显示一个词法变量；也支持 `p.x` 形式读取用户 class 实例的一个数据成员。
- `biu members <name>`：枚举当前帧中某个用户 class 实例变量的数据成员，逐行输出 `基变量.字段: 类型 = 值`；方法、隐式 `__init__` 和内建 class 实例的内部槽不列出。

编译器生成的 module init 入口会按预扫描槽位总数预分配模块 closure，后续 `let` / `const` / `import` 优先填入空槽；插件读取当前 `module.body[1]`，停在 module init 的后续源码行时能看到已初始化模块变量，也跳过尚未填值的空槽。提前定义的函数/类保存的模块 closure 保持稳定，因此在其函数帧中也能观察后置模块变量；无预分配/槽满的直接运行期追加仍可能替换 `body[1]`，插件不缓存 closure 快照。

假设当前选中帧中有 `let p: Point = Point()`（`Point` 含 `x` / `y` 字段和一个实例方法）：

```text
(lldb) biu members p
p.x: builtin.Int = 1
p.y: builtin.Int = 2

(lldb) biu print p.x
p.x: builtin.Int = 1
```

输出格式为：

```text
name: type = value
```

当前基础值格式：`None`、`builtin.Int` 的十进制（任意精度）和带引号的 `builtin.Str`（引号/反斜杠/控制字符转义）；其他值显示为 `<类型名 @ 地址>`，类型名中的类型特化实参会保留（例如 `<builtin.List<builtin.Int> @ 0x...>`）。不专门解析 builtin 默认导出变量，也不支持完整表达式求值。

命令的成员视图仍只覆盖用户 class 实例的数据字段：`biu members` / `biu print p.x` 不支持实例方法、class 对象类成员、module 成员或多级路径（如 `p.child.x`），内建 class 实例的内部槽不开放。结构化 Python 服务的值树另外支持容器、字符串、迭代器、函数/closure、class 对象和类型特化对象（见下节）；这些能力不会改变上述命令的 class-only 成员边界。

## Python 调试服务

插件在加载后的 LLDB Python 进程中提供结构化调试服务，供 `script`、CodeLLDB Python 表达式、VSCode 扩展的只读桥接或未来的 DAP/IDE 适配层调用。模块级版本号为 `DEBUGGER_SERVICE_VERSION = 1`，独立于 metadata 版本；现有 `biu` 命令也复用该服务的帧/作用域/变量查询；`biu members` / `biu print p.x` 继续使用 class-only member ABI。

- `debug_frames()`：返回当前选中线程的语言帧列表，按 LLDB 调用栈由内向外排列。每项包含：
  - `id`：当前 stop 内的帧句柄，传给 `debug_scopes`；
  - `name`：Mobius 函数符号名；
  - `source`：`{"name": 文件名, "path": 路径}`；
  - `line`：源码行；
  - `selected`：是否为当前选中的 LLDB 帧。
  运行期 C 帧和调试器辅助帧不出现。
- `debug_scopes(frame_id)`：返回指定语言帧的作用域列表，每项为 `{"name": "Locals" | "Closure", "variablesReference": <id>, "frameId": <id>}`。`Locals` 总是存在；存在未遮蔽的 closure 绑定时追加 `Closure`。同名变量按 Mobius 词法遮蔽规则解释，非活动作用域、未初始化槽位和 builtin 默认导出变量不出现。
- `debug_variables(scope_reference)`：返回 `{"name", "type", "value", "variablesReference"}` 列表。`variablesReference == 0` 表示不可展开；包含任意通用值树子值的值返回非零子值引用。实例方法、隐式 `__init__` 和内建 class 内部槽不作为子值。
- `debug_children(value_reference)`：返回该值的通用值树子值，字段形状与 `debug_variables` 相同；子值 `name` 按值种类固定，子值可继续递归展开。
- 通用值树子值：
  - `builtin.List` / `builtin.Set`：`[0]`、`[1]`…（List 按索引，Set 按插入顺序）；`builtin.Dict`：`[i].key`、`[i].value`（按插入顺序）；`builtin.Str`：`[i]`（按 Unicode scalar，子值类型 `builtin.Str`）。
  - 内建 List/Dict/Set/Str 迭代器：`container`、`position`，读取不推进迭代器。
  - 函数对象：`closure`、`self`（存在时按此顺序）；closure：捕获绑定名、`<parent>`；class 对象：`mixin[i]`；`type_spec`：`raw`、`typeArg[layer][i]`。
  - 字符串字符、class `mixin[i]`、type_spec `raw`/`typeArg` 是展示型叶子，`variablesReference` 为 0；函数 `closure`/`self`、closure 绑定/父 closure、容器元素和迭代器 `container` 继续带真实引用。
  - 畸形 UTF-8 字符串可能返回非零引用但展开为空；类型/过深/循环类型的显示按运行时规则安全回退。

帧、作用域和值引用按 `(进程, stop id, 线程)` 隔离，只在产生它们的 stop 内有效。继续运行、切换线程或切换目标后，旧引用会抛出 `BiuError` 并报告引用已失效；新 stop 产生与旧 stop 隔离的新引用，同一 stop 内重复展开结果稳定。服务只暴露 stop 内句柄，不把原始运行时指针作为长期 ABI。

纯 LLDB 调用示例（加载后模块名为 `biu_lldb`）：

```text
(lldb) command script import /path/to/tools/lldb/biu_lldb.py
(lldb) breakpoint set --file demo.biu --line 8
(lldb) run
(lldb) script import biu_lldb
(lldb) script print(biu_lldb.DEBUGGER_SERVICE_VERSION)
(lldb) script print(biu_lldb.debug_frames())
```

假设当前选中帧中有一个可展开的 `xs` 变量，值树调用示例：

```text
(lldb) script frames=biu_lldb.debug_frames()
(lldb) script selected=next(f for f in frames if f["selected"])
(lldb) script scopes=biu_lldb.debug_scopes(selected["id"])
(lldb) script variables=[v for s in scopes for v in biu_lldb.debug_variables(s["variablesReference"])]
(lldb) script xs=next(v for v in variables if v["name"]=="xs")
(lldb) script print(biu_lldb.debug_children(xs["variablesReference"]))
```

CodeLLDB 可以在 launch 配置的 `initCommands` 中加载同一插件：

```json
"expressions": "python",
"initCommands": ["command script import /path/to/tools/lldb/biu_lldb.py"]
```

CodeLLDB 的 `lldb.consoleMode` 默认为 `commands`，因此在这个默认模式下，Debug Console 中的 Python 表达式需要加 `?` 前缀，例如 `?__import__('biu_lldb').debug_frames()` 或 `?__import__('json').dumps(__import__('biu_lldb').debug_frames())`；`biu` 命令则直接输入。值树 API 同样可调用，例如 `?__import__('biu_lldb').debug_children(<value_reference>)`，其中引用来自 `debug_variables` / `debug_children` 返回的 `variablesReference`。验证记录和原生 Variables/Scopes 的实际限制见 [docs/debugging-codelldb.md](../../docs/debugging-codelldb.md)。插件核心不导入 `codelldb` 包，纯 LLDB 与 CodeLLDB 均可加载。该服务目前不向 CodeLLDB 原生 Variables/Scopes 面板注入 Mobius 变量，也不提供 Mobius 表达式求值；`biu` 命令继续输出原有文本。VSCode 扩展在 Run and Debug 侧栏提供独立的 `Mobius` 语言调试视图，其数据由 `biu_codelldb_ui.py` 只读桥接提供；扩展使用显式 `?/py` 前缀的 DAP 求值调用桥接，独立于会话的 `expressions` 设置，不替代原生面板。

## VSCode 语言调试视图桥接

`biu_codelldb_ui.py` 是 VSCode 扩展侧栏 `Mobius` 语言调试视图的只读 Python 桥接，不再创建 CodeLLDB webview，也不再注册 `biu ui` 命令。视图由 VSCode 扩展在 Run and Debug 侧栏中以原生 TreeView 提供（扩展说明见 [tools/vscode/README.md](../../tools/vscode/README.md)）。

- provider 先加载 `biu_lldb.py`，再加载 `biu_codelldb_ui.py`，并追加 `settings set target.max-string-summary-length 100000`，保证 DAP evaluate 返回完整的桥接状态 JSON。桥接模块不注册 LLDB 命令，不读取 HTML/JS 静态资源，也不导入 `codelldb`。
- 扩展通过 CodeLLDB DAP `evaluate` 的显式 `/py` 前缀调用桥接入口，例如：

  ```text
  ?/py __import__('json').dumps(__import__('biu_codelldb_ui').extension_message('refresh'))
  ```

  支持 `refresh`、`selectFrame`、`expand` 和 `collapse`；桥接返回与旧视图相同的只读状态结构。
- 桥接保留 `DebugUiBridge` 的 stop 键、每帧展开缓存、引用清理、服务版本检查和错误状态；数据来自 `biu_lldb` 的只读结构化服务。`extension_message` 通过 `biu_lldb.current_debugger()` 获取当前 debugger，并按 debugger id 隔离桥接实例。
- 扩展负责 TreeView 映射、stop/continue 刷新、自动打开和手动命令；桥接不再管理 webview 生命周期，也不再需要静态 HTML/JS 资源或页面轮询。
- 视图显示服务返回的语言帧（`debug_frames` 已过滤运行期 C 帧）、当前选中标记和源码位置；支持选择外层语言帧并显示该帧的 `Locals` / `Closure` 与变量。视图选择不改变 LLDB 当前选中帧，`biu` 命令仍使用 LLDB 选中帧。
- 变量值树通过 `debug_children` 按需展开，覆盖 List/Dict/Set/Str、迭代器、函数/closure、class 对象/实例和 `type_spec`；合成展示叶子没有展开引用。同一 stop 内保留展开状态，新 stop 清除旧引用和展开状态。
- 视图只调用只读服务，不执行 Mobius 表达式求值、不写变量、不注入 CodeLLDB 原生 Variables/Scopes/Watch，也不实现自定义 DAP 适配器；原生面板与 `biu_lldb.py` 的纯 LLDB 行为保持不变。

`test/vscode_debug_ui_test.py` 使用假服务、假 runtime 和假 debugger 测试 bridge 数据/生命周期与 `extension_message` 的 refresh、帧选择、展开/折叠、服务版本/错误及按 debugger 隔离，不导入 `lldb` 或 `codelldb`；Python 3 可用时注册 CTest `vscode_debug_ui_test`。VSCode 扩展侧由 `tools/vscode/test` 覆盖桥接脚本加载、侧栏视图状态与命令、设置和非 Mobius 配置边界。手动验证记录见 [docs/debugging-codelldb.md](../../docs/debugging-codelldb.md)。

## 示例输出

```text
* #0 biu_def$.demo$inner$0 at demo.biu:8
  #5 biu_def$.demo$outer$0 at demo.biu:9
  #10 biu_module$init$.demo at demo.biu:10

local_text: builtin.Any = "hi"
captured: builtin.Any = 1
g: builtin.Any = 1
big: builtin.Any = 123456789012345678901234567890
```

## 常见错误

- `没有调试检查 metadata（请用 biu build -g 构建）`：目标不是用 `-g` 构建的，或 ELF 中缺少 `biu_debug_metadata` 符号。
- `当前选中的帧不是 Mobius 帧`：请先用 `biu frames` 确认并选中目标帧。
- `目标进程未暂停` / `没有活动进程`：先运行到断点或暂停目标。
- `无法把选中的 Mobius 帧映射到运行时帧`：目标不是当前 `-g` 构建、运行期帧尚未登记，或 LLDB 栈与生成的帧链不一致。
- `变量「p」的值不是可查看成员的用户 class 实例`：基变量不是普通用户 class 实例（例如内建 Int / Str、class 对象、module 或 `None`）。
- `对象「p」中没有可见数据成员「x」`：成员不存在，或它是实例方法 / 非数据成员。
- `biu print 只支持一级成员路径（形如 p.x）`：成员路径只能有一级。
- 侧栏视图显示“无法加载 Mobius 调试服务（biu_lldb）”或版本不匹配：确认插件已加载、`DEBUGGER_SERVICE_VERSION = 1` 与扩展要求的版本一致，然后重新启动调试会话或手动刷新视图。
- `extension_message` 调用失败或视图不显示：确认会话由 Mobius 配置启动（launch 配置包含 `sourceLanguages: ["mobius"]`，且 provider 已注入 `biu_codelldb_ui.py` import；视图会话识别也会检查该 import），并在 `biu_lldb.py` 后加载了桥接脚本；`biu ui` 命令已移除，手动打开使用 VSCode 命令 `Mobius: Show Language View`。

## 测试

`test/lldb_plugin_test.py` 在临时目录构建调试/默认程序，驱动 `lldb-20` 验证：

- 命令加载、`biu frames` / `vars` / `print` / `members`；
- 局部变量、闭包变量、模块变量（含预分配 module closure、初始化前空槽隐藏与函数帧中的后置模块绑定）、大小整数、字符串、`None`、缺失变量；
- 用户 class 实例数据成员：字段、mixin/继承合并、`None` 字段、函数值字段、方法与隐式 `__init__` 排除、空实例、非实例/成员缺失/多级路径错误；
- 同名声遮蔽、嵌套作用域非活动变量被过滤；
- 选中的外层 Mobius 帧（命令与 Python 服务两套路径）；
- 无活动进程、非 Mobius 帧、默认构建无 metadata；
- 入口 + 依赖 module 的 metadata 聚合；
- Python 服务：语言帧、Locals/Closure、变量集合与 `biu vars` 一致、作用域遮蔽、选中外层帧、嵌套用户 class 子值递归展开、方法/隐式 `__init__` 过滤、内建值无子值、同 stop 重复展开稳定、继续运行后帧/作用域/值引用失效以及新 stop 引用可继续使用；
- 值树服务：List/Dict/Set/Str/迭代器、函数/closure、class/type_spec、嵌套展开、子值顺序与泛型类型文本、同 stop 重复展开、继续运行后容器/函数/类型引用失效；命令回归覆盖泛型类型文本、变量集合/遮蔽、class-only 成员边界与错误文本。

`test/vscode_debug_ui_test.py` 另有独立纯 Python 测试（10 个用例），覆盖 bridge/`extension_message` 入口、语言帧/作用域/值树、stop 状态、查询错误与服务版本检查，以及按 debugger 隔离；仅需 Python 3，不依赖 LLDB/CodeLLDB。CTest 在找到 Python 3 时注册 `vscode_debug_ui_test`，并在同时找到 `lldb-20`/`lldb` 时注册 `lldb_plugin_test`。CodeLLDB 手动验证（VSCode 1.143.1 + CodeLLDB 1.12.1）覆盖 Run and Debug 侧栏视图、自动打开、外层帧、值树展开、继续运行后的状态切换、自动打开开关及非 Mobius 会话；原生 Variables/Scopes/Watch 与 CodeLLDB 原生调用栈行为不变。
