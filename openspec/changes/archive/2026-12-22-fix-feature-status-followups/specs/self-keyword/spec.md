# Spec Delta

## ADDED Requirements

### Requirement: Self 在具有当前类型上下文的方法体中解析

在具有当前类型上下文的用户函数体中——实例方法（含 `__init__`）、`@classmethod` 和 `@op` 实现——`Self` 表达式及以其为约束的类型检查 MUST 解析为当前原始 class（特化类按既有 `Self` 规则取原始 class）。实例方法的当前类型来自接收实例的类，类方法与 `@op` 实现的当前类型来自所属类；解析 MUST NOT 取决于调用点或外层函数。普通函数以及没有自身 Self 上下文的嵌套函数 MUST 继续产生无名 `type_var` 占位符。小写 `self` 的读取规则 MUST NOT 改变。

#### Scenario: 类方法体中的 Self 返回当前类

- **WHEN** 类 `C` 的 `@classmethod` 返回 `Self`，并调用 `C.kind()`
- **THEN** 结果是当前原始类 `C`

#### Scenario: 泛型类类方法中的 Self 取原始类

- **WHEN** 泛型类 `Box{T: Any}` 的 `@classmethod` 返回 `Self`，并通过 `Box{Int}.kind()` 调用
- **THEN** 结果是原始类 `Box`，而不是 `Box{Int}` 特化对象

#### Scenario: 运算符实现体中的 Self 获取所属类

- **WHEN** 类 `C` 的 `@op(Operator.LogicNot)` 实现返回 `Self`，并对 `C()` 求值 `not`
- **THEN** 得到当前原始类 `C`

#### Scenario: 实例方法体中的 Self 解析为实例的类

- **WHEN** 类 `C` 的实例方法返回 `Self`，并分别在 `C()` 与 `D()`（`D` mixin `C`）上调用
- **THEN** 结果分别为 `C` 与 `D`，而不是无名 `type_var`

#### Scenario: 方法体内的 Self 约束和 is 使用当前类型

- **WHEN** 类方法体内执行 `let x: Self = C()`，随后判断 `x is Self`
- **THEN** 约束检查按当前类 `C` 通过，`is` 判定为真

#### Scenario: 普通函数和嵌套函数保留无名 type_var

- **WHEN** 普通 `def` 或方法内的嵌套函数在自身没有 Self 上下文时返回 `Self`
- **THEN** 结果是无名 `type_var` 占位符，不解析为任何 class，也不使用外层方法的 Self 上下文

#### Scenario: 嵌套函数声明中的 Self 不继承外层上下文

- **WHEN** 类方法内定义 `def inner(x: Self) -> Any`，并在类方法内调用 `inner(C())`
- **THEN** `inner` 没有自身的 Self 上下文，其参数约束保留无名 `type_var` 占位符，不按外层类 `C` 解析为可通过的约束

## MODIFIED Requirements

### Requirement: self 与 Self 类型占位符保持区分

小写 `self` MUST 是读取接收者的值表达式；大写 `Self` MUST 继续表示当前类型。小写 `self` 与 `Self` 的值语义 MUST NOT 混用；`Self` 在具有当前类型上下文的函数体中的解析遵循“Self 在具有当前类型上下文的方法体中解析”。

#### Scenario: 方法与约束同时使用 self 和 Self

- **WHEN** 方法使用 `Self` 约束参数或返回类型，同时使用小写 `self` 读取实例
- **THEN** `Self` 按当前类型解析，`self` 得到实例值，二者不混用
