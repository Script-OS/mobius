# builtin-list Specification

## Purpose

`builtin-list` 定义 Mobius 的可变顺序容器：泛型 `List{Elem}`、tuple 后备存储与容量策略、只读迭代、可写 Index ref，以及 push/pop/insert/remove/splice/find/size 方法。

## Requirements

### Requirement: builtin.List 是带 Elem 参数的泛型容器

`builtin.List` MUST 为默认可见的泛型 class，导出下标为 23，且 MUST 声明恰好一个类型参数 `Elem`。实例 MUST 以 `$impl`（`biu_tuple`，元素槽容量 = `tuple.size`）保存元素，并以 `$size`（非负 `builtin.Int`）保存当前元素数。`List{Elem}` MUST 通过类型特化构造；不提供无类型实参的 `List()`。

新建 List MUST 具有容量 4、size 0。容量满时 MUST 翻倍；`pop` / `remove` / `splice` 后若 `size <= capacity / 4` 且 capacity > 4，MUST 将容量减半（最低 4）。`$size` MUST 始终在 `[0, capacity]` 内。

#### Scenario: 空 List 与类型实参

- **WHEN** 构造 `List{Int}()` 并读取 `size()`
- **THEN** 得到 size 0、容量 4 的 List；其类型是 `List{Int}` 的实例

#### Scenario: 缺少类型实参

- **WHEN** 求值裸 `List()` 而不是 `List{Elem}()`
- **THEN** 构造失败并置运行期错误标志

#### Scenario: 扩容与收缩

- **WHEN** 连续 push 5 个元素后执行足够的 pop 使 size 降到容量的四分之一以下
- **THEN** 扩容时容量翻倍、收缩时容量减半且不低于 4，`size` 与元素内容保持正确

### Requirement: List 实现 Index ref 读写

`builtin.List` MUST 在 `__op_table[Index]` 注册 `(Self, Int) -> ref` 实现。索引 MUST 是 Int 且位于 `[0, size)`；负数、越界或非 Int MUST 置运行期错误且不返回 ref。

返回的 ref MUST 提供 getter 与 setter：getter 读取当前索引元素，setter 校验 `Elem` 后写入该位置。普通表达式读取 `list[i]` MUST 解 ref 得到元素；赋值 `list[i] = value` MUST 经 ref setter 写入，而不是把 ref 当作元素。索引 ref 在 List 收缩后 MUST 重新校验边界，失效时置运行期错误。

#### Scenario: 读取与写入

- **WHEN** 对 `List{Int}` 的合法索引读取 `list[i]`，再执行 `list[i] = 7`
- **THEN** 读取得到原元素，写入后该位置为 Int 7

#### Scenario: 越界与错误类型

- **WHEN** 使用负数、`size` 或非 Int 下标，或 setter 写入非 `Elem` 值
- **THEN** 操作失败并置运行期错误标志，目标 List 不被修改

#### Scenario: ref 保持与解 ref

- **WHEN** 将 `list[i]` 作为普通读取、赋值目标或 `ref(list[i])` 内层表达式
- **THEN** 普通读取自动解 ref；赋值保持 ref 交给 setter；`ref(...)` 要求并保留 ref

### Requirement: List 提供 push/pop/insert/remove

`builtin.List` MUST 提供 `push(value: Elem)`、`pop()`、`insert(index: Int, value: Elem)`、`remove(index: Int)`。`push`/`insert` MUST 返回 None；`pop` MUST 移除并返回末尾元素（空 List 报错）；`remove` MUST 移除并返回 `[0, size)` 内元素（越界报错）；`insert` 的索引 MUST 位于 `[0, size]`。写入值 MUST 满足 `Elem`，失败 MUST 不修改 List。

#### Scenario: push/pop 与返回值

- **WHEN** 对空 List push 3 个元素后连续 pop
- **THEN** push 返回 None，pop 依次返回末尾元素；空 List 再 pop 置错

#### Scenario: insert/remove

- **WHEN** 在 size/2 处 insert、再 remove 同一索引
- **THEN** 元素顺序正确，remove 返回被移除元素，size 回到原值

#### Scenario: 类型约束与失败不改写

- **WHEN** 向 `List{Int}` push 或 insert 一个非 Int 值
- **THEN** 方法失败并置运行期错误标志，List 的 size 与元素保持不变

