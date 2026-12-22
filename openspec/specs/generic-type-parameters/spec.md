# generic-type-parameters Specification

## Purpose

定义泛型 `def` / `class` 声明的类型参数在其声明作用域内的可用性和运行期解析，使类型参数可以用于值参数约束、返回约束、类成员约束和函数/类体，并在特化调用与实例化时解析为该次特化的实际类型。

## Requirements

### Requirement: 类型参数在声明作用域内可用

`def` / `class` 声明的类型参数 MUST 在其声明的值参数约束、返回约束、类成员约束以及函数/类体内作为类型名或运行期类型值解析；特化调用与实例化 MUST 将其解析为当前特化的实际类型实参。类型参数名 MUST 是只读声明绑定，使用它 MUST NOT 被当作未定义标识符。

#### Scenario: 值参数约束与返回约束使用类型参数

- **WHEN** 声明 `def same{T: Any}(x: T) -> T: return x` 并分别调用 `same{Int}(1)` 与 `same{Str}(1)`
- **THEN** 前者成功并返回 Int；后者在参数约束检查处失败

#### Scenario: 函数体读取类型参数的实际类型值

- **WHEN** 声明 `def type_of{T: Any}() -> Any: return T` 并调用 `type_of{Int}()`
- **THEN** 返回值是 Int 类型对象，且 `is Int` 为真

#### Scenario: 类成员约束使用类类型参数

- **WHEN** 声明 `class Box{T: Any}: let value: T = None`，实例化 `Box{Int}`，并先向 `value` 写入 Int、再写入 Str
- **THEN** Int 写入成功，Str 写入失败且原值不变

#### Scenario: 类型参数名只读

- **WHEN** 在某个声明的函数体内尝试对类型参数名赋值
- **THEN** 编译失败，不生成可执行产物

### Requirement: 类型参数跨嵌套函数、方法和类方法解析

外层泛型声明的类型参数 MUST 在内层 `def`、泛型类的方法和类方法中可见；运行时 MUST 按该函数或方法所属的外层特化解析，而不是按调用点或嵌套函数自身重新特化。类成员和类方法 MUST 使用其所在类特化的实际类型实参。

#### Scenario: 嵌套函数捕获外层类型参数

- **WHEN** 泛型函数 `outer{T: Any}` 内定义返回 `T` 的内层函数，并调用 `outer{Str}()`
- **THEN** 内层函数返回 Str 类型对象，而不是未定义标识符或调用点类型

#### Scenario: 泛型类的方法使用类类型参数

- **WHEN** 泛型类 `Box{T: Any}` 的实例方法返回 `T`，并对 `Box{Int}` 实例调用该方法
- **THEN** 返回 Int 类型对象

#### Scenario: 泛型类的类方法使用类类型参数

- **WHEN** 泛型类 `Box{T: Any}` 的类方法读取 `T`，并通过 `Box{Str}` 调用
- **THEN** 读取到 Str 类型对象
