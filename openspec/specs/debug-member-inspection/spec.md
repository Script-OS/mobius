# debug-member-inspection Specification

## Purpose

为 LLDB 中的 Mobius class 实例增加只读的数据成员枚举与按成员名读取能力，补充阶段 2 的帧/closure 变量查看。

## Requirements

### Requirement: 实例数据成员读取接口

调试构建中的运行时 MUST 提供只读读取口，对当前帧可解析的 class 实例枚举其数据成员、按成员名定位成员，并读取成员名、类型约束、值和原始值指针。读取操作 MUST NOT 修改语言层状态、异常、GC 可达性或程序输出，也不得分配 GC 对象。

#### Scenario: 读取实例字段

- **WHEN** 目标程序停在一个 class 实例的断点处，插件请求该实例的数据成员
- **THEN** 读取口返回合并后的实例成员表中的字段项，并可读取每个字段的名称、类型和当前值

#### Scenario: 无副作用读取

- **WHEN** 运行时读取口被用于枚举或按名读取成员
- **THEN** 目标程序的 `ctx->exception`、GC 堆用量和可达对象图保持不变

### Requirement: 数据成员识别与继承合并

数据成员 MUST 来自实例所属 class 的合并实例成员索引表，包含 `let` / `const` 字段及其 mixin/继承来的同名字段合并结果；实例方法和隐式的空 `__init__` MUST 不列入数据成员。成员行为空约束的 `None` 类型字段 MUST 仍可作为数据成员读取。

#### Scenario: 字段混入与继承

- **WHEN** class 通过 `mixin` 继承字段，且派生类覆盖同名约束
- **THEN** 实例成员读取使用合并后的索引表，字段名只出现一次，值和类型与实例槽一致

#### Scenario: 方法不列入成员变量

- **WHEN** class 同时定义实例字段和实例方法
- **THEN** 成员枚举只包含字段，方法不会作为数据成员出现

#### Scenario: 类型为 None 的字段

- **WHEN** class 定义了约束为 `None` 的数据成员
- **THEN** 该字段仍被识别为数据成员，并按 `None` 类型显示

### Requirement: `biu members` 命令

LLDB 插件 MUST 注册 `biu members <name>` 命令。命令 MUST 使用与 `biu print <name>` 相同的当前选中 Mobius 帧词法查找解析基变量；找到 class 实例后，按合并成员索引顺序输出每个数据成员，格式为 `基变量.成员: 类型 = 值`。没有数据成员时输出 `(no visible members)`。

#### Scenario: 列出实例字段

- **WHEN** 当前选中帧中变量 `p` 是一个 class 实例，执行 `biu members p`
- **THEN** 输出 `p.<字段名>: <类型> = <值>` 形式的字段列表，顺序与 class 实例成员索引一致

#### Scenario: 空实例

- **WHEN** 变量指向一个没有数据成员的 class 实例
- **THEN** 命令输出 `(no visible members)`，而不是错误

#### Scenario: 非实例值

- **WHEN** 变量是整数、字符串、列表、class 对象、module 或 `None` 等非 class 实例值
- **THEN** 命令返回清晰错误，不崩溃且不修改目标程序

### Requirement: `biu print` 成员路径

`biu print <name>` MUST 继续支持原有词法变量查找；当参数为一个点分成员路径 `基变量.成员` 时，MUST 解析基变量后读取该数据成员并显示完整路径、类型和值。成员路径 MUST 只支持一级成员，MUST NOT 求值任意表达式或修改值。

#### Scenario: 按名读取字段

- **WHEN** 当前帧中变量 `p` 是 class 实例且存在数据成员 `x`，执行 `biu print p.x`
- **THEN** 输出 `p.x: <类型> = <值>`

#### Scenario: 成员不存在

- **WHEN** 执行 `biu print p.missing` 或请求一个方法名
- **THEN** 命令返回清晰错误，目标程序仍可继续执行

#### Scenario: 非实例基变量

- **WHEN** 执行 `biu print n.x`，其中 `n` 的值不是 class 实例
- **THEN** 命令返回清晰错误，而不是显示其他变量或崩溃

#### Scenario: 多级成员路径

- **WHEN** 执行 `biu print p.child.x` 这样的多级成员路径
- **THEN** 命令返回清晰错误，说明当前只支持一级成员路径

### Requirement: 成员值格式化与兼容性

成员值 MUST 复用 `biu vars` / `biu print` 的基础值格式化规则：`None`、任意精度 `builtin.Int`、带转义的 `builtin.Str` 按既有格式显示，其他值使用安全的类型/地址摘要。未使用 `-g` 或缺少活动 Mobius 帧时的错误语义 MUST 与现有插件命令一致；`biu vars`、`biu frames` 和不带点的 `biu print` 行为 MUST 保持不变。

#### Scenario: 基本值类型

- **WHEN** 实例字段分别是 `None`、大整数、含转义的字符串、列表或嵌套对象
- **THEN** 成员输出遵循现有格式，复杂值显示安全摘要而不崩溃

#### Scenario: 默认构建和现有命令

- **WHEN** 在非调试构建目标上执行成员命令，或执行 `biu vars` / `biu frames` / `biu print p`
- **THEN** 前者返回清晰的缺少调试信息错误，后者的现有输出行为不变
