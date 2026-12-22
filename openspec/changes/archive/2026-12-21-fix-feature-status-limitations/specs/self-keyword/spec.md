# Spec Delta

## Purpose

定义 `self` 作为保留关键字和运行期值表达式的语义，使其在用户定义的函数体中读取当前函数对象自身的 `self` 槽，并明确实例方法、类方法、普通函数和嵌套函数中的取值规则。

## ADDED Requirements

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

### Requirement: self 与 Self 类型占位符保持区分

小写 `self` MUST 是读取接收者的值表达式；大写 `Self` MUST 继续表示当前类型的类型占位符，其既有的参数约束、返回约束和 `is` 语义 MUST 不因 `self` 关键字而改变。

#### Scenario: 方法与约束同时使用 self 和 Self

- **WHEN** 方法使用 `Self` 约束参数或返回类型，同时使用小写 `self` 读取实例
- **THEN** `Self` 按当前类型解析，`self` 得到实例值，二者不混用
