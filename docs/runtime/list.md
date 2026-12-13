# builtin.List（泛型可变顺序容器）

> 状态：**已实现**。`List{Elem}`、`$impl` 元素 tuple + `$size`、容量增长/收缩、
> push/pop/insert/remove/splice/find/size、Index ref 读写与只读迭代器。
>
> 相关：[builtin.md](../builtin.md) §3、[iter.md](../grammar/iter.md)、
> [assign.md](../grammar/assign.md)、`src/biu_rt/list.h` / `list.c`。

---

## 1. 类型与布局

`builtin.List` 是默认可见的泛型 class：

- 导出下标 **23**，`BIU_BUILTIN_COUNT` **24**。
- 类型参数 `Elem`（class `body[2]` 的 `spec_desc`，参数名 `Elem`、约束 `Any`）。
- 只能用 `List{Elem}()` / `List{}()` 构造；裸 `List()` 在 `biu_new` 入口失败（泛型类必须显式 `{}`）。`List{}()` 的 Elem 默认值为 `Any`，等价于 `List{Any}()`。
- Elem 的 `spec_desc` 默认槽注册返回 `Any` 的 native 工厂。
- class 容量 17：`body[8..15]` 为 8 个方法原型，`body[16]` 为隐藏迭代器 class。
- 实例容量 10：

| 槽 | 名称 | 内容 |
|---|---|---|
| 0 | `$impl` | 元素 `biu_tuple`；`tuple.size` = 容量 |
| 1 | `$size` | 非负 `builtin.Int`，当前元素数 |
| 2..9 | `push` / `pop` / `insert` / `remove` / `splice` / `find` / `size` / `iter` | 派生实例方法 |

内部 `builtin.List.Iterator` class 容量 10，实例槽 `list` / `pos` / `next` / `done`。

### 1.1 存储与容量

- 初始容量 4；`$impl` 的 4 个槽为 NULL，`$size = 0`。
- size == capacity 时容量翻倍。
- pop/remove/splice 后 size <= capacity/4 且 capacity > 4 时容量减半，最低 4。
- 每次变更分配新 tuple；未使用槽保持 NULL；`$size` 用新的 Int 对象提交。
- `$impl` 只保存元素，size 不放进 tuple 头部。

### 1.2 Elem 约束

`List{Elem}` 的 Elem 从实例的 type_spec 首层实参取得。因为实例方法描述使用 `Any`
（`biu_call` 不解析方法描述里的 named TypeVar），push/insert/splice/Index setter 在
native 内用 `biu_obj_is_type(value, Elem)` 手动校验。`splice` 还要求 elements 的 Elem
与自身双向等价。

## 2. 方法

| 描述名 | 签名 / 返回值 |
|---|---|
| `builtin.List.push` | `(Elem) -> None` |
| `builtin.List.pop` | `() -> Elem`；空 List 错误 |
| `builtin.List.insert` | `(Int, Elem) -> None`；index ∈ [0,size] |
| `builtin.List.remove` | `(Int) -> Elem`；index ∈ [0,size) |
| `builtin.List.splice` | `(Int, Int, List{Elem}) -> List{Elem}`；返回被删除元素 |
| `builtin.List.find` | `(Any) -> Int`；首个匹配索引或 -1 |
| `builtin.List.size` | `() -> Int`（O(1)） |
| `builtin.List.iter` | `() -> Iterator` |

- `splice` 的 `n` 非负；超过剩余长度时截断；`elements` 可为自身（先快照）。
- `find` 先做 identity 比较；不同对象时尝试 Compare 的 `EQ`，Compare 不可用/失败时清除
  该次错误并回退 identity。此 fallback 是明确的接口语义。
- 所有失败路径不修改 List。

## 3. Index ref

`List.__op_table[Index]` 条目为 `(Self, Int) -> builtin.List.index`，返回 ref：

- 索引必须是非负 Int 且 `< size`；越界 / 非 Int → 错误。
- getter 重校验边界并读取 `$impl[index]`；setter 重校验边界、校验 Elem 后写入。
- getter/setter 是内部 native 函数对象（`builtin.List.__index_get` / `__index_set`），
  closure 保存 `(list, index)`。
- 普通读取 `list[i]` 由生成端调用 `biu_ref_resolve` 得到元素；赋值目标使用
  `biu_call_op_at_keep_ref` 保留 ref，再交给 `biu_ref_assign` 调 setter。
- 非 List 的 Index 若结果不是 ref，`biu_ref_resolve` 原样返回，不改变既有语义。

## 4. 迭代器

- `List` 的 class 成员索引 `iter → builtin.Iterator`；生成端 `biu_iter_new` 走 iter 方法。
- `iter()` 每次返回新的内部 Iterator；`done()` 按当前 `$size` 判断，`next()` 返回
  `$impl[pos]` 并 pos++。
- 空 List 立即 done；多个迭代器互不影响；迭代期间 size 变化按调用时当前 size 生效。
- `next` 描述返回 Any（与 Str 的实例级接口返回校验限制一致），实际元素由 List 保证。

## 5. 错误、GC 与命名

- 非 List、`$impl` 非 tuple、`$size` 非 Int / 越界 / 负值、非法索引、错误 Elem →
  置静态错误哨兵并返回 NULL/false；不修改 List。
- List class、方法原型、Index 函数、迭代器 class 与已有 ref 在两轮 GC 后仍可用。
- 用户可调用描述名：`builtin.List.push` / `pop` / `insert` / `remove` / `splice` /
  `find` / `size` / `iter` / `index`；内部迭代器 `builtin.List.Iterator.next` / `done`；
  `builtin.List.__prefill` / `__index_get` / `__index_set` 不属于用户契约。

## 6. 测试

`test/list_test.cpp` 覆盖 ClassObject / Storage / Methods / Capacity / Index / Iterator /
IteratorOps / Implements / Find / Errors / GC / CallKeepRef；`ExpLowering.JitList` 与
`ExpLowering.JitListRef` 覆盖真实 JIT 的 List 方法、Index 读/赋值、循环与 `ref(list[i])`。
