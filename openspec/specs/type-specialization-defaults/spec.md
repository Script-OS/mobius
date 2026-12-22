# type-specialization-defaults Specification

## Purpose

`type-specialization-defaults` 定义类型特化参数尾部省略、默认值求值与约束，以及“泛型类必须显式特化”的实例化语义。

## Requirements

### Requirement: 类型特化可为尾部参数填充默认值

`biu_type_spec` MUST 接受实参数不大于 `spec_desc` 参数数；显式实参数与参数数相等或更少。对每个尾部缺失参数，MUST 使用该参数 `BIU_PARAM_DEFAULT_OFF` 中的默认值工厂产生实参；工厂结果 MUST 是类型对象并满足该参数的约束。

MUST 拒绝以下形态：显式实参数大于参数数；缺失参数没有默认工厂；默认工厂置错；默认结果不满足约束。显式实参 MUST 仍按原约束校验。

#### Scenario: 尾部省略

- **WHEN** `class C{T: Any, U: Any = Int}` 特化为 `C{Str}`
- **THEN** 得到 `C{Str, Int}` 的 type_spec，两层实参按序为 Str、Int

#### Scenario: 全部省略

- **WHEN** `class C{T: Any = Int, U: Any = Int}` 特化为 `C{}`
- **THEN** 得到 `C{Int, Int}` 的 type_spec

#### Scenario: 缺失参数无默认值

- **WHEN** `class C{T: Any, U: Any}` 特化为 `C{Int}` 或 `C{}`
- **THEN** 类型特化失败并置错，不产生 type_spec

#### Scenario: 默认值不满足约束

- **WHEN** `class C{T: Int = Str}` 特化为 `C{}`
- **THEN** 类型特化失败，默认结果不满足 Int 约束

### Requirement: class / def 类型参数默认值使用既有语法

源码 MUST 接受既有 `argItem` 形式的类型参数默认值：

```text
class C{T: Constraint = DefaultExpr}: ...
def f{T: Constraint = DefaultExpr}(...) -> ...: ...
```

`def` 的 SemanticCheck MUST NOT 再拒绝类型参数默认值；`class` 的 `$IR/class_spec` MUST 生成包含名、约束和默认值工厂的 `spec_desc`。默认表达式 MUST 在类型特化时惰性求值，而不是在 class / def 定义时求值；求值 MUST 使用定义处 closure。默认表达式结果 MUST 是满足约束的类型；类型参数默认值不绑定同名类型参数的值，也不得依赖后续类型参数。

#### Scenario: def 默认类型参数

- **WHEN** 定义 `def f{T: Any = Int}(x: Any) -> Any` 并调用 `f{}(1)`
- **THEN** `f{}` 先特化为 `f{Int}`，随后调用成功

#### Scenario: class 默认类型参数

- **WHEN** 定义 `class C{T: Any = Int}: pass` 并实例化 `C{}()`
- **THEN** 先得到 `C{Int}` 的 type_spec，再构造 C 实例

#### Scenario: 默认值捕获定义处作用域

- **WHEN** 在局部作用域定义默认表达式引用该作用域的类型变量，并随后特化省略该参数
- **THEN** 默认 thunk 在特化时读到定义处 closure 的值

#### Scenario: 默认值不满足约束

- **WHEN** 默认表达式求值结果不是类型，或不满足参数约束
- **THEN** 特化失败并置错，不创建 type_spec

### Requirement: 带类型参数的类必须显式特化

`biu_new` MUST 只拒绝对带**非空** `spec_desc` 的裸 class 实例化；只有 type_spec（由 `{}` 特化产生）可作为这种类的实例化目标。`spec_desc` 为 NULL（未声明类型特化参数列表）或为空元组（空 `{}`）的普通 class MUST 保持既有行为，`C()` MUST 合法。`List()` MUST 失败；`List{}()` 与 `List{Int}()` MUST 成功。默认值填充 MUST NOT 让裸泛型类被隐式特化。

#### Scenario: 无类型参数列表的普通类

- **WHEN** 定义 `class Plain: pass` 并执行 `Plain()`
- **THEN** 构造成功，不要求写 `Plain{}()`

#### Scenario: 空类型参数列表的普通类

- **WHEN** 定义 `class Plain{}: pass` 并执行 `Plain()`
- **THEN** 构造成功；空 `{}` 不产生非空 spec_desc

#### Scenario: 裸 List 非法

- **WHEN** 执行 `List()`
- **THEN** 实例化失败并置错，不创建 List 实例

#### Scenario: 显式空特化

- **WHEN** 执行 `List{}()`
- **THEN** 先由 Elem 默认值得到 `List{Any}`，再成功构造实例

#### Scenario: 显式实参

- **WHEN** 执行 `List{Int}()` 或 `List{Str}()`
- **THEN** 分别成功构造对应 Elem 的 List

### Requirement: List 的 Elem 默认值为 Any

`builtin.List` 的 `Elem` 参数 MUST 注册默认工厂返回 `builtin.Any`。`List{}()` MUST 等价于 `List{Any}()`；List 的布局、方法、Index ref 与迭代器语义 MUST 不变。

#### Scenario: 默认 Elem 可容纳任意元素

- **WHEN** 执行 `let l: Any = List{}()` 并 push 一个 Int 与一个 Str
- **THEN** 两次 push 都按 `Any` 约束成功，`size()` 为 2

#### Scenario: 显式 Elem 保持约束

- **WHEN** 执行 `List{Int}()` 并 push Str
- **THEN** push 失败并置错，List 不被修改

### Requirement: 缺省填充不改变显式特化语义

显式提供全部参数时 MUST 与既有 `biu_type_spec` 行为一致；不得把省略规则应用到非尾部、具名类型实参或已有 type_spec 的层结构。既有 type_spec 的层数、实参顺序与显式实参约束校验 MUST 保持；特化类型之间的类型等价关系由 `type-specialization-equivalence` 能力定义。

#### Scenario: 全显式不调用默认工厂

- **WHEN** 对 `C{T: Any = Int, U: Any = Str}` 特化 `C{Bool, Bool}`
- **THEN** 两个默认工厂都不被调用，实参为 Bool、Bool

#### Scenario: 具名类型实参仍不支持

- **WHEN** 编译 `x{T = Int}`
- **THEN** 仍按既有规则报“具名类型实参尚未实现”，不尝试默认填充

#### Scenario: 不允许中间空洞

- **WHEN** 对 `C{T: Any = Int, U: Any}` 特化 `C{}`
- **THEN** 失败；只允许省略尾部，且缺失的 U 没有默认值
