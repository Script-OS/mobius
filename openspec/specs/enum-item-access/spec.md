# enum-item-access Specification

## Purpose

定义枚举对象通过 `E.A` 取得枚举项符号的访问规则，并保持枚举既有元字段及只读类型对象语义。

## Requirements

### Requirement: 枚举对象支持按名访问枚举项

枚举对象 `E` MUST 支持 `E.A` 形式的成员访问，返回名为 `A` 的枚举项符号；返回的符号 MUST 是该枚举的成员并满足 `E.A is E`。该规则 MUST 适用于用户定义的枚举和 `builtin.Bool`、`builtin.Operator` 等内建枚举，且 `E.__name` / `E.__symbols` 等既有元字段 MUST 保持可访问。元字段名与其同名枚举项同时存在时，元字段访问 MUST 优先。

#### Scenario: 用户枚举项访问

- **WHEN** 声明 `enum Color: Red Green` 并读取 `Color.Red`
- **THEN** 得到 `builtin.Color.Red` 符号，且 `Color.Red is Color` 为真

#### Scenario: 内建枚举项访问

- **WHEN** 读取 `Bool.True` 或 `Operator.Add`
- **THEN** 分别得到对应内建枚举项符号，而不是运行期错误

#### Scenario: 枚举元字段保持可用

- **WHEN** 读取 `Color.__name` 或 `Color.__symbols`
- **THEN** 仍得到枚举名和枚举项符号表

### Requirement: 未知枚举项与写入按运行期错误处理

枚举项访问 MUST 是只读操作；对不存在项的 `E.Missing` 读取和对 `E.A` 的写入 MUST 置运行期异常，不得创建新枚举项、修改枚举对象或返回替代值。

#### Scenario: 未知枚举项

- **WHEN** 读取枚举 `Color` 上不存在的 `Color.Blue`
- **THEN** 访问失败并置运行期异常

#### Scenario: 枚举项写入被拒绝

- **WHEN** 执行 `Color.Red = 1`
- **THEN** 写入失败并置运行期异常，枚举及其符号表保持不变
