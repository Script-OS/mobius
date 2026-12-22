# equality-identity-fallback Specification

## Purpose

定义 `==` / `!=` 在缺少可匹配 `Compare` 实现时按对象身份判定，并明确 `Compare` 优先、错误传播、`None` 处理与排序比较不回退的边界。

## Requirements

### Requirement: 相等与不等在无匹配 Compare 时按对象身份回退

对于 `==` 与 `!=`，若任一操作数为 `None`，MUST 按对象身份判定；否则若任一操作数的类存在可匹配的 `Compare` 实现，MUST 使用该实现；左右操作数均无可匹配的 `Compare` 实现时，MUST 按对象身份（解包透明接口视图后的同一对象）判定。身份相同为相等，不同为不相等，结果为 `Bool`。`Compare` 实现被选中后产生的错误 MUST 传播，MUST NOT 回退为身份判定。

#### Scenario: 无 Compare 的相同对象

- **WHEN** 两个没有 `Compare` 实现的值引用同一对象（例如同一用户类实例、同一 `List`、`True` 与 `True`）
- **THEN** `==` 为 `True`，`!=` 为 `False`

#### Scenario: 无 Compare 的不同对象

- **WHEN** 两个没有 `Compare` 实现的不同对象具有相同内容（例如分别构造的 `[1]` 与 `[1]`，或 `True` 与 `False`）
- **THEN** `==` 为 `False`，`!=` 为 `True`，不按内容相等判定

#### Scenario: None 的身份判定

- **WHEN** 比较 `None == None`、`None == 1` 与 `None != 1`
- **THEN** 结果分别为 `True`、`False`、`True`

#### Scenario: Compare 优先

- **WHEN** 两个对象所属类存在可匹配的 `Compare` 实现，且实现判定为相等
- **THEN** `==` 使用 Compare 的结果为 `True`，即使两个对象不是同一对象

#### Scenario: Compare 错误不回退

- **WHEN** 存在可匹配的 `Compare` 实现，但该实现返回非 `Int` 或自身置错
- **THEN** `==` / `!=` 置运行期错误，不回退为对象身份判定

### Requirement: 排序比较不回退到对象身份

`<`、`<=`、`>`、`>=` MUST 继续要求可匹配的 `Compare` 实现；任一操作数为 `None` 或左右操作数均无可匹配的 `Compare` 实现时 MUST 置运行期错误，MUST NOT 使用对象身份、数值大小或真值化作为回退。

#### Scenario: 无 Compare 的排序比较

- **WHEN** 对没有 `Compare` 实现的值（例如 `Bool`、`None` 或无 Compare 的用户类实例）执行 `<`、`<=`、`>` 或 `>=`
- **THEN** 操作置运行期错误，不返回 Bool
