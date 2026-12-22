# Proposal

## Why

当前内置集合只有泛型 List 与 Dict：List 允许重复且按位置索引，Dict 是键值映射；缺少只保存唯一元素的 Set。集合需要同时覆盖运行期类型、Hashable 约束、方法/迭代器和字面量语法。

同时 `{}` 目前被解析为空 Dict；Set 不支持空集合字面量，若继续保留 `{}` 会让花括号字面量的类型不明确。因此本次一并移除 Dict 的空字面量，`Dict{}()` 构造器不受影响。

Set 字面量对重复元素报错；为保持两种唯一键字面量一致，Dict 字面量的重复 key 也改为报错（不再后值覆盖）。运行期 `Dict.put` / Index 赋值仍是 upsert，不受影响。

## What Changes

- 新增 `builtin.Set` 泛型 class：
  - `Set{Elem}`，唯一类型参数 `Elem` 默认 `Any`；`Elem` 必须 Hashable（Hash 协议 + Compare EQ / identity）。
  - 内部成员 `$impl` 为保序 hash map；每个条目 key = value = 元素。`Set` 不提供 Index，提供方法与集合运算符。
  - 集合运算符：`a & b` 交集、`a | b` 并集、`a ^ b` 对称差、`a - b` 差集；两操作数必须是同一 `Set{T}`，返回新 `Set{T}`，不修改输入；结果允许为空。
  - 方法：`insert(elem: Elem)`（重复元素报错、不改集合）、`remove(elem: Elem)`（返回被删元素，缺失 None）、`size()`（Int）、`has(elem: Elem) -> Bool`、`find(value: Any) -> Elem`（按值相等查找，返回集合中存储的元素，缺失 None）、`iter()`。
  - 支持迭代器协议；按插入顺序返回元素。
  - `builtin` 导出尾部追加 `Set`：下标 26，`BIU_BUILTIN_COUNT` 27；`Exception` 仍为 25，既有下标不变。Set 默认可见且为 import public。
- 新增非空 Set 字面量 `{e1, e2, ...}`：
  - 元素使用 `condExp`（顶层 `:` 不参与元素），支持单元素与尾逗号；不支持空集合。
  - `{a}` / `{a,b}` → Set；`{a:b}` → Dict；`{a -> b}` → FuncType；`C{...}` → TypeSpec；`{}` 解析失败。
  - 构造 `Set{Any}`，从左到右对元素调用 insert；重复元素按 insert 规则报错。
- 移除 Dict 空字面量 `{}`：`{}` 不再是 DictLiteral；`Dict{}()` 构造器仍合法。
- Dict 字面量重复 key 改为报错：字面量 lowering 使用 `biu_dict_insert`（重复 key 置错、不覆盖），与 Set 字面量一致；运行期 `Dict.put` / Index 赋值仍为 upsert。
- 新增运行期 `set.h` / `set.c`、builtin 装配、运算符重载、测试与文档；更新 builtin 数量、导入 public 表和现有 `{}` 用例。

## Capabilities

### New Capabilities

- `builtin-set`: Set 类型、Hashable 元素、方法、集合运算符、迭代器与 builtin 导出。
- `set-literals`: 非空 Set 字面量、花括号消歧与求值行为。

### Modified Capabilities

- `list-dict-literals`: Dict 字面量不再接受 `{}`，且重复 key 改为报错；花括号消歧纳入 Set。
- `exception-handling`: `builtin.Exception` 的 `BIU_BUILTIN_COUNT` 从 26 更新为 27；下标 25 不变。

## Impact

- **新增**：`src/biu_rt/set.h` / `set.c`、`docs/runtime/set.md`、`docs/grammar/exp.md` §4.2、`grammar_test/exp/demo_set*.biu`。
- **修改**：`builtin_var_enum.h` / `builtin.c`、`import.hpp`、`CMakeLists.txt`；`exp.hpp` / `mlir_exp.hpp` 新增 SetLiteral；`common_exp_test.cpp`、`exp_lowering_test.cpp`、`builtin_test.cpp`、`import_test.cpp`、`ops_test.cpp`、`compile_test.cpp` 等计数与 `{}` 用例。
- **移除**：Dict 空字面量 `{}` 的语法支持；Dict 字面量重复 key 后值覆盖语义改为报错；不改变 `Dict{}()` 构造器与运行期 `Dict.put` / Index 赋值。
- **不变**：Set 之外所有既有 CommonExpId 编号、builtin 下标、List/Dict 运行期布局与方法（含 `Dict.put` upsert）；Exception 仍为下标 25。
