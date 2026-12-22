# Proposal

## Why

`builtin.Float` 已提供 binary64 类型与 Int→Float 转换，但源码中只能先写 Int 再 `convert`，无法自然表达 `1.5` / `6.02e23` 这类常量。新增浮点字面量文法，使 Float 可以像 Int / Str 一样直接作为表达式原子使用。

## What Changes

- 词法层新增 `TokenType::Float`，使用用户给定的严格正则（单引号仅用于说明，实际为 raw UTF-8 正则）：

  ```text
  ^(((((0|([1-9](_?\d+)*))\.(\d(_?\d+)*)?)|(\.\d(_?\d+)*))([eE]-?(0|([1-9](_?\d+)*)))?)|((0|([1-9](_?\d+)*))[eE]-?(0|([1-9](_?\d+)*))))((?![\p{L}\d_])|$))
  ```

  - 允许 `1.5`、`1.`、`.5`、`1e3`、`1E-3`、`1.5e10`、`1_000.5`、`1e1_0`。
  - 不允许前导 `+`、指数 `e+3`、十六进制浮点；`-1.5` 由一元 `Neg` 解析。
  - 词法规则必须排在 Int 之前；`Float` 与 `Int` / 标识符的边界由正则尾部的 `(?![\p{L}\d_])` 保证。
- 表达式文法：`CommonExpId` 追加 `Float` 原子（尾追加以保持既有 id 数值稳定），注册 `TokenType::Float` → `CommonExpId::Float`；`irExpTable` 增加对应项，峰值按原子 1 槽处理。
- 代码生成：`irLowerFloat` 去掉 `_` 分隔符，按最近 binary64 舍入解析；溢出（如 `1e999`）编译期报错，下溢按正常舍入到 0/subnormal。通过 `biu_float_from_double` 构造 `builtin.Float`，并补 MLIR f64 常量与运行期声明。
- 测试：tokenizer 正反例、commonExp 原子与优先级、JIT 字面量 / 算术 / 比较、溢出编译错误；文档补充浮点字面量语法与限制。
- 不改变 `builtin.Float` 的运行时语义、`convert` 或 Int 字面量；不新增 Float 后缀、NaN/Inf 字面量、十六进制浮点或 `e+` 形式。

## Capabilities

### New Capabilities

- `float-literals`: 浮点字面量的词法 token、commonExp 原子、binary64 舍入/溢出规则与 JIT lowering。

### Modified Capabilities

无：`builtin.Float` 的运行时类型与运算契约不变；本 change 只新增源码字面量到该类型的构造路径。

## Impact

- **修改**：`src/biuc/constants.cpp`（FloatRE）、`src/biuc/tokenizer.hpp`（TokenType::Float / 规则 / 名称表）、`src/biuc/exp.hpp`（Float atom）、`src/biuc/mlir_exp.hpp`（irLowerFloat / 表 / 峰值）、`src/biuc/mlir_util.hpp`（f64 常量 / `biu_float_from_double` 声明）、JIT 符号表、`test/tokenizer_test.cpp` / `test/common_exp_test.cpp` / `test/exp_lowering_test.cpp`、`grammar_test/exp/demo_float_literal.biu`、`docs/grammar/exp.md` / `docs/PROJECT_OVERVIEW.md` / `docs/roadmap.md`。
- **不影响**：`builtin.Float` 的 `$impl` / 运算符 / Convert / GC，`builtin.Int` / `Str` / `List`，既有 Int 与字符串字面量语法。
