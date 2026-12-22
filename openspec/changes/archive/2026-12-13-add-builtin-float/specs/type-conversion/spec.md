# Spec Delta

## REMOVED Requirements

### Requirement: 本轮不改变 builtin.Int 的运算符契约

**Reason**: 本 change 为 `builtin.Int` 增加目标 `builtin.Float` 的 Convert 实现，旧要求禁止该行为。

**Migration**: 改用下方「Int 与 Float 的显式转换」要求；`builtin.Int` 的既有 14 个原生运算符保持不变，`__op_table[Convert]` 现在非 NULL。

## ADDED Requirements

### Requirement: Int 与 Float 的显式转换

`builtin.Int` 与 `builtin.Float` MUST 通过 `Operator.Convert` 提供双向显式转换：Int→Float 使用 round-to-nearest、ties-to-even 的最近 binary64（溢出 → 错误）；Float→Int 向零截断为任意精度 Int（NaN / `±inf` → 错误）。两边 MUST 通过 `biu_call_convert` 按**精确目标类型**分派，转换不得修改源对象。

#### Scenario: Int→Float

- **WHEN** 调用 `convert(2, Float)` 或 `convert(-3, Float)`
- **THEN** 分别得到 `2.0` 与 `-3.0` 的 Float，源 Int 不变

#### Scenario: Float→Int

- **WHEN** 调用 `convert(2.9, Int)` 或 `convert(-2.9, Int)`
- **THEN** 分别得到 Int `2` 与 `-2`，源 Float 不变

#### Scenario: 非法转换

- **WHEN** Int→Float 溢出，或 Float→Int 遇到 NaN / `±inf`，或源对象 / 目标类型非法
- **THEN** 转换失败并置运行期错误标志，不返回结果

#### Scenario: 精确目标类型

- **WHEN** 以 `Int` 为该协议的目标请求一个 Float 源，或以非 `Float` / 非 `Int` 的目标请求转换
- **THEN** 不匹配的 Convert 条目不被选择；无精确匹配时置运行期错误
