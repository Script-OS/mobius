# builtin-bool Specification

## Purpose

定义 `builtin.Bool` 的逻辑非运算行为，使 `not` 对 `True` / `False` 直接产生相反的布尔符号，而不要求为内建 Bool 注册类运算符重载。

## Requirements

### Requirement: Bool 的 not 使用内建特判

`not` 作用于 `builtin.Bool.True` MUST 产生 `builtin.Bool.False`，作用于 `builtin.Bool.False` MUST 产生 `builtin.Bool.True`。该结果 MUST 不依赖类的 `LogicNot` 重载表；其它值的 `not` 行为 MUST 保持原样，用户类通过 `Operator.LogicNot` 提供的实现 MUST 继续正常分派。

#### Scenario: not 反转布尔符号

- **WHEN** 分别求值 `not True` 与 `not False`
- **THEN** 分别得到 `False` 与 `True`

#### Scenario: not 作用于类型判定结果

- **WHEN** 求值 `not (value is Int)`，其中类型判定结果为 Bool
- **THEN** 对该 Bool 执行逻辑非并返回相反 Bool

#### Scenario: 用户类 LogicNot 仍可用

- **WHEN** 用户类实现 `Operator.LogicNot` 并对其实例执行 `not`
- **THEN** 仍分派到该类实现并返回其结果

#### Scenario: 其它内建值保持不支持

- **WHEN** 对没有 `LogicNot` 实现的内建值（例如 Int）执行 `not`
- **THEN** 仍置运行期异常，不产生隐式真值化或 Bool 结果
