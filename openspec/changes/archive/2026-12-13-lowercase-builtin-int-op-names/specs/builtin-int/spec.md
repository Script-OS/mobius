# Spec Delta

## ADDED Requirements

### Requirement: Int 运算符实现函数描述名首字母小写

`builtin.Int` 的每个运算符实现函数描述名 MUST 为 `builtin.Int.` 前缀加**首字母小写**的运算符短名（小驼峰）；`builtin.Operator` 成员名、`__op_table` 索引、arity、参数名与实现函数指针 MUST 保持不变。

#### Scenario: 全部已实现运算符的描述名

- **WHEN** 检查 `builtin.Int` 的 14 个已实现运算符条目对应的函数描述对象
- **THEN** 其名称分别为 `builtin.Int.neg`、`builtin.Int.bitNot`、`builtin.Int.mul`、`builtin.Int.div`、`builtin.Int.mod`、`builtin.Int.add`、`builtin.Int.sub`、`builtin.Int.shiftLeft`、`builtin.Int.shiftRight`、`builtin.Int.bitAnd`、`builtin.Int.bitXor`、`builtin.Int.bitOr`、`builtin.Int.compare`、`builtin.Int.hash`

#### Scenario: 运算符符号与分派不受影响

- **WHEN** 通过 `builtin.Operator.Neg`、`builtin.Operator.BitNot` 等符号或 `~x`、`a + b`、`a < b` 等语法分派 Int 运算符
- **THEN** 运算符符号仍为 PascalCase，分派结果与改名前的数值行为一致，不产生额外运行期错误

#### Scenario: 未实现的槽位保持为空

- **WHEN** 检查 `builtin.Int.__op_table` 的 `Index`、`LogicNot`、`Convert` 槽位
- **THEN** 三个槽位仍为 NULL，且不因函数描述改名而新增实现
