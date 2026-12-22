# Design

## Context

阶段 2 的插件已经具备完整的运行时读取能力：`biu_lldb.py` 通过编译期 metadata 和 `biu_debug_*` ABI 解析当前/外层 Mobius 帧、词法作用域、closure 链、`var_desc` 与用户 class 数据成员。缺口不在“能不能读到值”，而在于这些信息目前只被渲染成面向 `biu vars` / `biu print` 的文本，无法被未来的调试适配器或 IDE 视图稳定消费。

本机安装的 CodeLLDB 1.12.1 扩展包（`package.json`、`lang_support/`、`adapter/scripts/codelldb`）和 [CodeLLDB MANUAL](https://github.com/vadimcn/codelldb/blob/master/MANUAL.md) 显示：

- CodeLLDB 实现了 DAP 适配器，使用内置 liblldb 完成 launch/attach、断点、单步、线程/原生栈和 LLDB 原生变量/表达式；
- 启动配置/工作区配置支持 `initCommands`、`preRunCommands`、`postRunCommands`、`sourceLanguages` 和 `expressions`（`simple` / `python` / `native`）；
- 可通过 `initCommands` 中的 `command script import` 加载 LLDB Python 插件；Python 表达式可以在调试器进程中调用已加载的 Python 模块；
- 调试器 Python 侧提供了 `codelldb.create_webview`、`codelldb.debugger_message` 等扩展接口，可用于后续制作语言专用调试面板；
- 但 CodeLLDB 的 DAP Variables/Scopes/Watch 项来自 LLDB 原生 frame variables/SBValue 与表达式求值。插件注册的 LLDB Python 命令和自定义数据不会自动变成 DAP 变量，CodeLLDB 也没有公开的“向原生 Variables 面板注入任意语言变量”的接口。`lang_support` 是扩展内置语言支持包，不应作为注入第三方语言变量层的扩展点。

因此，“直接使用 CodeLLDB”可以完成原生执行控制和 DAP 传输，但不能完成 Mobius 语言变量面板、调用栈过滤和 Mobius 表达式求值。需要先把语言信息变成稳定的结构化服务，再由后续 UI/适配层选择消费方式。

**结论**：直接使用 CodeLLDB 作为执行控制/DAP 宿主可行且推荐；把 CodeLLDB 当作 Mobius 变量/作用域/表达式 UI 的现成实现不可行。插件侧当前最缺的是结构化调试服务，之后才是表达式求值、完整值树和 CodeLLDB/VSCode UI 适配层。

## 目标与非目标

**Goals:**

- 为未来的 CodeLLDB webview、VSCode 扩展或自定义 DAP 适配器提供传输中立的 Mobius 语言调试模型；
- 暴露语言帧、作用域、变量和值引用，并支持用户 class 字段的逐层展开；
- 保留现有 `biu` 命令的所有行为与输出，只让它们共享新的读取模型；
- 保持读取只读、无 GC 分配、无异常副作用和 stop 内句柄安全；
- 明确 CodeLLDB 能直接承担和不能直接承担的部分，为后续集成 change 划定边界。

**Non-Goals:**

- 不实现 VSCode 扩展、DAP 服务器/适配器、CodeLLDB webview 或任何 CodeLLDB 专属 UI；
- 不向 CodeLLDB 原生 Variables/Scopes/Watch 面板注入 Mobius 变量；
- 不实现 Mobius 表达式求值、Watch 求值或变量写入；
- 不生成完整 DWARF 变量/类型/词法块 DI，也不改变阶段 2 metadata schema；
- 不展开 List/Dict/Set、函数/闭包/class 对象等尚未建模的值树（本 change 只要求用户 class 数据成员）；
- 不处理 `run` 的 JIT 调试、多线程扩展或 DAP 请求生命周期。

## 决策

### 1. CodeLLDB 定位：执行控制宿主，不是语言变量 UI

选择 CodeLLDB 作为**可选的执行控制与 DAP 宿主**，不把它当作 Mobius 语言变量的直接实现。理由：

- launch、断点、单步、原生栈和寄存器/内存查看是 LLDB/CodeLLDB 已经成熟的部分，单独重写没有收益；
- 语言变量存在于运行时 `var_desc` 和 closure 中，CodeLLDB 的原生变量面板没有读取这些对象的路径；如果强行生成完整 DWARF DI，会把 GC 帧/闭包布局和调试器 ABI 耦合，风险远高于阶段 3 当前需要；
- CodeLLDB 的 Python 宿主和 webview 能力足以承载未来语言专用视图，而无需在本 change 中确认最终 UI 形态。

**备选方案：**

- 直接依赖 CodeLLDB 原生 Variables/Evaluate：不可行，除非后续引入完整 DWARF variable/type DI 或让调试代码生成器物化原生变量；这些需要单独设计。
- 立即实现一个完整 DAP 适配器：能获得原生面板控制，但工作量、协议生命周期和 VSCode 扩展分发都不属于当前 change；本 change 的 DAP 形状数据模型为它保留平滑映射。
- 自行实现进程控制：重复 LLDB 已有的能力，不符合项目既有“先用 LLDB”的原则。

### 2. 公开 Python 调试服务，传输层留到后续

在 `tools/lldb/biu_lldb.py` 中暴露模块级 Python 查询函数（实现时作为公开接口，并带独立的服务版本）：

```text
debug_frames() -> list[dict]
debug_scopes(frame_id) -> list[dict]
debug_variables(scope_reference) -> list[dict]
debug_children(value_reference) -> list[dict]
```

返回普通 Python `dict`/`list`，字段遵循 DAP 的语义命名（`id`、`name`、`type`、`value`、`variablesReference` 等），但**不实现 DAP 请求、JSON-RPC 或传输**。调用方必须已经通过 `command script import` 加载插件，并在当前 LLDB Python 进程中调用函数。

理由：

- CodeLLDB 的 Python 表达式和未来的 webview/DAP 桥接层都可以直接调用 Python 函数；
- 不需要先决定 UI 是 CodeLLDB webview 还是自定义 DAP/VSCode 扩展；
- 相比解析命令文本，结构化模型能携带引用、作用域和展开语义，也便于测试。

**备选方案：** 为每个命令提供 JSON 文本输出。它能给外部进程用，但会引入另一套序列化协议，而当前还没有跨进程适配器；本 change 不选择。

### 3. 语言帧、作用域和变量的模型

- `debug_frames()` 返回选中线程中的 Mobius 语言帧，顺序与现有 `biu frames`/LLDB 栈由内向外一致；每帧包含唯一 `id`、函数符号名、源码文件/行和当前选中标记。运行期 C/辅助帧不进入结果。
- 语言帧 `id` 是该语言帧在**当前 stop 内**的句柄，不把 LLDB frame index 直接暴露为长期身份。服务内部记录该句柄对应的 LLDB 帧和运行时 Mobius 帧。
- 帧到运行时帧的解析沿用现有调试帧栈：根据 metadata 中该帧在语言帧序列的位置，沿 `biu_debug_parent_frame` 链走到对应帧；Metadata 和运行时链不一致时必须报错而不是猜测。
- 每帧提供 `Locals` 和（有可见绑定时）`Closure` 两个作用域。`Locals` 合并该帧当前激活的词法作用域槽位，内层同名遮蔽外层；`Closure` 按 closure 链由内向外读取，内层同名遮蔽外层，并排除已被 `Locals` 遮蔽的名字。合并后的可见集合与现有 `biu vars` 及按名查找保持语义一致。
- 变量项包含 `name`、`type`、`value`、`variablesReference`；`variablesReference == 0` 表示不可展开。类型/值摘要沿用阶段 2 的格式化和安全 fallback。

**备选方案：** 直接暴露每个嵌套 block 作为独立 DAP scope。它能展示更细粒度作用域，但当前 CLI 和 metadata 使用“激活作用域 + 遮蔽”的模型；本 change 先保持 `Locals` 的现有可见性语义，避免 UI 适配器改变变量解析结果。

### 4. 用户 class 值按需展开

- 只有值为用户 class 实例且有数据成员时，变量/子值才获得非零 `variablesReference`；
- 展开时通过 `biu_debug_member_count` / `member_name` / `member_type` / `member_value` 和新增的成员值指针读取字段；方法和隐式 `__init__` 的过滤规则与阶段 2 成员检查完全一致；
- 嵌套 class 字段继续拥有自己的引用，可逐层展开，不预先构建完整树；
- 内建 class 实例、`None`、`Int`、`Str`、container、函数对象和其他未支持值只返回摘要，不暴露内部槽。

**备选方案：** 一次调用返回完整递归树。这样会强制在调试器调用栈内遍历整棵图、放大单个查询的耗时和错误面，也不符合 DAP/IDE 按需展开的习惯；不选择。

### 5. 引用表与 stop 生命周期

- 模块内维护服务引用表，按 `(进程, stop id, 线程)` 隔离；每个 stop 有自己的帧、作用域和值引用表；
- 进入新 stop、切换目标/线程或继续运行后，旧表失效；旧引用查询返回明确的“引用已失效/当前 stop 已变化”错误；
- 不在继续运行期间持有可被误用的裸值指针；当前服务只在目标暂停时读取；
- 服务版本号独立于 metadata 版本号，供未来适配层检测能力兼容性。

**备选方案：** 让调用方传回 LLDB frame index + 路径。路径可以避免句柄，但难以表达异构值、引用失效和未来惰性展开；不选择。

### 6. 运行时 ABI 最小增量

在 `src/biu_rt/debug.h/.c` 增加只读成员值指针读取口（例如 `biu_debug_member_value_ptr`），复用现有用户 class 实例解析和数据成员过滤逻辑。它只把指定数据成员归一化后的值指针返回给插件，不新增 GC 对象、不修改异常、不写运行时状态。

不改变编译期 metadata：语言帧、作用域、closure 槽位和 debug 槽已经由阶段 2 提供；新增能力只增加“如何拿到子值指针”的读取面。

### 7. 与 CodeLLDB 的加载和验证边界

- 插件核心不得导入 `codelldb` 或在导入时要求 CodeLLDB 存在；用 `command script import` 在纯 `lldb-20` 中加载仍须可用；
- CodeLLDB 的验证方式是后续集成 change 的输入：在 `initCommands` 中加载插件，验证 `biu` 命令与 Python 服务可调用；验证结果和限制写入文档，不把 CodeLLDB 变成测试硬依赖；
- 不在本 change 中实现 `codelldb.create_webview`。未来集成层可以在 CodeLLDB 的调试器 Python 中调用服务并渲染 webview；如果最终要求原生 Variables/Watch，则需另行决定自定义 DAP 适配器或原生 DI 路线；
- CodeLLDB 的 `expressions: python` 可以调用服务函数，但这不等于 Mobius 表达式求值：要支持 `p.x` 或完整 Mobius 语法作为 Watch 表达式，还需要独立的 Mobius 求值 change 和 UI 求值入口。

### 8. 现有命令保持兼容

现有 `biu frames`、`biu vars`、`biu print <name>`、`biu print <obj>.<member>`、`biu members <name>` 继续使用相同的底层解析和格式化函数；它们只是改变内部复用方式，不改变输出文本、错误消息或作用域语义。服务层可以增加引用字段，但 CLI 仍保持阶段 2 的文本格式。

## 后续阶段仍需要的功能

本 change 完成后，直接使用 CodeLLDB 仍不能单独完成“完整 Mobius 调试体验”。后续独立 change 至少需要：

1. **Mobius 表达式求值**：在当前帧上下文中解析并求值变量引用、成员路径、字面量和语言表达式，供 Watch/Evaluate 或语言专用输入框使用；不能复用 CodeLLDB 的 C++/Python 求值器；
2. **更完整的值树**：List/Dict/Set、字符串/迭代器、函数/闭包/class 对象和泛型类型参数的只读子值；
3. **UI 或适配层**：CodeLLDB Python webview 的停点刷新/面板实现，或自定义 DAP 适配器/VSCode 扩展。若只接受 CodeLLDB 原生 Variables 面板，则还需要原生变量物化/完整 DWARF DI 的独立设计；
4. **可选的原生栈过滤/线程扩展**：本 change 只提供语言帧查询；CodeLLDB 原生调用栈仍会显示运行期 C 帧，界面层若要过滤需消费语言帧或使用自有栈视图。

## Risks / Trade-offs

- **CodeLLDB 的 Python/webview API 不是稳定的 DAP 公共契约** → 服务核心保持纯 Python 和 LLDB API；未来集成层单独 pin CodeLLDB 版本并做兼容测试，不让核心依赖 CodeLLDB。
- **用户可能误以为 CodeLLDB 原生 Variables 面板会自动显示 Mobius 变量** → 文档明确说明边界，集成验收把“服务调用/语言帧”与“原生面板”分开验证。
- **引用失效与新 stop 切换** → 用进程 stop id 和线程键隔离；测试必须覆盖继续运行后的旧句柄查询。
- **裸指针在目标恢复后失效** → 查询只在暂停时执行；句柄不跨 stop，继续运行时惰性失效。
- **任意语言帧到运行时帧的映射依赖调试帧栈顺序** → 映射失败返回错误，不能降级为读取相邻帧；现有 metadata/runtime 测试增加外层帧回归。
- **客户端可能依赖服务字典字段** → 明确服务版本号与字段契约；本 change 只承诺 DAP 语义的关键字段，不把内部 Python 对象结构暴露为稳定 ABI。
- **无表达式求值导致 Watch/Evaluate 仍不可用** → 在设计和用户文档中列为后续 change，避免把“变量面板可读”误认为“完整调试体验”。
- **现有命令改造可能改变输出** → 所有既有 `biu` 命令保留回归测试，服务/CLI 结果一致性纳入测试。

## Migration Plan

这是附加式改动：新增只读运行时 ABI 和插件 Python 服务，不修改 metadata 格式，也不修改语言语义。现有命令继续可用，纯 LLDB 与 CodeLLDB 都可以选择加载插件。回滚时删除服务 API 与新增读取口即可，不涉及数据迁移；`biu` 命令原有行为不依赖新服务。

## Verification

- 运行时 C++ 测试覆盖新增成员值指针读取、嵌套 class 字段、无 GC 分配/异常保持；
- LLDB Python 集成测试覆盖语言帧、Locals/Closure 可见性、遮蔽、外层帧、class 字段递归展开、旧引用失效以及现有命令回归；
- 用本机 CodeLLDB 1.12.1 做一次手工加载验证：用 `initCommands` 导入插件，确认调试器命令与 Python 服务可调用，并记录原生 Variables/Scopes 的限制；
- 更新插件/调试/路线文档后执行全量测试和 `openspec validate`。

## Open Questions

- 后续是否真的需要 Mobius 变量出现在 CodeLLDB 原生 Variables 面板？如果需要，必须另立“原生变量物化/完整 DWARF DI”或自定义 DAP 适配器 change；本 change 不阻塞该决策。
- 未来选择 CodeLLDB Python webview 还是自定义 DAP 适配器作为 VSCode 最终界面形态，留到集成 change 验证；两者都消费本 change 的结构化服务。
