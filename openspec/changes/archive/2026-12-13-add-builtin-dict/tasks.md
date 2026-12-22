# Tasks

## 1. Dict type and storage

- [x] 1.1 新增 `src/biu_rt/dict.h` / `dict.c` 与 `CMakeLists.txt` 接线：`builtin.Dict` 泛型 class、`Key`/`Value` spec_desc（默认 Any）、`$impl` hash map prefill、隐藏 `builtin.Dict.Iterator`、class / 实例布局常量；在 `builtin_var_enum.h` 追加 `BIU_BUILTIN_DICT`（24，count 25）、`builtin.c` 构造 Dict class / closure、`import.hpp` 追加公开名 `Dict`。补 `Dict.ClassObject` / `Dict.Storage`。
- [x] 1.2 实现 `dict_key_hash` / `dict_key_eq`（Hash 协议取低 32 位、Compare EQ 优先、失败恢复错误并回退 identity）与 `dict_key_hashable` 预检；补 hashable / 非 hashable / Compare fallback 测试。

## 2. Methods and Index

- [x] 2.1 实现 `insert` / `remove` / `size` / `has`：重复 insert 错误、remove 返回 Value 或 None、size O(1)、has Bool；Value 约束与 Key Hashable 校验；补 `Dict.Methods`。
- [x] 2.2 实现 `Dict.__op_table[Index]`：getter 缺失返回 None、setter upsert、Value/Key 校验、ref getter/setter 与 Elem 约束；补 `Dict.Index` 读写/缺失/非法路径。
- [x] 2.3 实现 `iter` / 隐藏迭代器 / `find`：按插入顺序返回 key、空 Dict done、find Compare/identity 与缺失 None；补 `Dict.Iterator` / `Dict.Find`。

## 3. Integration and documentation

- [x] 3.1 补 `Dict.Errors` / `Dict.GC`：非 Dict、`$impl` 非 hash map、非 Hashable、Value 约束、重复 insert、两轮 GC 后方法 / Index ref / 迭代器仍可用；新增 `Dict{}` 默认 Any 的 JIT / C 用例，以及 `ExpLowering.JitDict` 与 `grammar_test/exp/demo_dict.biu`。
- [x] 3.2 更新 builtin / iter / ops / import 计数与公开名（24→25）；跑全部单元 / JIT / ctest；更新 `docs/runtime/dict.md`（布局 / Hashable / 方法 / Index / 迭代 / 错误 / GC）、`docs/builtin.md`、`docs/runtime/runtime.md`、`docs/runtime/layout.md`、`docs/grammar/iter.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md` 的计数 / 行数。
- [x] 3.3 验证 `openspec validate "add-builtin-dict" --type change --strict` 与 `openspec validate --specs`；确认 hash_map 布局/墓碑/保序遍历、List Elem 默认与类型特化默认值契约未变。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
