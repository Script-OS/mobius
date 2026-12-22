# builtin-dict Specification

## Purpose

`builtin-dict` 定义 `builtin.Dict{Key, Value}`：以保序 hash map 承载键值对，提供 Index ref、键存在性、按 value 反查与 key 迭代。

## Requirements

### Requirement: Dict 是带 Key / Value 的泛型 class

`builtin.Dict` MUST 是默认可见的泛型 class，导出下标 24、`BIU_BUILTIN_COUNT` 25。它 MUST 有 `Key` / `Value` 两个类型参数（`spec_desc` 各一项、约束 Any、默认值均为 Any）；`Dict{Key, Value}()` 与 `Dict{}()`（等价 `Dict{Any, Any}()`）MUST 合法，裸 `Dict()` MUST 失败。实例 MUST 以 `$impl` 持有 `biu_hash_map` 对象；Dict 的键值对数量 MUST 与该 hash map 的 size 一致。

#### Scenario: 显式特化

- **WHEN** 执行 `Dict{Str, Int}()` 或 `Dict{Any, Any}()`
- **THEN** 分别构造对应 Key / Value 的 Dict

#### Scenario: 默认类型参数

- **WHEN** 执行 `Dict{}()`
- **THEN** 先由 Key / Value 默认值得到 `Dict{Any, Any}`，再成功构造实例

#### Scenario: 必须显式 {}

- **WHEN** 执行 `Dict()`
- **THEN** 实例化失败并置错，不产生 Dict

#### Scenario: 存储布局

- **WHEN** 检查一个 Dict 实例的成员
- **THEN** `$impl` 是 `BIU_HASH_MAP_EXTEND_TYPE` 的 hash map 对象

### Requirement: Key 必须支持 Hashable 协议

`Key` 的每次使用 MUST 校验其满足 Hashable 协议：其 class 的 `__op_table[Hash]` 可调用并返回 `builtin.Int`。相等性 MUST 优先使用 Compare 的 `EQ`；Compare 不可用/失败时 MUST 回退对象 identity。不满足 Hash 的 key MUST 置错，且不修改 Dict。

#### Scenario: Hashable key

- **WHEN** 以 `Dict{Int, Str}` 的 Int key 执行 insert / has / Index
- **THEN** 操作成功，Hash 与 Compare 协议被使用

#### Scenario: 非 Hashable key

- **WHEN** 对不支持 Hash 的 key 执行 insert / has / remove / Index
- **THEN** 操作失败并置错，Dict 不变

#### Scenario: Compare 缺失时 identity

- **WHEN** key class 有 Hash 但没有可用的 Compare EQ，且两次传入同一个 key 对象
- **THEN** 视为同一个 key；不同对象即使 Hash 相同也不相等

### Requirement: Dict 接受 key 的操作校验 Key 类型实参

所有接受 key 的操作（`insert`、`has`、`remove`、Index 读取与写入）MUST 先按 `Key` 类型实参检查 key 的类型兼容性，再校验 Hashable 协议；不满足 `Key` 类型实参的 key MUST 置运行期错误且不修改 Dict。`Dict{Any, ...}` 不对 key 类型增加限制。`Value` 的类型约束检查与既有 Hashable / Compare 键查找协议保持不变。

#### Scenario: 错误 Key 类型的 insert

- **WHEN** 对 `Dict{Int, Str}` 执行 `insert("x", "v")`
- **THEN** 操作置运行期错误，Dict 不变

#### Scenario: 错误 Key 类型的查询、删除与 Index

- **WHEN** 对 `Dict{Int, Str}` 用 `Str` key 执行 `has("x")`、`remove("x")`、读取 `d["x"]` 或写入 `d["x"] = "v"`
- **THEN** 每个操作均置运行期错误，不把缺失 key 当作正常 None，Dict 不变

#### Scenario: Key 为 Any

- **WHEN** 对 `Dict{Any, Str}` 使用满足 Hashable 的 `Str` key 执行 insert、has、remove 与 Index
- **THEN** 操作成功；Value 仍须满足 `Str` 约束

### Requirement: Dict 的增删与存在性方法

`builtin.Dict` MUST 提供 lowerCamelCase 方法 `insert(key, value)`、`remove(key)`、`size()`、`has(key)`：

- `insert` 仅在 key 不存在时插入；重复 key → 错误且不改写；value 必须满足 Value 约束。
- `remove` 删除并返回 Value；key 不存在 → 返回 None，不置错。
- `size` 返回键值对数量，一个键值对算 1。
- `has` 返回 Bool 表示 key 是否存在。

