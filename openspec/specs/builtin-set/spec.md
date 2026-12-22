# builtin-set Specification

## Purpose

`builtin-set` 定义 Mobius 的内置唯一元素容器：泛型 `Set{Elem}`、Hashable 元素、保序 hash map 承载、唯一性方法、只读迭代器与集合运算符。

## Requirements

### Requirement: builtin.Set 类型与导出

系统 MUST 新增默认可见、import public 的 `builtin.Set` 泛型 class：

- `Set` 有且仅有一个类型参数 `Elem`，默认 `Any`；`Set{}` ≡ `Set{Any}`，`Set{T}` 以 `T` 约束元素。
- `Elem` MUST 满足 Hashable：插入/查询元素时经 Hash 协议定位，经 Compare EQ（不可用/失败回退 identity）比较。
- 实例 MUST 持有内部成员 `$impl`，其实现为保序 hash map；每个条目 MUST 以元素同时作为 key 与 value。
- `Set` MUST NOT 提供 Index；只能经方法和迭代器访问。
- `Set` MUST 追加在 builtin 导出尾部：下标 26，`BIU_BUILTIN_COUNT` 为 27；`builtin.Exception` 仍为下标 25，既有导出下标不变。
- `Set` 构造器 MUST 创建空集合；`Set{}` / `Set{Any}` / `Set{Int}` 构造器合法。

#### Scenario: 构造与默认参数

- **WHEN** 执行 `Set{}()`、`Set{Any}()`、`Set{Int}()`
- **THEN** 分别得到 Elem 为 Any / Any / Int 的空 Set，size 为 0

#### Scenario: 导出与导入

- **WHEN** 在模块中直接使用 `Set` 或将其作为 import public 名
- **THEN** 解析到 `BIU_BUILTIN_SET`（下标 26）；既有 `Exception` 下标 25 与其余下标不变

#### Scenario: 无 Index

- **WHEN** 对 Set 表达式使用下标访问
- **THEN** 不按容器 Index 语义工作，按既有错误路径置错/拒绝

### Requirement: Set 变更方法

Set MUST 提供以下 lowerCamelCase 成员方法：

- `insert(elem: Elem)`：校验 `Elem` 类型与 Hashable；元素已存在时 MUST 置错且不修改集合；否则插入并保持插入顺序。
- `remove(elem: Elem)`：校验 `Elem` 类型与 Hashable；存在时删除并返回被删除的元素；不存在时返回 None，不置错。
- `size()`：返回 `builtin.Int`，等于集合元素个数。

方法 MUST 使用 `builtin.Set.<name>` 作为描述名。

#### Scenario: 插入与重复

- **WHEN** 对 `Set{Any}` 执行 `insert(1)` 两次
- **THEN** 第一次成功且 size 为 1；第二次置错且集合仍只有一个 1

#### Scenario: 删除

- **WHEN** 对含 1、2 的 Set 执行 `remove(2)`、`remove(3)`
- **THEN** `remove(2)` 返回 2；`remove(3)` 返回 None

#### Scenario: 非 Hashable 元素

- **WHEN** 对 Set 执行 `insert([1])`
- **THEN** 因元素不满足 Hashable 置错，集合不变

### Requirement: Set 查询方法

Set MUST 提供以下 lowerCamelCase 成员方法：

- `has(elem: Elem) -> Bool`：校验 `Elem` 类型与 Hashable；存在返回 `builtin.Bool.True`，否则 `False`。
- `find(value: Any) -> Elem`：按插入顺序扫描集合元素，用 Compare EQ（不可用/失败回退 identity）比较元素与 value；命中返回集合中存储的元素，未命中返回 None。查询 value 不要求 Hashable，不因查询未命中置错。
- `iter()`：返回 Set 的迭代器。

方法 MUST 使用 `builtin.Set.<name>` 作为描述名；内部迭代器方法名 MUST 为 `next` / `done`。

#### Scenario: 查询

