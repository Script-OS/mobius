# Tasks

## 1. Tokenizer and grammar

- [x] 1.1 在 `src/biuc/constants.cpp` 添加与用户给定正则逐字一致的 `FloatRE`，在 `tokenizer.hpp` 追加 `TokenType::Float` / token 名称 / 规则（顺序 Str → Float → Symbol → Identifier → Int）；更新 tokenizer 测试，验证 `1.5` / `1.` / `.5` / `1e3` / `1E-3` / `1_000.5` / `1e1_0` 为 Float，`1` / `1_000` 为 Int，`1.5x` / `1e+3` / `01.5` 不产生覆盖全串的 Float，`1.5.foo` 为 Float + `.` + Word。
- [x] 1.2 在 `exp.hpp` 追加 `CommonExpId::Float`（末尾）、注册 TokenType::Float → Float，并补 `test/common_exp_test.cpp` 的原子 / 优先级 / `-1.5` 用例，验证通过。

## 2. Lowering and JIT

- [x] 2.1 在 `mlir_util.hpp` 增加 f64 常量 helper 与 `biu_float_from_double` 声明；在 `mlir_exp.hpp` 增加 `irLowerFloat`（去 `_`、规范化 `1.` / `.5`、from_chars + out_of_range 分类、溢出错误、underflow 接受）、Float 表项与峰值；补 JIT 符号表。
- [x] 2.2 新增 `grammar_test/exp/demo_float_literal.biu` 与 `ExpLowering.JitFloatLiteral`：覆盖 `1.5 + .5`、`1e3`、`1e-400`、`-1.5`、Float 字面量作为 Int/Float 运算操作数；新增 `ExpLowering.FloatLiteralErrors` 覆盖 `1e999` 编译错误，验证全绿。

## 3. Integration and documentation

- [x] 3.1 跑全部单元 / JIT / ctest；更新 `docs/grammar/exp.md` 的原子表 / 覆盖矩阵（35/37）、tokenizer 说明、`docs/PROJECT_OVERVIEW.md` 测试计数 / 行数；新增 `docs/grammar/float.md` 或相应字面量章节，说明正则 / 无符号 / `e+` 不支持 / 溢出与下溢语义。
- [x] 3.2 验证 `openspec validate "add-float-literals" --type change --strict` 与 `openspec validate --specs`；确认没有修改 `builtin.Float` 运行时契约。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
