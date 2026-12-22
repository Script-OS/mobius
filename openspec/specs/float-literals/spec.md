# float-literals Specification

## Purpose

`float-literals` 定义 Mobius 源码中的十进制浮点字面量：严格词法形状、commonExp 原子身份，以及到 `builtin.Float` binary64 的舍入 / 范围语义。

## Requirements

### Requirement: 浮点字面量使用指定正则作为独立 token

词法层 MUST 把下列正则匹配的文本识别为独立的 `Float` token，且该规则 MUST 在 Int 规则之前尝试：

```text
^(((((0|([1-9](_?\d+)*))\.(\d(_?\d+)*)?)|(\.\d(_?\d+)*))([eE]-?(0|([1-9](_?\d+)*)))?)|((0|([1-9](_?\d+)*))[eE]-?(0|([1-9](_?\d+)*))))((?![\p{L}\d_])|$))
```

MUST 接受 `1.5`、`1.`、`.5`、`1e3`、`1E-3`、`1.5e10`、`1_000.5`、`1e1_0`；MUST NOT 接受前导 `+`、指数 `e+3`、十六进制浮点或带类型后缀的形式。匹配后不得把 token 前缀拆成 Int + Symbol。

#### Scenario: 合法浮点 token

- **WHEN** 对 `1.5`、`1.`、`.5`、`1e3`、`1E-3`、`1_000.5`、`1e1_0` 逐个分词
- **THEN** 每个整体产出一个 `Float` token

#### Scenario: 与 Int / 标识符区分

- **WHEN** 对 `1`、`1_000` 分词，或对 `1.5x`、`1e+3`、`01.5` 分词
- **THEN** `1` / `1_000` 是 Int；其余不会产生一个覆盖全串的 Float token

#### Scenario: 成员访问边界

- **WHEN** 对 `1.5.foo` 分词
- **THEN** `1.5` 是 Float，后续 `.foo` 不属于该 Float token

### Requirement: Float 是 commonExp 的原子操作数

`CommonExpId` MUST 追加 `Float` 原子，词法 `Float` token（subtype 0、词形通配）MUST 映射到该原子。Float 原子 MUST 与 Int / Str 原子一样可作为表达式操作数参与优先级解析；追加 MUST 保持既有 enum id 数值不变。

#### Scenario: 原子身份

- **WHEN** 解析 `1.5`
- **THEN** 表达式节点 subId 为 `CommonExpId::Float`，且可作为 `1.5 + 2.0` 的左操作数

#### Scenario: 无符号形式

- **WHEN** 解析 `-1.5`
- **THEN** 根节点是一元 `Neg`，其操作数是 Float 1.5；Float token 本身不包含负号

### Requirement: Float 字面量求值为 binary64 Float

求值 Float 字面量 MUST 返回新的 `builtin.Float` 实例，值是按最近 binary64 舍入的十进制值；输入中的 `_` 分隔符 MUST 被忽略。字面量 MUST NOT 修改任何已有对象。

#### Scenario: 精确值

- **WHEN** 求值 `1.5`、`0.5` 或 `1e3`
- **THEN** 得到对应 double 值的 Float，可参与 Float 算术与比较

#### Scenario: 下溢

- **WHEN** 求值 `1e-400` 或小于最小 subnormal 的正字面量
- **THEN** 按最近舍入得到 0 或 subnormal，不产生编译错误

### Requirement: 溢出与非法字面量在编译期失败

字面量解析结果 MUST 为有限 binary64；溢出（如 `1e999`）MUST 在编译期报错，不生成运行期 Float。词法层的非法形状 MUST 按普通不匹配处理（不产生 Float token），不静默截断。

#### Scenario: 溢出

- **WHEN** 编译 `let x: Any = 1e999`
- **THEN** 编译失败并报告浮点字面量超出范围

#### Scenario: 非法形状

- **WHEN** 编译 `1e+3` 或 `01.5`
- **THEN** 不产生 Float 字面量节点；由普通文法错误拒绝
