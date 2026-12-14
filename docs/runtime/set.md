# 运行期 Set（builtin.Set）

> 状态：**已实现**。`builtin.Set` 泛型唯一元素容器、Hashable、方法、迭代器与非空字面量。
> 文法见 [grammar/exp.md](../grammar/exp.md) §4.2；builtin 导出见 [builtin.md](../builtin.md)。

---

## 1. 类型

`Set` 是默认可见、import public 的泛型 class：`Set{Elem}`。

- 唯一类型参数 `Elem`，默认 `Any`；`Set{}` ≡ `Set{Any}`。
- `Elem` 必须 **Hashable**：insert/has/remove 通过 Hash 协议定位，通过 Compare EQ（不可用/失败回退 identity）比较。
- Set 不提供 Index；只能经方法和迭代器访问。
- 导出下标 **26**，`BIU_BUILTIN_COUNT` **27**；`builtin.Exception` 仍为 25。

## 2. 布局

| 槽 | 名称 | 内容 |
|---|---|---|
| 0 | `$impl` | 保序 hash map；每个条目 key = value = 元素 |
| 1..6 | `insert` / `remove` / `size` / `has` / `find` / `iter` | 方法对象 |

class 另存隐藏 `builtin.Set.Iterator` class。`Set` 没有 Index、key/value/元素独立槽。

## 3. 方法

| 方法 | 行为 |
|---|---|
| `insert(elem: Elem)` | 校验 Elem 类型与 Hashable；元素已存在 → 置错且不改集合；成功插入并保持插入顺序 |
| `remove(elem: Elem)` | 存在时删除并返回被删除的元素；不存在返回 None，不置错 |
| `size()` | 返回 `builtin.Int` 元素个数 |
| `has(elem: Elem) -> Bool` | 存在 True，否则 False |
| `find(value: Any) -> Elem` | 按插入顺序扫描 value，用 Compare EQ（失败回退 identity）；返回集合中存储的元素，未命中 None |
| `iter()` | 返回按插入顺序遍历的迭代器 |

`find` 的查询参数不要求 Hashable；`insert`/`has`/`remove` 的元素必须 Hashable。方法描述名均为 `builtin.Set.<name>`。

## 4. 迭代器

`iter()` 返回隐藏 `builtin.Set.Iterator`；`next()` 每次返回一个元素，`done()` 判断结束。顺序为 hash map 保序插入顺序；空集合 `done()` 立即为 True。

## 4.1 集合运算符

Set 在 `__op_table` 中重载现有二元运算符，不新增语法：

| 用法 | 运算符槽 | 语义 |
|---|---|---|
| `a & b` | `BitAnd` | 交集 |
| `a \| b` | `BitOr` | 并集 |
| `a ^ b` | `BitXor` | 对称差 |
| `a - b` | `Sub` | 差集 |

- 两操作数必须是同一 `Set{T}`，结果为新 `Set{T}`；`Set{Int}` 与 `Set{Any}` 混用置错。
- 输入不变；结果允许为空。交集/差集按左操作数顺序；并集先左后右独有；对称差先左独有、再右独有。
- 结果元素使用左/右集合中实际存储的对象；Hash/Compare 与错误语义沿用 Set。
- 运算符实现名为 `builtin.Set.bitAnd` / `bitOr` / `bitXor` / `sub`；不新增 commonExp 文法。

## 5. 字面量

`{e1, e2, ...}` 构造 `Set{Any}`（非空、允许尾逗号）；空 `{}` 不合法。字面量逐项求值并调用 insert，重复元素置错。`Set{}()` / `Set{T}()` 构造器仍用于创建空集合。详见 [grammar/exp.md](../grammar/exp.md) §4.2。

## 6. 错误与 GC

- 元素 Hash/类型失败、重复 insert：经粘性 `ctx->exception` 传播；不写入半成品元素。
- Set 实例、`$impl`、方法对象和迭代器遵循既有 GC 根/返回对象契约。
- 与 `Dict.put` 区别：`Dict.put` 是显式 upsert；Set 没有覆盖操作，重复 insert 总是错误。

## 7. 测试

- `test/set_test.cpp`：class/导出/默认 Elem、insert 重复、Hashable/类型、remove/has/find、迭代、GC。
- `Set.Operators` / `ExpLowering.JitSetOperators`：四种集合运算、顺序、空结果、同 Elem 检查、非 Set 错误、输入不变。
- `ExpLowering.JitSet` / `JitSetLiterals` / `JitSetLiteralsError`：方法、迭代、非空字面量、重复元素错误。
- `CommonExp_SetLiteralNormalization`：Set/Dict/FuncType 消歧与 `{}` 拒绝。
