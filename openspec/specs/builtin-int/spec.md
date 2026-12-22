# builtin-int Specification

## Purpose

`builtin.Int` 提供任意精度整数在语言层的完整数值能力：算术、比较、位运算与哈希都经既有运算符重载协议分派，使 `+` / `-` / `*` / `/` / `%`、六个比较符、`&` / `|` / `^` / `~` / `<<` / `>>` 以及显式 `Hash` 分派对 Int 可用。

## Requirements

### Requirement: Int 运算符重载覆盖算术、位运算、比较与哈希

`builtin.Int` MUST 为 `Neg`、`Add`、`Sub`、`Mul`、`Div`、`Mod`、`BitNot`、`ShiftLeft`、`ShiftRight`、`BitAnd`、`BitXor`、`BitOr`、`Compare`、`Hash` 提供运算符实现；`Index` 与 `LogicNot` MUST NOT 被重载。六个比较运算符 MUST 统一经 `Compare` 协议求值，不单独注册实现。

#### Scenario: 算术与位运算运算符可求值

- **WHEN** 以两个 `builtin.Int` 操作数分派任一二元算术或位运算符，或以一个 Int 操作数分派任一单操作数算术或位运算符
- **THEN** 分派成功，返回一个 `builtin.Int` 结果且不产生运行期错误

#### Scenario: 六个比较运算符可求值

- **WHEN** 对两个 `builtin.Int` 求值 `LT`、`LE`、`GT`、`GE`、`EQ`、`NEQ` 中任一个
- **THEN** 求值成功并返回 `builtin.Bool` 的 `True` 或 `False`

#### Scenario: 未重载的运算符仍被拒绝

- **WHEN** 对 `builtin.Int` 分派 `Index` 或 `LogicNot`
- **THEN** 分派失败并置运行期错误标志，不返回结果

### Requirement: 非 Int 操作数与非法载荷被拒绝

每个 `builtin.Int` 运算符实现 MUST 只接受合法 `builtin.Int` 实例作为操作数。任一操作数不是 Int、或其 `$impl` 载荷不满足既有不变量时，运算 MUST 失败并置运行期错误标志。

#### Scenario: 非 Int 操作数被拒绝

- **WHEN** 以某个 `builtin.Int` 与一个非 Int 值（如布尔符号量）分派二元运算符
- **THEN** 分派失败，置运行期错误标志且不返回结果

#### Scenario: 非法载荷被拒绝

- **WHEN** 以载荷 `size` 超出容量或最高有效 limb 为零的畸形 Int 实例参与运算
- **THEN** 运算失败，置运行期错误标志且不返回结果

### Requirement: 运算结果是新的规范 Int 实例

成功求值 MUST 返回新的 `builtin.Int` 实例；输入实例 MUST NOT 被修改。数值为零的结果 MUST 采用规范零表示（`$impl.size == 0`，无 limb）。

#### Scenario: 输入不被修改

- **WHEN** 对两个 Int 执行任意算术或位运算后重新读取两个输入
- **THEN** 两个输入的数值与载荷均与运算前一致

#### Scenario: 零结果规范化

- **WHEN** 求值 `1 + (-1)` 或 `0 * 123456789` 等结果为零的运算
- **THEN** 结果载荷的 `size` 为 0 且不携带任何 limb

#### Scenario: 结果是新实例

- **WHEN** 求值 `x + 0` 或 `-(-x)` 等数学上等于输入值的运算
- **THEN** 返回的 Int 实例与输入实例不是同一个对象

### Requirement: 取负、加法、减法与乘法返回精确结果

`Neg`、`Add`、`Sub`、`Mul` MUST 返回精确的数学结果，支持任意精度、跨 limb 的进位与借位，并正确组合符号。

#### Scenario: 跨 limb 进位

- **WHEN** 求值 `18446744073709551615 + 1`（在 64 位 limb 下会跨 limb 进位）
- **THEN** 结果为 `18446744073709551616`，limb 数为 2

#### Scenario: 异号相消为零

- **WHEN** 求值 `123456789012345678901234567890 - 123456789012345678901234567890`
- **THEN** 结果为零且采用规范零表示

#### Scenario: 大数乘法

- **WHEN** 求值 `12345678901234567890 * 98765432109876543210`
- **THEN** 结果为两者精确乘积，各 limb 与十进制展开一致

#### Scenario: 取负

- **WHEN** 对零、正数与负数分别求值 `Neg`
- **THEN** 零仍为零，非零结果的符号翻转且幅值不变

### Requirement: 除法与取余向零截断

`Div` MUST 返回向零取整的商，`Mod` MUST 返回满足 `a = (a / b) * b + a % b`、绝对值小于 `|b|` 且符号随被除数（或为零）的余数。除数为零时 MUST 置运行期错误标志且不返回结果。

#### Scenario: 异号操作数

- **WHEN** 求值 `7 / -2` 与 `7 % -2`
- **THEN** 商为 `-3`、余数为 `1`

#### Scenario: 负被除数

- **WHEN** 求值 `-7 / 2` 与 `-7 % 2`
- **THEN** 商为 `-3`、余数为 `-1`

#### Scenario: 双负数

- **WHEN** 求值 `-7 / -2` 与 `-7 % -2`
- **THEN** 商为 `3`、余数为 `-1`

#### Scenario: 多 limb 除法恒等式

