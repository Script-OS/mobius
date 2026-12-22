# Spec Delta

## Purpose

为未来的 VSCode/CodeLLDB/DAP 集成提供 Mobius 语言级的结构化调试服务：在不依赖原生 DWARF 变量 DIE 的情况下，暴露语言帧、作用域、变量、值引用与用户 class 字段展开，并保持只读和 stop 内句柄生命周期。

## ADDED Requirements

### Requirement: 结构化语言帧视图

插件 MUST 提供结构化的语言帧查询，返回仅包含 Mobius 函数的帧及其名称、源码位置和用于后续查询的帧标识；运行期 C 帧和调试器辅助帧 MUST 不出现。服务 MUST 能把任意语言帧标识映射到对应的运行时 Mobius 帧，包括 LLDB 当前选中的外层帧。

#### Scenario: 嵌套调用栈

- **WHEN** 调试构建程序停在包含多个嵌套 Mobius 函数调用的断点处并查询语言帧
- **THEN** 服务按调用栈顺序返回这些 Mobius 帧及其源码位置，且不包含 `biu_call` 等运行期 C 帧

#### Scenario: 选中外层帧

- **WHEN** 用户在 LLDB 中选择一个外层 Mobius 帧并通过服务查询该帧的作用域
- **THEN** 服务返回该外层帧对应的运行时变量状态，而不是固定返回最内层帧的状态

### Requirement: 作用域与可见变量

服务 MUST 为每个语言帧返回当前生效的词法作用域和 closure 绑定，每个变量 MUST 提供名称、类型显示、值摘要和可选的子值引用。同名变量 MUST 按 Mobius 遮蔽规则只解析到最内层可见绑定；非活动作用域、未初始化槽位和 builtin 默认导出变量 MUST 不出现。

#### Scenario: 局部变量与 closure 绑定

- **WHEN** 当前帧同时存在局部变量、被闭包捕获的变量和模块级绑定且程序停在可执行源码行
- **THEN** 服务返回当前可见的变量集合、对应类型/值摘要，并将可继续展开的值标记为有子值

#### Scenario: 遮蔽与非活动作用域

- **WHEN** 内外层作用域存在同名变量，或程序已经离开某个嵌套块
- **THEN** 服务只返回内层可见绑定，已离开作用域的变量不出现

### Requirement: 用户 class 字段展开

服务 MUST 将用户 class 实例的数据成员作为可逐层展开的子值；同一实例的嵌套 class 字段 MUST 可继续展开。实例方法、隐式 `__init__` 和内建 class 实例的内部槽 MUST 不作为子值；`None`、`Int`、`Str` 和其他不支持的运行时值 MUST 安全地返回无可展开子值。

#### Scenario: class 字段与嵌套字段

- **WHEN** 变量的值是一个包含普通字段和另一个 class 实例字段的用户 class 实例
- **THEN** 服务返回该实例的数据成员子值，并能在该嵌套字段的子值上继续展开，不显示方法或隐式 `__init__`

#### Scenario: 内建值和非展开值

- **WHEN** 变量分别是 `None`、整数、字符串、内建 List 或其他不可展开值
- **THEN** 服务仍返回安全的类型/值摘要，但不返回内部槽位或伪字段

#### Scenario: class 字段过滤规则

- **WHEN** 用户 class 同时包含 mixin/继承字段、`None` 类型字段、函数值字段和实例方法
- **THEN** 子值包含字段并排除实例方法与隐式 `__init__`，字段顺序和类型显示与现有成员查看行为一致

### Requirement: 调试 stop 内的引用生命周期

作用域引用和子值引用 MUST 只在产生它们的调试 stop 内有效。目标继续运行后，旧引用 MUST 被明确拒绝，不得返回陈旧值或崩溃；新 stop 产生的引用 MUST 与旧 stop 隔离。

#### Scenario: stop 内重复展开

- **WHEN** 在同一个 stop 内多次读取同一变量的子值或重复展开已获得的子值引用
- **THEN** 服务返回一致结果，且不需要目标继续运行

#### Scenario: 继续运行后的旧引用

- **WHEN** 读取得到子值引用后让目标继续运行并再次停在新的 stop，然后使用旧引用
- **THEN** 服务返回清晰的失效错误，不返回旧变量的值，也不改变目标状态

### Requirement: 只读与无副作用

结构化服务的所有查询 MUST 只读：MUST NOT 分配 GC 对象、改变 `runtime_ctx` 异常、修改帧/closure/`var_desc`、触发用户代码或改变程序输出。遇到非法帧、缺失值或不可读槽位时 MUST 安全降级为清晰错误。

#### Scenario: 查询不改变运行状态

- **WHEN** 在暂停状态下连续查询语言帧、作用域、变量和 class 子值，然后恢复执行
- **THEN** 目标程序的输出、退出状态和运行时异常语义与未查询时一致，且 GC 堆用量不因读取增长

#### Scenario: 非法或不存在的读取

- **WHEN** 查询不存在的帧、已离开作用域或不可读的槽位
- **THEN** 服务返回错误或空结果，不崩溃且不污染后续查询

### Requirement: CodeLLDB 加载兼容性

插件 MUST 能通过 CodeLLDB 的 `initCommands` 加载，并在其 LLDB Python 环境中调用结构化服务；模块加载 MUST 不要求 CodeLLDB 专属 Python 包存在。服务 MUST 不依赖 VSCode 或 DAP 协议实现。

#### Scenario: 在 CodeLLDB 会话中加载

- **WHEN** 在 CodeLLDB 中使用 `initCommands` 导入插件并停在 Mobius 调试构建的源码断点处
- **THEN** CodeLLDB 的调试器 Python 环境可以调用结构化语言帧/变量服务，现有 `biu` 命令也可用

#### Scenario: 在纯 LLDB 中加载

- **WHEN** 在没有 CodeLLDB 的 `lldb-20` 会话中导入插件
- **THEN** 结构化服务和所有现有命令正常工作，模块导入不因缺少 CodeLLDB 而失败

### Requirement: 现有命令兼容性

`biu frames`、`biu vars`、`biu print <name>`、`biu print <obj>.<member>` 和 `biu members <name>` MUST 继续可用并保持原有输出语义。现有命令与结构化服务对同一帧、变量和成员的结果 MUST 一致。

#### Scenario: 命令回归

- **WHEN** 在调试构建的 Mobius 断点处分别执行现有命令和结构化服务查询
- **THEN** 命令仍显示原有的帧、变量、类型/值和成员信息，且与服务返回的对应数据一致

#### Scenario: 不支持的输入

- **WHEN** 对非 Mobius 帧、非 class 实例、缺失成员或无调试 metadata 的目标执行现有命令
- **THEN** 命令继续给出原有的清晰错误，不因新服务而崩溃或改变目标
