# self-keyword Specification

## Purpose

定义 `self` 作为保留关键字和运行期值表达式的语义，使其在用户定义的函数体中读取当前函数对象自身的 `self` 槽，并明确实例方法、类方法、普通函数和嵌套函数中的取值规则。

## Requirements

### Requirement: self 是保留且只读的关键字

`self` MUST 成为保留关键字，MUST NOT 用作参数名、局部变量名、成员名、具名实参名或普通标识符。`self` MUST 只能作为函数体内的只读值表达式使用；在函数体外使用 `self` MUST 导致编译失败。

#### Scenario: self 不能作为参数名

- **WHEN** 声明 `def f(self: Int) -> Int: return self`
- **THEN** 编译失败；`self` 不被接受为参数标识符

#### Scenario: 函数体外不能使用 self

- **WHEN** 在模块顶层表达式中读取 `self`
- **THEN** 编译失败，不生成可执行产物

#### Scenario: self 不可赋值

- **WHEN** 在函数体内把 `self` 作为赋值目标
- **THEN** 编译失败，`self` 保持只读关键字语义

### Requirement: self 读取当前函数对象自己的 self 槽

在任意用户定义的 `def` 函数体中，`self` MUST 求值为当前函数对象自身保存的 `self` 槽。实例方法与 `__init__` 的 `self` MUST 是当前实例；`@classmethod`、`@op` 实现、模块级/普通函数和嵌套函数中的 `self` MUST 是该函数自己未被绑定的槽值 `None`。该规则 MUST NOT 使用 `Self` 类型上下文，也 MUST NOT 从外层实例方法捕获实例。

#### Scenario: 实例方法读取当前实例

- **WHEN** 实例方法返回 `self`，或通过 `self` 读取实例字段
- **THEN** 读取到调用该方法的当前实例及其字段

#### Scenario: __init__ 读取当前实例

- **WHEN** `__init__` 通过 `self` 写入实例字段，随后构造该类的实例
- **THEN** 字段写入发生在该实例上，构造后的实例可以读到写入值

#### Scenario: 类方法与普通函数读取 None

- **WHEN** `@classmethod` 或普通 `def` 返回 `self`
- **THEN** 得到 `None`，而不是所属类对象或错误

#### Scenario: 运算符实现读取 None

- **WHEN** 类中的 `@op` 实现读取 `self`
- **THEN** 得到 `None`，而不是所属类对象或实例

#### Scenario: 嵌套函数拥有自己的 self

- **WHEN** 实例方法内定义并调用一个嵌套函数，嵌套函数返回 `self`
- **THEN** 得到 `None`，而不是外层实例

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

### Requirement: self 与 Self 类型占位符保持区分

小写 `self` MUST 是读取接收者的值表达式；大写 `Self` MUST 继续表示当前类型。小写 `self` 与 `Self` 的值语义 MUST NOT 混用；`Self` 在具有当前类型上下文的函数体中的解析遵循“Self 在具有当前类型上下文的方法体中解析”。

#### Scenario: 方法与约束同时使用 self 和 Self

- **WHEN** 方法使用 `Self` 约束参数或返回类型，同时使用小写 `self` 读取实例
- **THEN** `Self` 按当前类型解析，`self` 得到实例值，二者不混用