- **WHEN** 对含 1、2 的 Set 执行 `has(2)`、`has(3)`
- **THEN** 分别返回 True、False

#### Scenario: find 任意值

- **WHEN** 对 Set 执行 `find(v)`，v 与某元素 Compare 相等但不是同一对象
- **THEN** 返回集合中存储的那个元素；若不存在等价元素返回 None

#### Scenario: 非 Hashable 查询

- **WHEN** 对 Set 执行 `has([1])`
- **THEN** 因元素不满足 Hashable 置错，集合不变

### Requirement: Set 迭代器

Set MUST 实现 `builtin.Iterable` / `builtin.Iterator` 协议：

- `iter()` 返回的迭代器按插入顺序返回元素，每个元素一次。
- 删除/插入不得改变剩余元素的既有相对顺序（由保序 hash map 保证）。
- `done()` 在无更多元素时为 True；`next()` 每次返回一个元素。

#### Scenario: 迭代顺序

- **WHEN** 依次插入 `2`、`1`、`3` 后迭代 Set
- **THEN** 得到 `2`、`1`、`3`

#### Scenario: 空集合迭代

- **WHEN** 对空 Set 调用 `iter()` 并检查 `done()`
- **THEN** `done()` 为 True，不返回元素

### Requirement: Set 的 Hashable 与错误/GC 契约

- 元素 Hashable 校验 MUST 在 insert/has/remove 中发生；失败 MUST 经 `ctx->exception` 传播，不得写入半成品元素。
- Set 的 `$impl` 与所有方法对象 MUST 遵循既有 GC 根/返回对象契约；构造失败 MUST 置错。
- Set MUST 不改变 List / Dict / 既有迭代器与异常契约。

#### Scenario: 失败不留元素

- **WHEN** `insert` 的 Hash 或 Elem 类型校验失败
- **THEN** size 与既有元素不变，并置异常

#### Scenario: GC 后可用

- **WHEN** 创建的 Set 经两轮 GC（仍被根引用）后调用 `size()` / `has()`
- **THEN** 仍为原集合且结果正确

### Requirement: Set 集合运算符

Set MUST 通过既有运算符重载支持：`&` 交集、`|` 并集、`^` 对称差、`-` 差集。两个操作数 MUST 是相同的 `Set{T}`，结果 MUST 是新的 `Set{T}`；不得修改任一输入，且结果允许为空。结果顺序：交集/差集按左操作数顺序；并集先左后右独有元素；对称差先左独有、再右独有。元素 Hash/Compare 与错误沿用 Set 既有协议，错误经 `ctx->exception` 传播。运算符 MUST NOT 新增 commonExp 文法；实现经 Set `__op_table` 的 `BitAnd` / `BitOr` / `BitXor` / `Sub` 槽分派。

#### Scenario: 交集与差集

- **WHEN** 对 `{3, 1, 2}` 与 `{2, 3}` 执行 `a & b` 和 `a - b`
- **THEN** 交集为 `{3, 2}`（按左顺序）；差集为 `{1}`；原集合不变

#### Scenario: 并集与对称差

- **WHEN** 对 `{1, 2}` 与 `{2, 3}` 执行 `a | b` 和 `a ^ b`
- **THEN** 并集顺序为 `1, 2, 3`；对称差顺序为 `1, 3`

#### Scenario: 空结果

- **WHEN** 对无交集的 Set 执行交集或差集，或对相同集合执行对称差
- **THEN** 得到空 `Set{T}`，不置错；空字面量限制不影响运算符结果

#### Scenario: 类型不一致

- **WHEN** 对 `Set{Int}` 与 `Set{Any}` 执行任一集合运算符
- **THEN** 不产生结果并置异常；输入集合不变

#### Scenario: 非 Set 操作数

- **WHEN** 左操作数为 Set、右操作数不是 Set
- **THEN** 按既有运算符分派失败路径置错，不按集合运算执行
