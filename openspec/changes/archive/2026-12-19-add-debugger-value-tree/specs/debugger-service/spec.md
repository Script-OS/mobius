# Spec Delta

## MODIFIED Requirements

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

### Requirement: 现有命令兼容性

`biu frames`、`biu vars`、`biu print <name>`、`biu print <obj>.<member>` 和 `biu members <name>` MUST 继续可用，并保持变量集合、词法遮蔽、成员范围、值摘要和错误语义；类型特化值的 `type` 显示 MUST 包含泛型实参。现有命令与结构化服务对同一帧、变量和成员的名字、类型、值和成员集合 MUST 一致；结构化服务 MAY 提供命令未列出的容器、函数、class 或迭代器子值树。

#### Scenario: 命令回归

- **WHEN** 在调试构建的 Mobius 断点处分别执行现有命令和结构化服务查询
- **THEN** 命令仍显示变量和成员信息，类型特化值的类型文本包含泛型实参，且变量名、类型、值、成员集合与服务结果一致

#### Scenario: 不支持的输入

- **WHEN** 对非 Mobius 帧、非 class 实例、缺失成员或无调试 metadata 的目标执行现有命令
- **THEN** 命令继续给出原有的清晰错误，不因新服务而崩溃或改变目标

## ADDED Requirements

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

- **WHEN** 变量的值是一个绑定了实例的类方法函数对象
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
