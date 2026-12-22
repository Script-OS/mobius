# Tasks

## 1. List type, storage, and core methods

- [x] 1.1 新增 `src/biu_rt/list.h` / `list.c` 与 `CMakeLists.txt` 接线：`builtin.List` 泛型 class、`Elem` spec_desc、`$impl` 元素 tuple + `$size` Int、初始容量 4、prefill 派生实例方法；在 `builtin_var_enum.h` 追加 `BIU_BUILTIN_LIST`（23，count 24）、`builtin.c` 构造 List class / closure / 隐藏迭代器 class、`import.hpp` 追加公开名 `List`。验证 `List.ClassObject`（泛型参数、`List{Int}()`、`$impl`/`$size`、默认可见）与 `List.Storage`（容量 4 / size 0）通过。
- [x] 1.2 实现 `push` / `pop` / `insert` / `remove` / `splice` / `size` 与元素校验、删除槽清零、splice 自身快照；新增 `List.Methods` 用例（返回值、顺序、空/越界/错误 Elem），验证通过；补 `docs/runtime/list.md` 的方法章节。
- [x] 1.3 实现容量翻倍与低水位减半（最低 4）、`$size` 提交顺序与 OOM 错误路径；新增 `List.Capacity` 用例（5 次 push、批量 pop/remove、内容保持、失败不改写），验证通过；补容量策略文档。

## 2. Index ref and codegen

- [x] 2.1 实现 `List.__op_table[Index]`：Int / List / 边界校验、`biu_ref` getter/setter、setter Elem 校验、失效 ref 重新校验；新增 `List.Index` 用例（读、写、越界、非 Int、错误 Elem、ref 生命周期），验证通过。
- [x] 2.2 更新生成端：`irLowerIndex` 普通读取 `biu_ref_resolve`、`keepRef` 保留 ref，`irLowerAssignTarget` 对 Index 走 keep-ref，`ref(list[i])` 可用；新增 `ExpLowering.JitListIndex` / `Assign.JitListIndex` 端到端，验证 `list[i] = v` 经 setter 且普通读取得到元素。

## 3. Iteration, find, and robustness

- [x] 3.1 实现隐藏 `builtin.List.Iterator`（list/pos、next/done、独立迭代器、实时 size）与 `List.iter()`；新增 `List.Iterator` 与 `List.JitIteration`，验证空 List、多迭代器、size 变化与越界错误。
- [x] 3.2 实现 `find`：Compare EQ 优先、失败/不可用清错并回退 identity；新增 `List.Find` 用例（Compare 命中、identity 命中、-1、NaN/无 Compare fallback），验证通过。
- [x] 3.3 补齐 `List.Errors` / `List.GC`：非 List、`$impl` 非 tuple、`$size` 非 Int/越界、splice Elem 不一致、两轮 GC 后方法 / Index ref / 迭代器仍可用；补错误/GC 文档，验证通过。

## 4. Integration and documentation

- [x] 4.1 更新 `test/builtin_test.cpp`（closure 24 / List class）、`test/iter_test.cpp` / `test/ops_test.cpp` / `test/import_test.cpp` 计数与公开名；跑全部单元 / JIT / ctest，验证全绿。
- [x] 4.2 新增完整 `docs/runtime/list.md`（泛型 / 存储 / 容量 / 方法 / Index ref / 迭代 / 错误 / GC / 命名），同步 `docs/builtin.md`、`docs/runtime/runtime.md`、`docs/runtime/layout.md`、`docs/grammar/exp.md`、`docs/grammar/assign.md`、`docs/grammar/iter.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md` 的导出数 / 测试计数 / 行数；验证 `openspec validate "add-builtin-list" --type change --strict` 与 `openspec validate --specs` 通过。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
