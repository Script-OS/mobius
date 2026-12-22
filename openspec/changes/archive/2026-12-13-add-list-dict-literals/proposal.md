# Proposal

## Why

`builtin.List` / `builtin.Dict` 已可用，但源码只能通过 `List{...}()` / `Dict{...}()` 逐句构造。新增 level-0 字面量，使 `[a, b]` 与 `{a: b, c: d}` 可直接作为表达式原子使用。

## What Changes

- `commonExp` 层 0 新增两个 VarLike 原子：
  - **ListLiteral**：`Symbol('[') + (commonExp (',' commonExp)* ','?)? + Symbol(']')`——`[]`、`[a]`、`[a,b]`、`[a,b,]` 合法。
  - **DictLiteral**：`Symbol('{') + (dictItem (',' dictItem)* ','?)? + Symbol('}')`，`dictItem = condExp + Symbol(':') + condExp`——`{}`、`{a:b}`、`{a:b,c:d}`、`{a:b,}` 合法；每项的 key/value 使用去掉 Range 的 `condExp`，使 `:` 只作分隔符。嵌套字面量 / 括号内仍可写 Range。
- 与现有 `{...}` 形态消歧：
  - `TypeSpec` 是层 1 PostUnary（必须有左值，`C{...}` 不变）；
  - `FuncType` 是层 0 VarLike，`{... -> ...}`（含 `{ -> R}`）仍为函数类型；
  - 其余 `{...}`（含 `{}`）为 DictLiteral；`[` 在表达式首部为 ListLiteral，在左值后仍是 Index。
- 字面量类型固定为 `List{Any}` / `Dict{Any, Any}`（不推断元素类型）；List 元素与 Dict 键值可以是任意 `commonExp`。
- Dict 字面量重复 key **后值覆盖前值**（保持首次位置），使用 upsert 语义；List 无重复语义。
- 求值顺序：List 从左到右；Dict 每项先 key 后 value，再 upsert。
- CommonExpId 尾部追加 `ListLiteral` / `DictLiteral`（保持既有 id）；`irExpTable` / `irExpPeak` / `normalizeCommonExpVarLike` 同步。
- runtime 新增 `biu_dict_put`（upsert）供字面量与 Index setter 复用；List 复用 `biu_list_new` / `biu_list_push`，Dict 复用 `biu_dict_new`。
- 不改变 List/Dict 类布局、方法、Index、迭代器；不新增字面量专用的类型推断或默认类型参数。

## Capabilities

### New Capabilities

- `list-dict-literals`: commonExp level-0 List/Dict 字面量的文法、消歧、类型与求值语义。

### Modified Capabilities

无：`builtin-list` / `builtin-dict` 的运行时契约不变；仅新增表达式原子。`builtin.List{Any}` / `Dict{Any,Any}` 的默认类型参数沿用既有实现。

## Impact

- **修改**：`src/biuc/exp.hpp`（CommonExpId / VarLike 规则 / 归一化 / Dict 项 helper）、`src/biuc/mlir_exp.hpp`（`irLowerListLiteral` / `irLowerDictLiteral` / 表 / 峰值）、`src/biuc/mlir_util.hpp`（`biu_list_new` / `biu_list_push` / `biu_dict_new` / `biu_dict_put` 声明）、`src/biu_rt/dict.h` / `dict.c`（`biu_dict_put`）、JIT 符号表、`test/common_exp_test.cpp` / `test/exp_lowering_test.cpp` / `grammar_test/exp/`、`docs/grammar/exp.md` / `docs/runtime/dict.md` / `docs/PROJECT_OVERVIEW.md`。
- **不影响**：现有 `Index` / `TypeSpec` / `FuncType` 的语义与 AST id；List/Dict 的布局、方法、默认值、Index ref、迭代器；hash_map 的存储算法。
