# Tasks

## 1. Rename Int operator function descriptors

- [x] 1.1 将 `src/biu_rt/bigint.c` 的 `biu_int_op_entries` 中 14 个 `shortName` 改为小驼峰（`neg` / `bitNot` / `mul` / `div` / `mod` / `add` / `sub` / `shiftLeft` / `shiftRight` / `bitAnd` / `bitXor` / `bitOr` / `compare` / `hash`）；验证 `ninja -C build biu_rt` 成功，且 `biu_int_mk_op_fn` 仍生成 `builtin.Int.<shortName>`。
- [x] 1.2 在 `test/int_test.cpp` 新增 `Int.OpFunctionNames`，按 `__op_table` 槽位逐一断言 14 个完整描述名与设计映射一致，并断言 `Index` / `LogicNot` / `Convert` 槽位仍为 NULL；验证 `ctest --test-dir build -R "Int\\.OpFunctionNames" --output-on-failure` 通过。
- [x] 1.3 更新 `docs/runtime/bigint.md` 的函数对象命名说明，明确 `builtin.Int.<lowerCamelCase>` 约定与至少 `neg` / `bitNot` / `shiftLeft` / `compare` 示例；验证文档不再把 `builtin.Int.<名>` 留给读者猜测大小写。

## 2. Regression and integration

- [x] 2.1 运行全部 `[int]` 测试与全量 ctest；验证 `ctest --test-dir build --parallel 8 --output-on-failure` 全绿（新增用例后应为 782/782）。
- [x] 2.2 按实际结果更新 `docs/PROJECT_OVERVIEW.md` 的 `unit_test` / ctest 计数与 `test/int_test.cpp` 行数；验证文档数字与 `ctest -N`、`wc -l` 一致。
- [x] 2.3 运行 `openspec validate "lowercase-builtin-int-op-names" --type change --strict`，验证输出为 valid。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
