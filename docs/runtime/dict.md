# builtin.Dict（泛型键值容器）

> 状态：**已实现**。`Dict{Key, Value}`、`$impl` 保序 hash map、Hashable 运行期协议、
> Index ref、6 个方法与只读 key 迭代器。
>
> 相关：[builtin.md](../builtin.md) §3、[hash_map.md](hash_map.md)、
> [iter.md](../grammar/iter.md)、`src/biu_rt/dict.h` / `dict.c`。

---

## 1. 类型与布局

`builtin.Dict` 是默认可见的泛型 class：

- 导出下标 **24**，`BIU_BUILTIN_COUNT` **27**（`Set` 追加在 26）。
- 两个类型参数 `Key` / `Value`（`spec_desc` 各一项、约束 `Any`、默认值均为 `Any`）。
- `Dict{Key, Value}()` 与 `Dict{}()`（等价 `Dict{Any, Any}()`）合法；`Dict()`（裸泛型 class）失败。普通非泛型 class 的 `C()` 不受影响。
- class 容量 15：`body[8..13]` 为 6 个方法原型，`body[14]` 为隐藏迭代器 class。
- 实例容量 7：

| 槽 | 名称 | 内容 |
|---|---|---|
| 0 | `$impl` | `BIU_HASH_MAP_EXTEND_TYPE` 的保序 hash map |
| 1..6 | `insert` / `remove` / `size` / `has` / `find` / `iter` | 派生实例方法 |

内部 `builtin.Dict.Iterator` class 容量 10，实例槽 `dict` / `pos` / `next` / `done`。

### 1.1 Hashable 协议

`Key` 的 `spec_desc` 约束为 `Any`；Hashable 是**每次 key 操作**校验的运行期协议：

- key 的 class 必须有可调用的 `__op_table[Hash]`，结果为 `builtin.Int`；
- 哈希取结果最低 32 位（零值无 limb → 0）；
- 相等性优先 Compare 的 `EQ`；Compare 不可用/失败时回退对象 identity；
- 不支持 Hash 的 key → 错误且不修改 Dict。

不使用 `builtin.Hashable` 导出对象：现有 `builtin.Int` / `builtin.Str` 的 Hash + Compare
直接满足；自定义类可通过 `@op(Operator.Hash)`（以及可选 `@op(Operator.Compare)`）满足。

## 2. 方法

| 方法 | 行为 |
|---|---|
| `insert(key, value)` | 仅 key 不存在时插入；重复 key → 错误，不改写；value 须满足 Value |
| `remove(key)` | 返回被删 Value；key 不存在 → None，不置错 |
| `size()` | 键值对数量，一个键值对算 1 |
| `has(key)` | 是否存在，返回 Bool |
| `find(value: Any)` | 按插入顺序找第一个 value 相等的 key；不存在 None |
| `iter()` | 返回只读 key 迭代器 |

`find` 的 value 相等性优先 Compare EQ，不可用/失败时回退 identity；扫描顺序为 hash map
的插入顺序。

## 2.1 字面量

`{k: v, k2: v2}` 是 `Dict{Any, Any}` 字面量（**空 `{}` 不合法**，尾逗号合法）；每项先求值 key 再求值 value，再经 insert 处理。重复 key 在字面量构造时置错，不覆盖；空字典只能经 `Dict{}()` 构造器创建。key 仍须通过 Hashable 校验。

## 3. Index ref

`Dict.__op_table[Index]` 条目为 `(Self, Key) -> builtin.Dict.index`，返回 ref：

- getter：校验 Key Hashable；`biu_hash_map_get` 缺失返回 NULL（None），不置错；
- setter：校验 Key Hashable + Value 约束；`biu_hash_map_set` 新增或覆盖；
- 生成端普通读取 `biu_ref_resolve`；赋值目标使用 `biu_call_op_at_keep_ref` 保留 ref，
  再交 `biu_ref_assign` 调 setter；
- getter/setter 的 closure 保存 `(dict, key)`；`__index_get` / `__index_set` 是内部
  native 函数对象，不属于用户契约。

## 4. 迭代器

- `iter()` 返回新的隐藏 `builtin.Dict.Iterator`；`pos` 初值为 hash map 第一个活条目的
  物理下标（空表 = -1）。
- `done()` 为 `pos < 0`；`next()` 返回 `key_at(pos)` 并前移到下一个活条目。
- 按插入顺序逐个返回 **key**，不返回 value；空 Dict 立即 done。
- 迭代期间修改 Dict 的行为未定义（hash map 重建/墓碑会使物理位置失效）。

## 5. 错误、GC 与命名

- 非 Dict、`$impl` 非 hash map、Key 非 Hashable、Value 约束失败、重复 insert、
  hash map 分配失败 → 置错并返回 NULL/false；失败路径不改表。
- `remove` 缺失 key 是正常 `None`，不置错；Index getter 缺失也是正常 `None`。
- Dict class、方法、Index ref、迭代器与内部 hash map 在两轮 GC 后仍可用。
- 用户可调用描述名：`builtin.Dict.insert` / `remove` / `size` / `has` / `find` /
  `iter` / `index`；内部迭代器 `builtin.Dict.Iterator.next` / `done`；
  `builtin.Dict.__prefill` / `__index_get` / `__index_set` 不属于用户契约。

## 6. 测试

`test/dict_test.cpp` 覆盖 ClassObject / Storage / Methods / Index / Iterator / Find /
Errors / GC（含 `Dict{}` 默认 Any）；`ExpLowering.JitDict` 覆盖 `Dict{}`（默认 `Any`）与 `Dict{Int, Str}()` 的 insert / has / size /
Index 读写 / find / remove / for 迭代。
