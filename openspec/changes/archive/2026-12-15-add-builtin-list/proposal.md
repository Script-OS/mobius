# Proposal

## Why

Mobius 目前只有标量数值与字符串，缺少可变、可扩容、带元素类型约束的顺序容器。新增 `builtin.List` 提供动态数组：元素类型由类型参数 `Elem` 约束，支持迭代、索引写入 ref、常用的增删改查方法，并为后续集合类型建立可复用的泛型 class / 迭代器 / ref 写入模式。

## What Changes

- 新增 `builtin.List` 泛型 class（默认可见导出，下标 23，`BIU_BUILTIN_COUNT` 23 → 24）：
  - 类型参数 `Elem`（`spec_desc = [("Elem", Any)]`）；必须写 `List{Elem}`，不提供 `List()` 的隐式 `Any` 默认。
  - 实例成员 `$impl` 为元素 `biu_tuple`（容量 = `tuple.size`），另以 `$size`（Int）保存当前元素数。
  - 初始容量 4；满时容量翻倍；`pop` / `remove` / `splice` 后若 `size <= capacity / 4` 且容量大于 4，则容量减半，最低保持 4。
- 支持 `Iterable` / `Iterator`：`iter()` 每次返回新的内部迭代器，`next()` 返回当前位置元素，`done()` 按当前 `$size` 判断；迭代期间修改 List 采用当前 size 的实时语义。
- 实现 `Index` 运算符：
  - 索引必须是 Int 且位于 `[0, size)`；越界 / 负数 / 非 Int → 运行期错误。
  - 返回 `biu_ref`：getter 读取元素，setter 校验 `Elem` 后写入；读取表达式自动解 ref 得到元素，赋值目标经 ref setter 写入。
  - 生成端需让 `Index` 在普通读取时 `biu_ref_resolve`，在赋值 / `ref(...)` 目标时保持 ref。
- 新增实例方法（函数描述名小驼峰）：
  - `push(value: Elem)` 追加，返回 None。
  - `pop()` 移除并返回末尾元素；空 List → 错误。
  - `insert(index: Int, value: Elem)` 在 `[0, size]` 插入，返回 None。
  - `remove(index: Int)` 移除 `[0, size)` 的元素并返回它。
  - `splice(index: Int, n: Int, elements: List{Elem})` 从 `index` 起删除至多 `n` 项并插入 `elements`，返回被删除元素组成的新 List；源 List 可为自身（先快照）。
  - `find(value: Any) -> Int`：从左到右查找，返回首个匹配索引，找不到返回 `-1`；优先按 Compare 的相等语义，Compare 不可用/失败时回退对象 identity。
  - `size()` 返回当前元素数（Int，O(1)）。
- 函数描述名纪律：`builtin.List.push` / `pop` / `insert` / `remove` / `splice` / `find` / `size` / `iter`、`builtin.List.index`、内部 `builtin.List.Iterator.next` / `done`；内部 `__prefill` 不属于用户可调用契约，C API 为 snake_case。
- 补齐 builtin 计数、import 公开名、泛型类型特化 / 迭代 / Index ref 的测试，以及文档。

## Capabilities

### New Capabilities

- `builtin-list`: `builtin.List` 的泛型 `Elem` 约束、`$impl` tuple 存储与容量策略、迭代协议、Index ref 读写、七个实例方法和错误 / GC 行为。

### Modified Capabilities

无独立现有 capability 需要修改；实现会补充 builtin 导出计数与 `Index` 的 ref 读/写生成路径，但不改变既有 `builtin.Int` / `builtin.Str` / `builtin.Float` 契约。

## Impact

- **新增**：`src/biu_rt/list.h` / `list.c`、`test/list_test.cpp`、`docs/runtime/list.md`。
- **修改**：`builtin_var_enum.h`（`BIU_BUILTIN_LIST`，23 → 24）、`builtin.c`（List class / closure / 隐藏迭代器 class）、`src/biuc/import.hpp`（公开名 `List`）、`CMakeLists.txt`、`src/biuc/mlir_exp.hpp`（Index 读取解 ref / 赋值保持 ref）、`test/builtin_test.cpp` / `iter_test.cpp` / `ops_test.cpp` / `import_test.cpp` 计数、`test/exp_lowering_test.cpp` / `test/assign_test.cpp` 的 Index ref 端到端、`docs/builtin.md` / `runtime.md` / `layout.md` / `grammar/exp.md` / `grammar/iter.md` / `grammar/assign.md` / `PROJECT_OVERVIEW.md` / `roadmap.md`。
- **不影响**：`builtin.Int` / `Str` / `Float` 行为、Convert 协议、既有非 List 类型的 Index 语义；List 只追加一个 builtin 导出。
