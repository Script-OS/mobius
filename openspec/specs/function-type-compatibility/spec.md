# function-type-compatibility Specification

## Purpose

定义函数类型的兼容判定：当期望函数类型没有参数名时不比较参数名，并统一零参数函数的签名表示，使函数类型字面量可用于 `is` 与类型约束。

## Requirements

### Requirement: 无参数名的函数类型不比较参数名

当函数类型兼容判定的目标一侧（`is` 右操作数或约束类型）的参数没有名字时，判定 MUST 不比较参数名，按位置对应参数。参数数量、双方无默认值、参数约束逆变与返回约束协变 MUST 继续检查。目标函数类型具有参数名时，参数名 MUST 继续按既有规则匹配。该规则只适用于函数类型兼容，不改变接口方法签名的具名参数判定。

#### Scenario: 具名函数匹配无名函数类型

- **WHEN** 声明 `def f(x: Int) -> Int`，并执行 `f is {Int -> Int}` 或将 `f` 绑定到 `{Int -> Int}` 约束
- **THEN** 兼容判定成功；参数名 `x` 不与无名函数类型比较

#### Scenario: 参数类型或返回类型不兼容

- **WHEN** 对 `def f(x: Int) -> Int` 执行 `f is {Str -> Int}` 或 `f is {Int -> Str}`
- **THEN** 兼容判定失败

#### Scenario: 目标函数类型具名时仍比较参数名

- **WHEN** 两个都具有参数名的函数描述对象按函数类型规则比较，且同名位置的参数名不同
- **THEN** 兼容判定失败

### Requirement: 零参数函数与空参数函数类型兼容

没有参数的用户函数与 `{ -> T}` 形式的零参数函数类型 MUST 按等价的零参数签名比较；零参数签名与至少含一个参数的签名 MUST 不兼容。

#### Scenario: 零参数函数匹配零参数函数类型

- **WHEN** 声明 `def g() -> Int`，并执行 `g is { -> Int}` 或将 `g` 绑定到 `{ -> Int}` 约束
- **THEN** 兼容判定成功

#### Scenario: 零参数函数不匹配带参数函数类型

- **WHEN** 对 `def g() -> Int` 执行 `g is {Int -> Int}`
- **THEN** 兼容判定失败