### Requirement: List 提供 splice

`splice(index: Int, n: Int, elements: List{Elem})` MUST 在 `[0, size]` 处以非负 `n` 删除（超过剩余长度时截断），再插入 `elements` 的元素，并返回被删除元素组成的新 List。`elements` 的 Elem MUST 与自身一致；若 `elements` 就是自身，MUST 先快照再修改。失败 MUST 不修改 List。

#### Scenario: splice

- **WHEN** 对 `[a,b,c,d]` 执行 `splice(1, 2, [x,y])`
- **THEN** List 变为 `[a,x,y,d]`，返回 `[b,c]` 的新 List

#### Scenario: 自 splice

- **WHEN** 以自身作为 `elements` 执行 splice
- **THEN** 先快照源元素，结果不因源 List 的中间修改而丢失元素

#### Scenario: 非法 splice

- **WHEN** 使用负 `n`、越界 `index`、错误 Elem 的 List 或非法值
- **THEN** splice 失败并置运行期错误标志，List 不被修改

### Requirement: List 提供 find 与 size

`find(value: Any) -> Int` MUST 从左到右返回首个匹配索引，找不到返回 `-1`。匹配 MUST 优先使用 Compare 的相等语义；Compare 不可用或比较失败时 MUST 清除该次比较错误并回退对象 identity。`size() -> Int` MUST 返回当前元素数且为 O(1)。

#### Scenario: find 与 fallback

- **WHEN** find 的值与某元素 Compare 相等，或元素类型无 Compare 但对象 identity 相同
- **THEN** 返回首个对应索引；均不匹配时返回 -1

#### Scenario: size

- **WHEN** 对任意合法 List 调用 size
- **THEN** 返回当前元素数，不因容量预留而包含空槽

### Requirement: List 实现 Iterable / Iterator

`builtin.List` MUST 实现 `builtin.Iterable`，`iter()` MUST 每次返回新的内部 `builtin.List.Iterator`。迭代器以 `list` / `pos` 为状态；`done()` 按当前 `size` 判断，`next()` 返回当前位置元素并将 `pos` 前移。原 List MUST 不被迭代器修改；多个迭代器 MUST 相互独立。迭代期间的修改采用当前 size 的实时语义。

#### Scenario: 按元素迭代

- **WHEN** 对 `[1,2,3]` 执行 `for x in list`
- **THEN** 依次得到 1、2、3；空 List 立即 done

#### Scenario: 多个迭代器独立

- **WHEN** 对同一 List 创建两个迭代器并交错 next
- **THEN** 两个迭代器各自从 0 开始，互不影响

#### Scenario: 实时 size

- **WHEN** 迭代器创建后 List 被 append 或 pop
- **THEN** done/next 以调用时的当前 size 与元素为准，不越界读取

### Requirement: List 的函数描述名首字母小写

所有用户可调用的 List 函数描述名 MUST 为 `builtin.List.<lowerCamelCase>`：`push` / `pop` / `insert` / `remove` / `splice` / `find` / `size` / `iter` / `index`；内部迭代器为 `builtin.List.Iterator.next` / `done`。内部 prefill 与 C API（`biu_list_*`）不属于该契约。

#### Scenario: 全部 List 函数描述名

- **WHEN** 检查 List 方法、Index 实现与内部迭代器函数描述对象
- **THEN** 名称分别为上述小驼峰名称，无 PascalCase 或下划线短名

### Requirement: List 的错误与 GC 生命周期

所有 List 操作 MUST 拒绝非 List、缺失/畸形 `$impl` 或 `$size`、非法容量/索引及类型不匹配的值，失败 MUST 置运行期错误、不返回结果且不修改 List。List class、方法原型、Index 实现、迭代器 class 与已创建的 ref MUST 在至少两轮完整 GC 后保持可用。

#### Scenario: 畸形载荷

- **WHEN** 宿主构造 `$impl` 非 tuple、`$size` 非 Int 或 size 超出容量的 List 实例并调用方法
- **THEN** 操作失败并置运行期错误标志

#### Scenario: 两轮 GC 后仍可用

- **WHEN** 对同一 List 执行 push/pop/Index/迭代，经两轮完整 GC 后再次执行
- **THEN** 结果与 GC 前一致，class / 方法 / 迭代器 / ref 入口仍可解析