`insert` / `remove` / `has` 的 key MUST 先校验 Key 类型实参，再通过 Hashable 校验。

#### Scenario: 插入与重复

- **WHEN** `insert(1, "a")` 后再次 `insert(1, "b")`
- **THEN** 第一次成功；第二次置错，Dict 仍只有 `1 -> "a"`

#### Scenario: 删除

- **WHEN** `remove(1)`，或 `remove(9)` 对不存在的 key
- **THEN** 前者返回原 Value 并删除；后者返回 None 且不置错

#### Scenario: 存在性与大小

- **WHEN** 插入 2 个键值对后调用 `has` / `size`
- **THEN** 已存在 key 返回 True、不存在返回 False；size 为 2

### Requirement: Dict 按 value 反查 Key

`find(value: Any) -> Key` MUST 按插入顺序找第一个 value 相等的 key；不存在返回 None。value 相等性 MUST 优先 Compare EQ，Compare 不可用/失败时 MUST 回退对象 identity。

#### Scenario: 按值反查

- **WHEN** 依次插入 `(1, "x")`、`(2, "y")` 后 `find("y")`
- **THEN** 返回 key 2；`find("z")` 返回 None

#### Scenario: Value 无 Compare

- **WHEN** 两个 value 对象都不支持 Compare，且 find 的参数是已插入的同一对象
- **THEN** 按 identity 命中

### Requirement: Index 返回 ref 并支持缺失 key

`List` 的 Index 对 Dict 的语义：`d[k]` MUST 返回 ref；getter 在 key 不存在时 MUST 返回 None（不置错），存在时返回对应 Value；setter MUST 校验 Key / Value，并在 key 不存在时新增、存在时覆盖。Index 的 Key 参数 MUST 通过 Hashable 校验；失败 MUST 不修改 Dict。

#### Scenario: 读取缺失 key

- **WHEN** 对空 Dict 执行 `d[k]`
- **THEN** 得到 None，不置错

#### Scenario: 写入新增

- **WHEN** 对空 Dict 执行 `d[k] = v`
- **THEN** 新增 `k -> v`

#### Scenario: 写入覆盖

- **WHEN** 对已存在 key 执行 `d[k] = v2`
- **THEN** 该 key 的 Value 变为 v2，键的位置/数量不变

#### Scenario: 非法写入

- **WHEN** 写入不满足 Value 约束的值，或使用非 Hashable key
- **THEN** 置错，Dict 不变

### Requirement: Dict 迭代器返回 key

`iter()` MUST 返回隐藏的 `builtin.Dict.Iterator`；该迭代器 MUST 按插入顺序逐个 `next()` 返回 Key，`done()` 在无更多 key 时返回 True。空 Dict MUST 立即 done。迭代期间修改 Dict 的行为未定义（hash map 重建会使位置失效）。

#### Scenario: 空 Dict

- **WHEN** 对空 Dict 调用 `iter()` 并检查 `done()`
- **THEN** 立即为 True

#### Scenario: 插入顺序

- **WHEN** 依次插入 key 3、1、2 后遍历
- **THEN** next 依次返回 3、1、2

#### Scenario: 只读 key

- **WHEN** 迭代 Dict
- **THEN** 每次 next 返回 key，不返回 value

### Requirement: 错误、GC 与既有契约

非 Dict、`$impl` 缺失/非 hash map、Key 非 Hashable、Value 约束失败、重复 insert、hash map 分配失败 MUST 置错；失败路径 MUST 不修改 Dict。Dict class、方法、Index ref、迭代器与内部 hash map MUST 在两轮 GC 后仍可用。Dict MUST NOT 改变 `biu_hash_map`、`builtin.List` 或既有 builtin 导出的行为。

#### Scenario: 畸形实现

- **WHEN** Dict 的 `$impl` 被替换为非 hash map 对象
- **THEN** size / has / insert / Index / iter 置错

#### Scenario: GC 存活

- **WHEN** 持有 Dict、Index ref、Iterator 并执行两轮 GC
- **THEN** Dict 方法、ref 与迭代器仍可用

#### Scenario: 既有 builtin 不变

- **WHEN** 加载 builtin 模块
- **THEN** None…List 的既有导出、List 的 Elem 默认 Any 与 hash_map 的测试契约保持
