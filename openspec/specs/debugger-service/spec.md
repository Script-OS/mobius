# debugger-service Specification

## Purpose

为未来的 VSCode/CodeLLDB/DAP 集成提供 Mobius 语言级的结构化调试服务：在不依赖原生 DWARF 变量 DIE 的情况下，暴露语言帧、作用域、变量、值引用与用户 class 字段展开，并保持只读和 stop 内句柄生命周期。

## Requirements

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

服务 MUST 将用户 class 实例的数据成员作为可逐层展开的子值；同一实例的嵌套 class 字段 MUST 可继续展开。实例方法、隐式 `__init__` 和内建 class 实例的内部槽 MUST 不作为 class 数据字段；非用户 class 实例的值 MUST 由其他值树规则处理，不得被解释为伪字段。

#### Scenario: class 字段与嵌套字段

- **WHEN** 变量的值是一个包含普通字段和另一个 class 实例字段的用户 class 实例
- **THEN** 服务返回该实例的数据成员子值，并能在该嵌套字段的子值上继续展开，不显示方法或隐式 `__init__`

#### Scenario: 内建值和非展开值

- **WHEN** 变量分别是 `None`、整数、字符串、内建 List 或其他非用户 class 值
- **THEN** 服务不把这些值作为 class 数据成员返回，也不暴露其内部槽位或伪字段；可展开值由对应的容器、字符串或类型规则提供子值，其余保持安全的类型/值摘要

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

`biu frames`、`biu vars`、`biu print <name>`、`biu print <obj>.<member>` 和 `biu members <name>` MUST 继续可用，并保持变量集合、词法遮蔽、成员范围、值摘要和错误语义；类型特化值的 `type` 显示 MUST 包含泛型实参。现有命令与结构化服务对同一帧、变量和成员的名字、类型、值和成员集合 MUST 一致；结构化服务 MAY 提供命令未列出的容器、函数、class 或迭代器子值树。

#### Scenario: 命令回归

- **WHEN** 在调试构建的 Mobius 断点处分别执行现有命令和结构化服务查询
- **THEN** 命令仍显示变量和成员信息，类型特化值的类型文本包含泛型实参，且变量名、类型、值、成员集合与服务结果一致

#### Scenario: 不支持的输入

- **WHEN** 对非 Mobius 帧、非 class 实例、缺失成员或无调试 metadata 的目标执行现有命令
- **THEN** 命令继续给出原有的清晰错误，不因新服务而崩溃或改变目标

### Requirement: 内置容器、字符串与迭代器值树

服务 MUST 为可展开的 `builtin.List` / `builtin.Dict` / `builtin.Set`、`builtin.Str` 和内建迭代器返回只读子值，并允许子值继续递归展开；List 按索引顺序、Set/Dict 按插入顺序保持稳定顺序，Dict 条目 MUST 同时暴露 key 和 value，迭代器 MUST 暴露底层容器与当前位置。标量、未知或畸形值 MUST 安全降级为无子值或清晰错误，MUST NOT 把内部实现槽位当作伪数据暴露。

#### Scenario: List 元素与嵌套容器

- **WHEN** 变量的值是一个 List，且其中包含嵌套 List 或用户 class 实例
- **THEN** 服务按索引顺序返回元素子值，并能在嵌套元素上继续递归展开

#### Scenario: Dict 插入顺序与键值

- **WHEN** 变量的值是一个按插入顺序包含多个键值对的 Dict
- **THEN** 服务按插入顺序暴露每个条目的 key 和 value 子值，且键/值可继续展开时保留引用

#### Scenario: Set 插入顺序

- **WHEN** 变量的值是一个按插入顺序包含多个元素的 Set
- **THEN** 服务按插入顺序返回元素子值

#### Scenario: 字符串字符

- **WHEN** 变量的值是一个 `builtin.Str`
- **THEN** 服务按 Unicode 字符返回字符子值，空串没有字符子值，非法 UTF-8 或畸形载荷安全降级

#### Scenario: 迭代器状态

- **WHEN** 变量的值是一个内建 List/Dict/Set/Str 的迭代器
- **THEN** 服务暴露底层容器和当前位置，且底层容器可继续展开；读取不推进迭代器或修改目标状态

### Requirement: 函数、闭包与类型对象值树

服务 MUST 为函数对象、closure、class 对象和类型特化对象返回只读结构子值：函数对象暴露定义点 closure 与绑定的 self（如有），closure 暴露捕获绑定与父 closure，class 对象暴露 mixin 结构，类型特化对象暴露 raw 类型与类型实参。函数签名/默认值、class 成员索引表等未建模的元数据 MUST NOT 被当作值子值返回；上述对象及子值 MUST 可递归展开并遵守只读与 stop 引用规则。

#### Scenario: 函数对象与闭包

- **WHEN** 变量的值是一个捕获了外层局部变量的函数对象
- **THEN** 服务暴露其定义点 closure 子值，并可从 closure 继续查看捕获绑定和父 closure

#### Scenario: 绑定方法

- **WHEN** 变量的值是绑定了实例的类方法函数对象
- **THEN** 服务暴露该 self 子值，且 self 上的用户 class 数据成员可继续展开

#### Scenario: class 与类型特化

- **WHEN** 变量的值是带 mixin 的 class 对象或带实际类型实参的类型特化对象
- **THEN** 服务分别暴露 mixin 结构或 raw 类型与类型实参，且类型实参可递归解析

#### Scenario: 未建模的类型元数据

- **WHEN** 查询函数对象的参数默认值或 class 对象的成员索引表等不在本 change 范围内的类型元数据
- **THEN** 服务不把它们伪装成值子值，返回安全的能力边界或空结果

### Requirement: 泛型类型实参显示

值/类型显示 MUST 为类型特化对象及其指向的值包含实际泛型实参（例如 `builtin.List<builtin.Int>`），并递归解析嵌套类型实参。泛型层数过深、类型结构畸形或出现循环引用时 MUST 有界并安全降级，不崩溃、不无限递归。

#### Scenario: 类型特化值的类型显示

- **WHEN** 变量或字段的类型是 `List{Int}` 等类型特化值，或值是类型特化的 class/函数对象
- **THEN** 其类型文本显示原始类型名与实际泛型实参，例如 `builtin.List<builtin.Int>`

#### Scenario: 嵌套泛型

- **WHEN** 泛型实参本身是类型特化类型或包含嵌套类型特化
- **THEN** 类型显示递归包含嵌套实参，顺序与类型定义一致

#### Scenario: 畸形或过深类型

- **WHEN** 运行时类型结构缺失、畸形、过深或形成循环
- **THEN** 类型显示在有限深度内安全截断或回退到安全摘要，不崩溃、不无限递归
