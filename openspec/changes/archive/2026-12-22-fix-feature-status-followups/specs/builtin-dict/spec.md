# Spec Delta

## ADDED Requirements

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

## MODIFIED Requirements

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
