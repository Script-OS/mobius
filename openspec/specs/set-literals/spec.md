# set-literals Specification

## Purpose

`set-literals` 定义非空 Set 字面量的文法、花括号形态消歧、Set 构造类型与逐元素求值/错误行为。

## Requirements

### Requirement: Set 字面量文法

`commonExp` 的层 0 VarLike MUST 接受非空 Set 字面量 `{` … `}`：

- 至少包含一个元素；**空 `{}` 不合法**。
- 元素 MUST 使用去掉 Range 的 `condExp`，元素间以 `,` 分隔，尾逗号可选。
- 单元素 `{a}`、多元素 `{a,b}`、带尾逗号 `{a,b,}` 合法；空项（如 `{,}`、`{a,,b}`）或顶层冒号（如 `{a:b,c}`）MUST 失败。
- 元素表达式中的裸 `:` 只能出现在括号等子表达式内；顶层 `:` MUST 走 Dict 字面量或其他既有形态。
- Set 字面量 MUST NOT 支持空集合；`Set{}()` 仍是构造器，不是字面量。

#### Scenario: 基本 Set 字面量

- **WHEN** 解析 `{1}`、`{1, 2}`、`{1, 2,}`
- **THEN** 分别得到 1 / 2 / 2 个元素的 Set 字面量

#### Scenario: 非法 Set 字面量

- **WHEN** 解析 `{}`、`{,}`、`{1,,2}`、`{1:2,3}`
- **THEN** 解析失败；其中 `{}` 也不再回退为 Dict 空字面量

### Requirement: Set 与花括号形态消歧

表达式首部 `{...}` MUST 按内容消歧：

- 含顶层 `->`：FuncType（含 `{ -> R}`）。
- 含顶层 `:`：DictLiteral（非空）。
- 否则：SetLiteral（非空）。
- 有左值后的 `{...}` 仍为 TypeSpec。
- `{}` MUST 解析失败：既不是 DictLiteral，也不是 SetLiteral；`{a}` MUST 为 SetLiteral。
- 新增 SetLiteral MUST NOT 改变既有 FuncType / TypeSpec / DictLiteral 的节点 id 或语义。

#### Scenario: 花括号消歧

- **WHEN** 解析 `{}`、`{a}`、`{a,b}`、`{a:b}`、`{a -> b}`、`C{Int}`
- **THEN** 依次为解析失败、SetLiteral、SetLiteral、DictLiteral、FuncType、TypeSpec

#### Scenario: 嵌套

- **WHEN** 解析 `{{1}, {2: 3}, [{4}]}`
- **THEN** 外层 SetLiteral 的三个元素分别是 SetLiteral、DictLiteral、ListLiteral

### Requirement: Set 字面量求值与构造

- Set 字面量 MUST 构造 `Set{Any}`。
- 元素 MUST 从左到右求值并调用 Set insert；因此重复元素 MUST 按 Set insert 规则置错，不返回可用集合。
- 元素求值或插入失败 MUST 置异常；不得把不完整集合当作成功结果继续正常求值。
- Set 字面量 MUST NOT 改变 Set 的默认 Elem、Hashable、方法、迭代器或 GC 契约。

#### Scenario: 重复元素

- **WHEN** 求值 `{1, 1}`
- **THEN** 置异常，表达式不成功；Set 仍不得接收重复元素

#### Scenario: 构造类型

- **WHEN** 求值 `{1, "x"}`
- **THEN** 得到 Elem=Any 的 Set，含 Int 1 与 Str "x"

#### Scenario: 元素顺序

- **WHEN** 求值 `{2, 1, 3}` 后迭代
- **THEN** 得到插入顺序 2、1、3

### Requirement: 与 Dict 空字面量删除的兼容性

- `{}` MUST 从 DictLiteral 中移除；不再生成空 Dict。
- `Dict{}()` / `Dict{Any, Any}()` 等构造器 MUST 保持合法且语义不变。
- 非空 Dict 字面量、FuncType、TypeSpec、List 字面量 MUST 保持原有解析与语义。

#### Scenario: 空 Dict 字面量不再合法

- **WHEN** 解析或编译 `let d: Any = {}`
- **THEN** 解析失败，不构造空 Dict

#### Scenario: 构造器仍合法

- **WHEN** 求值 `Dict{}()` 或 `C{}()`（C 为可构造 class）
- **THEN** 按既有 TypeSpec 构造路径执行，不受字面量删除影响