- **WHEN** 对任意两个多 limb 非零 Int 求值 `Div` 与 `Mod`
- **THEN** `(a / b) * b + a % b` 等于 `a`，且 `|a % b| < |b|`

#### Scenario: 除数为零

- **WHEN** 求值 `x / 0` 或 `x % 0`
- **THEN** 运算失败，置运行期错误标志且不返回结果

### Requirement: 位运算采用无限二进制补码

`BitNot`、`BitAnd`、`BitOr`、`BitXor` MUST 把操作数视为无限符号扩展的二进制补码整数：`~x` 恒等于 `-x-1`，负数与任意 Int 的与、或、异或结果必须与补码恒等式一致。

#### Scenario: 取反恒等式

- **WHEN** 分别求值 `~0`、`~1`、`~(-1)`
- **THEN** 结果依次为 `-1`、`-2`、`0`

#### Scenario: 负数与正数按位与

- **WHEN** 求值 `-1 & 3`
- **THEN** 结果为 `3`

#### Scenario: 多 limb 负数位运算

- **WHEN** 以多 limb 负数与多 limb 正数求值 `BitAnd`、`BitOr`、`BitXor`
- **THEN** 结果等于相同操作数在无限二进制补码下的数学结果

### Requirement: 移位语义

`ShiftLeft` MUST 返回 `a × 2^n` 并保留符号；`ShiftRight` MUST 执行算术右移（对负数等价于向负无穷取整除以 `2^n`，高位以符号扩展）。移位计数必须是非负 `builtin.Int`。

#### Scenario: 左移进位

- **WHEN** 求值 `1 << 100`
- **THEN** 结果为 `2^100`，负数左移结果符号不变

#### Scenario: 负数算术右移

- **WHEN** 求值 `-8 >> 1` 与 `-1 >> 100`
- **THEN** 结果依次为 `-4` 与 `-1`

#### Scenario: 大右移饱和

- **WHEN** 对非负 Int 与负 Int 分别求值超过其位宽的 `ShiftRight`
- **THEN** 非负结果为零，负结果为 `-1`

#### Scenario: 负移位计数

- **WHEN** 以负 Int 作为 `ShiftLeft` 或 `ShiftRight` 的计数
- **THEN** 运算失败，置运行期错误标志且不返回结果

#### Scenario: 左移超出可表示上限

- **WHEN** `ShiftLeft` 的结果 limb 数超出运行时可表示的上限
- **THEN** 运算失败，置运行期错误标志且不返回结果

### Requirement: 比较结果经 Compare 协议表达

`Compare` MUST 返回 `builtin.Int`：负值表示左操作数小于右操作数，零表示相等，正值表示大于。六个比较运算符 MUST 由该结果的符号推导 `builtin.Bool.True` / `False`，多 limb 与异号数值必须精确比较。

#### Scenario: 小于与小于等于

- **WHEN** 求值 `1 < 2`、`2 < 1` 与 `1 <= 1`
- **THEN** 依次返回 `True`、`False`、`True`

#### Scenario: 多 limb 与异号比较

- **WHEN** 比较两个多 limb 数值，以及 `-1` 与 `0`、`-2` 与 `1`
- **THEN** 各比较结果与数学大小关系一致

#### Scenario: 相等与载荷容量无关

- **WHEN** 对数学值相同但 `$impl` 容量不同的两个 Int 求值 `EQ`、`LE`、`GE`
- **THEN** 结果分别为 `True`、`True`、`True`

### Requirement: Hash 返回非负 32 位 Int

`Hash` 被显式分派时 MUST 返回 `[0, 2^32)` 范围内的 `builtin.Int`。哈希值 MUST 是数值的函数：数学值相等的 Int 必须得到相同哈希，且与 `$impl` 容量、实例身份及 GC 周期无关；同一数值的重复分派必须得到相同结果。

#### Scenario: 哈希范围

- **WHEN** 对零、正数、负数、多 limb 数分别显式分派 `Hash`
- **THEN** 每次结果都是非负 Int 且数值小于 `2^32`

#### Scenario: 相等数值哈希一致

- **WHEN** 构造数学值相同但容量不同或经历多轮 GC 的两个 Int，并分别分派 `Hash`
- **THEN** 两次哈希值相等

#### Scenario: 重复分派稳定

- **WHEN** 对同一 Int 连续多次显式分派 `Hash`
- **THEN** 每次返回的哈希数值完全相同

### Requirement: 运算符在垃圾回收后仍可用

`builtin.Int` 的运算符实现与重载注册 MUST 在多轮垃圾回收后保持有效，所有运算符的数值行为 MUST 与回收前一致。

#### Scenario: 回收后继续运算

- **WHEN** 在两轮完整垃圾回收后对 Int 求值算术、位运算、比较与 Hash
- **THEN** 各运算均成功且结果与回收前对相同输入的运算结果一致

### Requirement: 失败不破坏操作数与后续运算

任一运算符失败时 MUST 置运行期错误标志、不返回结果，且 MUST NOT 修改操作数。失败之后，对合法 Int 的后续运算 MUST 仍可正常求值。

#### Scenario: 失败后操作数完好

- **WHEN** 求值 `x / 0` 失败后重新读取 `x`
- **THEN** `x` 的数值与载荷保持不变

#### Scenario: 失败后继续运算

- **WHEN** 在一次除零失败之后求值一个合法的加法或比较
- **THEN** 该运算成功并返回正确结果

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
