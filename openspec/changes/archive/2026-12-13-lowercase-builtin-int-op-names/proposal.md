# Proposal

## Why

`builtin.Int` 的 14 个运算符实现函数在函数描述对象中使用 PascalCase 短名（如 `builtin.Int.Neg`、`builtin.Int.BitNot`、`builtin.Int.ShiftLeft`），与一般函数命名约定（首字母小写）以及 builtin 已有的函数名（`builtin.op`、`builtin.convert`、`builtin.Int.__prefill`）不一致。该名字会出现在内省 / 诊断信息中，当前的不一致会增加阅读和工具处理成本。

本次只统一这些**函数描述名**，不改变运算符符号、`__op_table` 索引、arity、参数名、分派链路或任何数值语义。

## What Changes

- 将 `builtin.Int` 的 14 个运算符实现函数描述名从 `builtin.Int.<PascalCase>` 改为 `builtin.Int.<lowerCamelCase>`，例如：
  - `builtin.Int.Neg` → `builtin.Int.neg`
  - `builtin.Int.BitNot` → `builtin.Int.bitNot`
  - `builtin.Int.ShiftLeft` → `builtin.Int.shiftLeft`
  - `builtin.Int.Compare` → `builtin.Int.compare`
- 保留 `builtin.Operator` 的成员名（`Neg` / `BitNot` / …）、`__op_table` 槽位、arity、参数名与实现函数指针不变。
- 增加命名契约的规范要求，并在测试中逐一断言 14 个函数描述名。
- 同步更新 `docs/runtime/bigint.md` 中的函数对象命名说明。
- **BREAKING**（仅限可内省的函数描述名字符串）：依赖旧 PascalCase 名字的工具或诊断文本需要改用小驼峰形式；运算符语法、分派结果、错误行为与 Int 数值结果均不受影响。

## Capabilities

### New Capabilities

无。

### Modified Capabilities

- `builtin-int`: 新增「运算符实现函数描述名首字母小写」的命名要求；既有运算符覆盖、数值语义与错误行为要求不变。

## Impact

- `src/biu_rt/bigint.c`：`biu_int_op_entries` 的 `shortName` 值（`biu_int_mk_op_fn` 仍拼接 `builtin.Int.` 前缀）。
- `test/int_test.cpp`：新增 / 扩展函数描述名断言。
- `docs/runtime/bigint.md`：函数对象命名说明。
- 不影响 `builtin.Operator`、`__op_table` 结构、`biu_call_op` 分派、`builtin.convert`、公共 C API 或语言层运算符语义。
