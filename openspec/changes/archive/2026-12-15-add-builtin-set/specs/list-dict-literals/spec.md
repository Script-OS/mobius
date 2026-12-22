# Spec Delta

## MODIFIED Requirements

### Requirement: Dict 字面量文法

`commonExp` MUST 接受层 0 VarLike 非空 Dict 字面量 `{` … `}`，每项为 `condExp ':' condExp`：

- 空 `{}` MUST NOT 再作为 Dict 字面量；`{}` 整体解析失败；
- `{a:b}`、`{a:b,c:d}`、`{a:b,}` 合法；缺 `:`、缺逗号、空项 MUST 失败；
- key/value 使用去掉 Range 的 `condExp`，因此裸 `:` 只作分隔符；需要 Range 时使用括号。

#### Scenario: 基本 Dict 字面量

- **WHEN** 解析 `{1: "a"}`、`{1: "a", 2: "b"}`、`{1: "a",}`
- **THEN** 分别得到 1 / 2 / 2 项的 DictLiteral

#### Scenario: 非法 Dict 字面量

- **WHEN** 解析 `{}`、`{1:}`、`{1,2:3}`、`{1:2,,3:4}`
- **THEN** 解析失败

### Requirement: 与既有花括号/方括号形态消歧

- 表达式首部的 `[` MUST 解析为 ListLiteral；有左值后的 `[` MUST 仍解析为 Index。
- 表达式首部的 `{...}` MUST 按内容消歧：含顶层 `->` 为 FuncType（含 `{ -> R}`）；含顶层 `:` 为非空 DictLiteral；否则为非空 SetLiteral；空 `{}` 解析失败。
- 有左值后的 `{...}` MUST 仍解析为 TypeSpec。
- 新增字面量 MUST NOT 改变现有 Index / TypeSpec / FuncType AST 的 `CommonExpId` 或语义。

#### Scenario: List 与 Index

- **WHEN** 解析 `[1,2]` 与 `a[1]`
- **THEN** 前者是 ListLiteral，后者是 Index

#### Scenario: Dict / FuncType / TypeSpec

- **WHEN** 解析 `{}`、`{a}`、`{a,b}`、`{a:b}`、`{a -> b}`、`C{Int}`
- **THEN** 依次为解析失败、SetLiteral、SetLiteral、DictLiteral、FuncType、TypeSpec

#### Scenario: 嵌套

- **WHEN** 解析 `[[1], {2: 3}]`
- **THEN** 外层 ListLiteral 的第 2 项是 DictLiteral

### Requirement: 求值顺序与既有契约

List 字面量 MUST 从左到右求值元素并 push；Dict 字面量 MUST 每项先 key 后 value，再 insert（重复 key 置错）。字面量 MUST NOT 改变 List/Dict 的布局、方法、Index ref、迭代器、默认类型参数或错误/GC 契约；运行时构造失败 MUST 置错并返回 NULL。

#### Scenario: 求值顺序

- **WHEN** 字面量元素/键值表达式中含副作用
- **THEN** 按源码顺序执行（List 左到右；Dict 每项 key 再 value）

#### Scenario: 构造失败

- **WHEN** 任何元素求值或 Dict insert 失败
- **THEN** 表达式求值失败并置错，不返回半构造结果

#### Scenario: 既有 List/Dict 行为

- **WHEN** 使用 `List{...}()` / `Dict{...}()` 与显式方法
- **THEN** 布局、方法、Index、迭代器与既有测试契约不变

## REMOVED Requirements

### Requirement: Dict 重复 key 后值覆盖

**Reason**: Dict 字面量重复 key 改为与 Set 字面量一致，重复 key 在构造时置错，不再用后值覆盖前值。

**Migration**: 使用显式 `Dict.put` / Index 赋值进行更新；字面量只表达唯一 key 初始化。

## ADDED Requirements

### Requirement: Dict 重复 key 报错

Dict 字面量 MUST 使用 insert 语义：按项顺序构造，遇到与已有 key 相等（Compare EQ / identity 规则同 Dict）的 key 时 MUST 置异常且 MUST NOT 用后值覆盖；不得返回成功的 Dict 结果。运行期 `Dict.put` / Index 赋值仍保持 upsert，不受本要求约束。

#### Scenario: 重复 key

- **WHEN** 求值 `{1: "a", 1: "b"}`
- **THEN** 置异常；不得得到 value 为 "b" 的成功 Dict

#### Scenario: 唯一 key 位置保持

- **WHEN** 求值 `{1: "a", 2: "b"}` 后遍历 key
- **THEN** key 顺序为 1、2

#### Scenario: 显式更新仍可覆盖

- **WHEN** 对已有 key 的 Dict 执行 `put` 或 Index 赋值
- **THEN** 按运行期既有 upsert 语义覆盖 value
