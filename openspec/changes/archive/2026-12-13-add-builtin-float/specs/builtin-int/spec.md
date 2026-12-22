# Spec Delta

## MODIFIED Requirements

### Requirement: Int 运算符实现函数描述名首字母小写

`builtin.Int` 的每个运算符实现函数描述名 MUST 为 `builtin.Int.` 前缀加**首字母小写**的运算符短名（小驼峰）；`builtin.Operator` 成员名、`__op_table` 索引、arity、参数名与实现函数指针 MUST 保持不变。本 change 后共有 15 个已实现条目（新增 `builtin.Int.convert`）。

#### Scenario: 全部已实现运算符的描述名

- **WHEN** 检查 `builtin.Int` 的 15 个已实现运算符条目对应的函数描述对象
- **THEN** 其名称分别为 `builtin.Int.neg`、`builtin.Int.bitNot`、`builtin.Int.mul`、`builtin.Int.div`、`builtin.Int.mod`、`builtin.Int.add`、`builtin.Int.sub`、`builtin.Int.shiftLeft`、`builtin.Int.shiftRight`、`builtin.Int.bitAnd`、`builtin.Int.bitXor`、`builtin.Int.bitOr`、`builtin.Int.compare`、`builtin.Int.hash`、`builtin.Int.convert`

#### Scenario: 运算符符号与分派不受影响

- **WHEN** 通过 `builtin.Operator.Neg`、`builtin.Operator.BitNot` 等符号或 `~x`、`a + b`、`a < b` 等语法分派 Int 运算符
- **THEN** 运算符符号仍为 PascalCase，分派结果与改名前的数值行为一致，不产生额外运行期错误

#### Scenario: 未实现的槽位保持为空

- **WHEN** 检查 `builtin.Int.__op_table` 的 `Index`、`LogicNot` 槽位
- **THEN** 两个槽位仍为 NULL；`Convert` 槽位由本 change 填充为非 NULL 的 `Float` 目标条目

## ADDED Requirements

### Requirement: Int 提供到 Float 的显式 Convert

`builtin.Int` MUST 在 `__op_table[Convert]` 注册目标 `builtin.Float` 的实现，使 `convert(intValue, Float)` 成功返回该整数按 **round-to-nearest、ties-to-even** 舍入后的最近 binary64。结果超出 double 可表示范围时 MUST 置运行期错误且不返回结果；转换 MUST NOT 修改源 Int。

#### Scenario: 精确与舍入

- **WHEN** 对 `0`、`-1`、`2^53` 以及需要舍入的整数调用 `convert(value, Float)`
- **THEN** 返回最近的 binary64（ties-to-even），源 Int 不变

#### Scenario: 溢出与非 Int

- **WHEN** 绝对值超出 double 表示范围，或以非 Int 值调用 `convert(value, Float)`
- **THEN** 转换失败并置运行期错误标志，不返回 Float

#### Scenario: 既有 Int 运算符不受影响

- **WHEN** 在新增 Convert 后求值 Int 的算术、比较、位运算或 Hash
- **THEN** 结果与新增 Convert 前一致
