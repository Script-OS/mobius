# Proposal

## Why

语言已有保序 hash 表运行时组件（`biu_hash_map`）与 `builtin.List`，但源码中没有键值容器。新增 `builtin.Dict{Key, Value}`，用 hash map 承载键值对，提供按 key 读写、存在性判断、按 value 反查与 key 迭代。

## What Changes

- 新增 **`builtin.Dict`** 泛型 class，导出下标 **24**，`BIU_BUILTIN_COUNT` **25**。
  - 两个类型参数 `Key` / `Value`（`spec_desc` 各 1 项，约束均为 `Any`，默认值均为 `Any`）。
  - 实例成员 `$impl`：GC 管理的 `biu_hash_map` 对象；不新增 `$size` 槽，size 由 hash map 元数据提供。
  - 公开方法：`insert` / `remove` / `size` / `has` / `find` / `iter`；隐藏 `builtin.Dict.Iterator`。
- **Key 的 Hashable 口径**：不新增 `builtin.Hashable` 对象；Key 是“支持 `Hash` 运算符协议”的类型（`__op_table[Hash]` 可调用）。Key 的相等性优先使用 `Compare` 的 `EQ`，Compare 不可用/失败时回退对象 identity。每次 key 操作运行时校验；不满足 → 置错，不修改 Dict。
- **Index**：`d[k]` 返回 ref；getter 缺 key 返回 `None`（不置错），setter 自动新增/覆盖；Key 与 Value 约束在 getter/setter 重新校验。
- **方法语义**：
  - `insert(key, value)`：仅当 key 不存在时插入；重复 key → 错误且不改写。
  - `remove(key)`：返回被删除的 Value；key 不存在 → 返回 `None`（不置错）。
  - `size()`：键值对数量（O(1)）。
  - `has(key) -> Bool`：存在性；key 不可 Hash → 错误。
  - `find(value: Any) -> Key`：按插入顺序找第一个 Compare EQ（不可用则 identity）匹配的 value；不存在返回 `None`。
  - `iter()`：按插入顺序逐个返回 **key**；迭代期间修改 Dict 的行为未定义（hash_map 重建会使物理下标失效）。
- 新增 `src/biu_rt/dict.h` / `dict.c`、`builtin.c` 构造 / closure、`builtin_var_enum.h` / `import.hpp` 导出、`CMakeLists.txt` 接线、`docs/runtime/dict.md` 与测试。
- 不改变 `biu_hash_map` 的既有 API/布局、`builtin.List`、泛型/默认值语义；`Dict{}()` 使用两个 `Any` 默认值（等价 `Dict{Any, Any}()`）；`Dict()` 仍被 `biu_new` 拒绝（不允许隐式特化）。

## Capabilities

### New Capabilities

- `builtin-dict`: `builtin.Dict{Key, Value}` 的布局、Hashable 协议、Index ref、方法、迭代器与错误/GC 语义。

### Modified Capabilities

无：`builtin.List` 与 `biu_hash_map` 的公开行为不变；本 change 仅新增 Dict 及其 builtin 导出。

## Impact

- **新增**：`src/biu_rt/dict.h` / `dict.c`、`test/dict_test.cpp`、`docs/runtime/dict.md`、`grammar_test/exp/demo_dict.biu`。
- **修改**：`src/biu_rt/builtin_var_enum.h`（24→25）、`src/biu_rt/builtin.c`（Dict class / closure）、`src/biuc/import.hpp`（公开名 Dict）、`CMakeLists.txt`、`test/builtin_test.cpp` / `test/iter_test.cpp` / `test/ops_test.cpp` / `test/import_test.cpp`、`test/exp_lowering_test.cpp`（JIT）、`docs/builtin.md` / `docs/runtime/runtime.md` / `docs/runtime/layout.md` / `docs/grammar/iter.md` / `docs/roadmap.md` / `docs/PROJECT_OVERVIEW.md`。
- **不影响**：hash map 的 key 存储/墓碑/保序遍历算法；List 的 Elem 默认 Any 与布局；类型特化默认值机制。
