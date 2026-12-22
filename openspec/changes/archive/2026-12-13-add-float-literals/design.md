# Design

## Context

Tokenizer 现有规则顺序为 Str → Symbol → Identifier → Int；`WordRE` 里已嵌入同一浮点正则，但没有独立的 Float token / 规则。`commonExp` 只有 Var / Int / Str / Self 四个原子，`CommonExpId` 末尾是 `Ref`（为保持既有 id 稳定而追加）。Float 运行时已提供 `biu_float_from_double(ctx, double)`，但生成端没有 f64 常量 helper，也没有对应 JIT 声明。

## Goals / Non-Goals

**Goals**

- 独立 `TokenType::Float`，严格使用用户给定正则。
- `CommonExpId::Float` 原子，保持既有 enum id 不变。
- 词法 / 文法 / lowering / JIT / 文档测试全链路。
- 最近 binary64 舍入；溢出编译期错误；下溢正常舍入。

**Non-Goals**

- 不引入 Float 负号、`e+`、十六进制浮点、类型后缀、NaN/Inf 字面量。
- 不改变 `builtin.Float` 类型、运算符、Convert 或 Int 字面量行为。
- 不做运行期字符串到 Float 的通用解析 API。

## Decisions

### D1：FloatRE 与 token 顺序

在 `constants.cpp` 新增 `FloatRE`，内容与用户正则逐字一致：

```text
^(((((0|([1-9](_?\d+)*))\.(\d(_?\d+)*)?)|(\.\d(_?\d+)*))([eE]-?(0|([1-9](_?\d+)*)))?)|((0|([1-9](_?\d+)*))[eE]-?(0|([1-9](_?\d+)*))))((?![\p{L}\d_])|$))
```

Tokenizer 规则顺序调整为 **Str → Float → Symbol → Identifier → Int**：

- Float 必须在 Symbol 之前，否则 `.5` 会被拆成 `.` + `5`；
- 必须在 Int 之前，否则 `1.` / `1e3` 会被 Int 截断；
- Identifier 在前不影响（Float 以数字或 `.` 开头）。
- `TokenType::Float` 追加在 `Int` 之后，保持既有 token 枚举值稳定；token 名称表加 `Float`。

### D2：commonExp 原子

`CommonExpId::Float` 追加在末尾（`Ref` 之后），保持既有 id 数值稳定：

- `commonExp->wordTypes` 加 `TokenType::Float`；
- `wordMap[wordKey(TokenType::Float, 0)] = CommonExpId::Float`；
- `irExpTable` 从 36 项扩为 37 项，追加 `{CommonExpId::Float, "Float", ..., &irLowerFloat}`；
- `irExpPeak` 的 Float case 返回 1（原子）；
- 文档覆盖矩阵从 34/36 更新为 35/37（Ref 与 Float 已实现；Await / Range 留空）。

### D3：解析与舍入

`irLowerFloat`：

1. 取 token 原文，删除全部 `_`；
2. 规范化 `1.` → `1.0`、`.5` → `0.5`（便于 `std::from_chars`）；
3. 用 `std::from_chars` 以 `chars_format::general` 解析 double；
4. `result_out_of_range` 时用 `std::strtod` 分类（C locale 假定）：结果为 `±inf` → 编译期错误；结果为 0 / subnormal → 接受；
5. 任何非有限结果 → 编译错误；成功则以该 double 调用 `biu_float_from_double`。

这样覆盖用户选择：最近舍入、溢出错误、下溢正常舍入。非法字符 / 空串由 regex/文法保证；lowering 仍做防御性校验。

### D4：代码生成与运行期声明

- `mlir_util.hpp` 增加 `irF64(builder, double)`（LLVM f64 常量）。
- 增加 `irEnsureDecl("biu_float_from_double", ptr, {ptr, f64})`。
- `irLowerFloat`：
  ```text
  %f = llvm.mlir.constant(<double>) : f64
  %v = llvm.call @biu_float_from_double(%ctx, %f) : (!llvm.ptr, f64) -> !llvm.ptr
  push %v
  ```
- JIT 符号表加入 `biu_float_from_double`（所有使用 JIT 的测试映射；至少 exp_lowering）。
- 不修改 `irStringPtr` / Int 路径。

### D5：测试与文档

- `test/tokenizer_test.cpp`：合法 / 非法 / 边界 / token 名称。
- `test/common_exp_test.cpp`：Float 原子、优先级、无符号形式。
- `test/exp_lowering_test.cpp`：JIT `1.5 + .5`、`1e3`、`1e-400`、`-1.5`；`1e999` 编译错误。
- `grammar_test/exp/demo_float_literal.biu`。
- 更新 `docs/grammar/exp.md` 原子表 / 覆盖矩阵、`docs/PROJECT_OVERVIEW.md` 测试计数 / 行数；按需更新 tokenizer 文档。
- 新增本 change 的 `float-literals` capability，无修改现有 capability。

## Risks / Trade-offs

- FloatRE 放在 Symbol 前会改变 `.5` 的 token 化；这是支持用户正则的必要结果；`1.5.foo` 仍按 Float + `.` + Word 处理。
- `std::from_chars` 的 underflow 返回 `result_out_of_range`，必须用 `strtod` 分类，不能一律报错。
- 尾部 negative lookahead 使 `1.foo` 不匹配 Float，保持 Int + 成员访问；文档明确。
- 新增 `CommonExpId` 尾部值不改变既有 id，但 `irExpTable` 的固定 36 项数组需同步 37。

## Migration Plan

1. 加 FloatRE / token / tokenizer 规则与测试。
2. 加 Float atom / table / peak / lowering / f64 helper / 声明。
3. 加 JIT 符号与端到端测试、溢出错误测试。
4. 更新文档与计数；回滚删除 Float 原子 / token / lowering，不影响既有字面量。
