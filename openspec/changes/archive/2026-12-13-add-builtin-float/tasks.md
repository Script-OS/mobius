# Tasks

## 1. Float type and arithmetic

- [x] 1.1 新增 `src/biu_rt/flt.h` / `flt.c` 与 `CMakeLists.txt` 接线：`builtin.Float` class（容量 `BIU_CLASS_MEMBERS_BASE`、`$impl` 8 字节、`body[5]` 零值 prefill）、`Float()`、`biu_float_from_double` / `to_double`；在 `builtin_var_enum.h` 尾部追加 `BIU_BUILTIN_FLOAT`（22，count 23）、`builtin.c` 构造并挂入 closure、`import.hpp` 追加公开名 `Float`。验证 `Float.ClassObject`（`$impl` 8 字节、`Float()` = +0.0、默认可见，且 Float 函数描述名均为 `builtin.Float.*` 小驼峰）与 `Float.FromDouble`（普通值 / ±0 / NaN / Inf 字节往返）通过。
- [x] 1.2 实现 `Neg` / `Add` / `Sub` / `Mul` / `Div` 与 `__op_table` 装配（其余槽 NULL），IEEE 除零得 inf/NaN；新增 `Float.Arithmetic` 用例（含 `builtin.Float.neg` / `add` / `sub` / `mul` / `div` 描述名断言），验证基本四则、一元负、除零、非 Float 错误通过；更新 `docs/runtime/float.md` 的算术章节。
- [x] 1.3 实现 `Compare`（六个比较符经 `biu_compare`）：`-0 == +0`、无穷正常、NaN / 非 Float 报错；新增 `Float.Compare` 用例（含 `builtin.Float.compare` 描述名断言）并补 `docs/runtime/float.md` 的比较章节，验证通过。

## 2. Conversions and robustness

- [x] 2.1 实现 Float→Int：`Float.__op_table[Convert]` 目标 Int，向零截断，NaN / ±inf / 畸形载荷错误；新增 `Float.ToInt` 用例（正负小数、零、大数、错误路径，以及 `builtin.Float.convert` 描述名），验证通过。
- [x] 2.2 实现 Int→Float：新增 `biu_int_install_convert` 在 `biu_int_install_ops` 后写入目标 Float 的 Convert 条目；round-to-nearest ties-to-even、溢出错误。更新 `Int.ClassObject`（Convert 非 NULL、15 个非 NULL 槽）、`Int.OpFunctionNames`（`builtin.Int.convert`）与 `Int.ToFloat` 用例，验证通过；补 `docs/runtime/bigint.md` 的 Int Convert 说明。
- [x] 2.3 补齐 `Float.Errors` / `Float.GC`：非 Float、缺失 / 非 bytes / 长度非 8 的 `$impl`、NaN / inf 转换错误；两轮 GC 后算术 / 比较 / 双向转换仍可用。验证用例通过，并补 `docs/runtime/float.md` 的错误/GC 与函数命名章节。

## 3. Integration and documentation

- [x] 3.1 更新 `test/builtin_test.cpp`（closure 23 变量 / Float class）、`test/iter_test.cpp` / `test/ops_test.cpp` / `test/import_test.cpp` 的计数与公开名；新增 JIT 端到端（`convert(2, Float) + convert(3, Float)`、比较、Float→Int）并跑全部单元 / JIT / ctest，验证全绿。
- [x] 3.2 新增 `docs/runtime/float.md`（完整布局 / 算术 / 比较 / 转换 / 错误 / GC），同步 `docs/builtin.md`（Float 描述名纪律）、`docs/runtime/runtime.md`、`docs/runtime/layout.md`、`docs/runtime/bigint.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md` 的导出数 / 测试计数 / 行数；验证 `openspec validate "add-builtin-float" --type change --strict` 与 `openspec validate --specs` 通过。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
