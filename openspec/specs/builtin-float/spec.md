# builtin-float Specification

## Purpose

`builtin-float` 定义 Mobius 的 64 位 IEEE 754 浮点类型：`$impl` binary64 载荷、`Float()` 零值、Neg/Add/Sub/Mul/Div 算术、Compare 比较协议，以及 Float→Int 的显式转换。

## Requirements

### Requirement: builtin.Float 是默认可见的 binary64 class

`builtin.Float` MUST 为默认可见的 class，导出下标为 22。实例 MUST 以 `$impl` 成员承载恰好 `sizeof(double)`（8）字节的 `biu_bytes`，内容按宿主字节序保存 IEEE 754 binary64；`Float()` MUST 构造 `+0.0`。`$impl` 缺失、非 `biu_bytes` 或长度不是 8 的实例 MUST 被所有 Float 操作拒绝并置运行期错误。

#### Scenario: 类型与零值

- **WHEN** 不导入 builtin 直接求值 `Float()` 并检查结果
- **THEN** 得到一个 `builtin.Float` 实例，`$impl.size == 8`，其 double 值为 `+0.0`

#### Scenario: 默认可见与非法载荷

- **WHEN** 直接引用 `Float`，或构造 `$impl` 长度错误 / 非 bytes 的 Float 实例后参与运算
- **THEN** 类型可解析；非法实例的操作失败并置运行期错误标志

### Requirement: Float 的用户可调用函数描述名首字母小写

`builtin.Float` 暴露给语言层的**所有用户可调用函数**描述名 MUST 为 `builtin.Float.<lowerCamelCase>`：后缀首字符小写、其余词段保持大小写。内部 prefill 与 C 实现函数（`biu_float_*`）不属于此契约。

#### Scenario: 全部 Float 函数描述名

- **WHEN** 检查 Float 的运算符实现与 Convert 函数描述对象
- **THEN** 其名称分别为 `builtin.Float.neg`、`builtin.Float.add`、`builtin.Float.sub`、`builtin.Float.mul`、`builtin.Float.div`、`builtin.Float.compare`、`builtin.Float.convert`

#### Scenario: Int 侧 Convert 名

- **WHEN** 检查 Int→Float 转换的函数描述对象
- **THEN** 其名称为 `builtin.Int.convert`，首字母小写，且不改动其它 Int 函数描述名

### Requirement: Float 实现 Neg/Add/Sub/Mul/Div

`builtin.Float` MUST 实现 `Neg`（一元）、`Add`、`Sub`、`Mul`、`Div`（二元），每个成功结果 MUST 是新的 `builtin.Float`，输入 MUST NOT 被修改。除法 MUST 遵循 IEEE 754：除零产生 `±inf` 或 `NaN`，MUST NOT 置运行期错误。MUST NOT 实现 `Mod` 或其它算术运算符。

#### Scenario: 基本算术

- **WHEN** 对两个 Float 求值 `1.5 + 2.25`、`1.5 - 2.25`、`1.5 * 2.0`、`1.5 / 2.0` 或一元 `-x`
- **THEN** 返回对应数学结果的新 Float，输入不变

#### Scenario: 除零遵循 IEEE

- **WHEN** 求值 `1.0 / 0.0`、`-1.0 / 0.0` 或 `0.0 / 0.0`
- **THEN** 分别得到 `+inf`、`-inf`、`NaN`，且不置运行期错误

#### Scenario: 非 Float 与未实现运算符

- **WHEN** 求值 Float 与 Int 的混合算术，或对 Float 分派 `Mod` / `Index`
- **THEN** 运算失败并置运行期错误标志，不返回结果

### Requirement: Float 经 Compare 提供六个比较运算符

`builtin.Float` MUST 通过 `Compare` 协议实现 `<`、`<=`、`>`、`>=`、`==`、`!=`。比较 MUST 遵循 IEEE 大小关系：`-0.0` 与 `+0.0` 相等，无穷按数学顺序比较；任一操作数为 `NaN` 时 MUST 置运行期错误且不返回结果（Compare 仅能表达三值结果）。非 Float 操作数同样置错。

#### Scenario: 有限值与零

- **WHEN** 比较 `1.0 < 2.0`、`2.0 <= 2.0`、`-0.0 == +0.0`
- **THEN** 六个比较运算符返回与 IEEE 关系一致的 `builtin.Bool`

#### Scenario: 无穷

- **WHEN** 比较 `+inf` 与有限值、`-inf` 与有限值、`+inf == +inf`
- **THEN** 关系与 IEEE 一致，不产生错误

#### Scenario: NaN 与非 Float

- **WHEN** 任一比较操作数为 `NaN`，或操作数不是 Float
- **THEN** 比较失败并置运行期错误标志，不返回 Bool

### Requirement: Float→Int 使用向零截断的显式 Convert

`builtin.Float` MUST 在 `__op_table[Convert]` 注册目标 `builtin.Int` 的实现，使 `convert(floatValue, Int)` 成功返回向零截断的任意精度 Int。`NaN`、`±inf` 或非 Float 源值 MUST 置运行期错误且不返回结果；转换 MUST NOT 修改源 Float。

#### Scenario: 正负截断

- **WHEN** 对 `2.9`、`-2.9` 与 `0.0` 调用 `convert(value, Int)`
- **THEN** 分别得到 Int `2`、`-2`、`0`，源 Float 不变

#### Scenario: NaN / inf / 非 Float

- **WHEN** 对 `NaN`、`+inf`、`-inf` 或非 Float 值调用 `convert(value, Int)`
- **THEN** 转换失败并置运行期错误标志

### Requirement: Float 的非法操作与 GC 生命周期

所有 Float 算术 / 比较 / 转换 MUST 拒绝非 Float 或畸形 `$impl`；失败 MUST 置运行期错误、不返回结果且不修改输入。Float class、运算符实现与 Int 转换入口 MUST 在至少两轮完整 GC 后保持可用。

#### Scenario: 畸形载荷

- **WHEN** 宿主构造 `$impl` 缺失 / 非 bytes / 长度非 8 的 Float 实例并参与运算
- **THEN** 操作失败并置运行期错误标志

#### Scenario: 两轮 GC 后仍可运算

- **WHEN** 对同一 Float 执行 Neg/Add/Compare/Convert，经两轮完整 GC 后再次执行
- **THEN** 结果与 GC 前一致，class / 运算符 / 转换入口仍可解析
