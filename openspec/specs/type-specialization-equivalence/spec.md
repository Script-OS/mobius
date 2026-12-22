# type-specialization-equivalence Specification

## Purpose

定义类型特化对象的类型等价关系，使分别求值的相同特化能够用于类型约束、`is` 与精确目标类型匹配，同时保持类身份和原始类型扩展语义。

## Requirements

### Requirement: 类型特化按原始类型与实参结构等价

两个类型特化 MUST 在原始类型对象相同、层数相同、每层实参数量与顺序相同且对应类型实参相互等价时视为同一类型。类型实参为类型特化时 MUST 递归应用本规则；其它类型实参 MUST 沿用现有类型等价关系。不同类对象 MUST 保持对象身份语义，MUST NOT 因成员结构相同而被视为同一类。

#### Scenario: 独立求值的相同特化等价

- **WHEN** 在两个位置分别书写 `List{Int}` 并用 `is` 比较两个类型值
- **THEN** 结果为 `True`

#### Scenario: 不同实参的特化不等价

- **WHEN** 比较 `List{Int}` 与 `List{Str}`
- **THEN** 结果为 `False`

#### Scenario: 嵌套特化递归比较

- **WHEN** 比较两个独立书写的 `List{Box{Int}}`
- **THEN** 结果为 `True`；若内层分别为 `Box{Int}` 与 `Box{Str}` 则为 `False`

#### Scenario: 类对象保持身份

- **WHEN** 两个不同的 class 即使声明相同成员，对其实例或类型做 `is` 判定
- **THEN** 它们不会因结构相同而被视为同一类

### Requirement: 类型约束与 is 使用结构等价

变量约束、成员约束、参数与返回约束以及 `is` MUST 将结构等价的类型特化视为同一类型。实例 MUST 满足结构等价的特化约束，并继续满足其原始类型约束；结构不同的特化 MUST NOT 互相满足。

#### Scenario: 特化实例满足新求值的同构约束

- **WHEN** 执行 `let l: List{Int} = List{Int}()`
- **THEN** 约束检查成功，赋值完成

#### Scenario: 不同实参约束拒绝

- **WHEN** 执行 `let l: List{Str} = List{Int}()`
- **THEN** 约束检查失败并置运行期错误，赋值不完成

#### Scenario: 原始类型约束保持

- **WHEN** 将 `List{Int}()` 的实例赋给 `List` 类型的约束或执行 `is List`
- **THEN** 原始类型约束继续满足

### Requirement: 精确目标类型匹配使用结构等价

`convert(obj, target)` 的精确目标类型匹配 MUST 将结构等价的类型特化视为相同目标类型，MUST NOT 因扩展或可赋值关系选择实现。声明返回类型与请求目标结构等价时 MUST 选中该实现；结构不同时 MUST 不选中。

#### Scenario: 结构等价的转换目标命中

- **WHEN** 源类注册了声明返回类型为 `Box{Int}` 的转换，调用 `convert(obj, Box{Int})` 时目标为另一次求值的 `Box{Int}`
- **THEN** 该转换实现被选中并执行

#### Scenario: 不同特化目标不命中

- **WHEN** 源类只注册返回类型为 `Box{Int}` 的转换，请求目标为 `Box{Str}`
- **THEN** 不选中该实现，转换失败
