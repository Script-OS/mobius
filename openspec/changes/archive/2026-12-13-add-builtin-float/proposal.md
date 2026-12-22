# Proposal

## Why

Mobius 目前只有 `builtin.Int` 一种数值类型，无法表示小数、比例或需要 IEEE 754 双精度的计算。新增 `builtin.Float` 用 64 位 `double` 承载数值，并实现基础算术、比较与 `Int` / `Float` 显式转换，为后续浮点字面量、格式化与数值算法提供基础。

## What Changes

- 新增 `builtin.Float` class（默认可见导出，下标 22，`BIU_BUILTIN_COUNT` 22 → 23）：
  - 实例唯一成员 `$impl`，值为恰好 `sizeof(double)`（8）字节的 `biu_bytes`；按宿主字节序直接保存 IEEE 754 binary64。
  - `Float()` 构造 `+0.0`；数值实例只能由转换或算术产生。
- 新增算术运算符（均为 Float × Float → 新 Float，`Neg` 为一元）：
  - `Neg`、`Add`、`Sub`、`Mul`、`Div`。
  - 遵循 IEEE 754：除零产生 `inf` / `NaN`，不额外报运行期错误；不实现 `Mod`。
- 新增比较：经 `Compare` 协议实现六个比较运算符；`-0.0 == +0.0`，无穷按 IEEE 比较；任一操作数为 `NaN` 时比较置运行期错误（Compare 只有三值 Int，无法表达 unordered）。
- 新增显式转换（`Operator.Convert`，经 `biu_call_convert` / `builtin.convert`）：
  - `builtin.Int` → `builtin.Float`：按 round-to-nearest（ties-to-even）转换为最近可表示 double；超出 double 范围 → 运行期错误。
  - `builtin.Float` → `builtin.Int`：向零截断为任意精度 Int；`NaN` / `±inf` → 运行期错误。
  - Int 的 `__op_table[Convert]` 由 NULL 变为指向 Float 的条目；Float 的 `__op_table[Convert]` 指向 Int。
- 函数描述名纪律：本 change 新增的所有**用户可调用函数**使用 `owner.<lowerCamelCase>`——`builtin.Float.neg` / `add` / `sub` / `mul` / `div` / `compare` / `convert`，以及 `builtin.Int.convert`。C 实现保持 snake_case（`biu_float_*`），内部 prefill 不属于用户可调用函数。
- 补齐 builtin 导出计数、公开名表、Int 运算符表/命名契约、文档与测试（C API、`convert` 端到端、JIT 表达式、GC）。

## Capabilities

### New Capabilities

- `builtin-float`: `builtin.Float` 的 binary64 `$impl`、`Float()` 零值、Neg/Add/Sub/Mul/Div、Compare 语义、Float→Int 转换与小驼峰函数描述名契约。

### Modified Capabilities

- `builtin-int`: `__op_table` 增加 Convert（目标 `builtin.Float`）；运算符实现函数描述名集合由 14 个扩展为 15 个（新增 `builtin.Int.convert`），`Index` / `LogicNot` 仍为空。
- `type-conversion`: 删除“`builtin.Int` 不提供 Convert 实现、Convert 槽保持 NULL”的旧限制，并补充 Int ↔ Float 的显式转换要求。

## Impact

- **新增**：`src/biu_rt/flt.h` / `flt.c`（避免 C 标准头 `float.h` 重名）、`test/float_test.cpp`、`docs/runtime/float.md`。
- **修改**：`builtin_var_enum.h`（`BIU_BUILTIN_FLOAT`，22 → 23）、`builtin.c`（构造 Float class / closure / Int Convert 装配）、`src/biuc/import.hpp`（公开名 `Float`）、`CMakeLists.txt`、`src/biu_rt/bigint.h/.c`（Int Convert 装配入口，可选辅助）、`test/int_test.cpp`（Convert 槽与名称）、`test/builtin_test.cpp` / `iter_test.cpp` / `ops_test.cpp` / `import_test.cpp` 计数、`docs/builtin.md` / `runtime.md` / `layout.md` / `bigint.md` / `PROJECT_OVERVIEW.md` / `roadmap.md`、`openspec/specs/builtin-int` 与 `type-conversion` 的后续 delta、JIT 端到端测试。
- **不影响**：`builtin.Int` 既有 14 个原生运算符、`builtin.Str`、Convert 协议本身（`biu_call_convert` / `convert` 函数）、GC 布局与 ABI；新增 Float 只追加一个 builtin 导出下标和一个 `$impl` 字节布局。
