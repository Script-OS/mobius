# Tasks

## 1. Operator 契约与编号

- [x] 1.1 在 `src/biu_rt/op_enum.h` 尾部追加 `BIU_OP_POS_CONVERT` / `BIU_OP_IDX_CONVERT`，更新位置 / 索引表注释、`BIU_OP_POS_COUNT` 22 → 23、`BIU_OP_COUNT` 16 → 17 及 static_assert；验证：`ninja -C build biu_rt` 编译通过，`grep -n "CONVERT" src/biu_rt/op_enum.h` 显示两套编号与新计数。
- [x] 1.2 在 `src/biu_rt/type_sys.c` 的 `biu_op_index_table` 尾部追加 `{BIU_OP_POS_CONVERT, "Convert", 1}`，并在 `src/biuc/op.hpp` 的 `opIndexNames` / `opIndexArities` 同序追加；验证：更新 `test/type_sys_test.cpp` 的 `OpIndexTable` / `OpDecorator.NameTable` 期望为 17 项 / 23 位置并全部通过，前端与运行时表逐项一致。
- [x] 1.3 更新受计数影响的既有测试与断言：`test/builtin_test.cpp` 的 `OperatorSymbols`（23 个符号、含 `Convert`）、`test/exp_lowering_test.cpp` 的运算符位置遍历（23 个位置）、`test/type_sys_test.cpp` 的索引表长度；验证：`ctest -R "Builtin.OperatorSymbols|TypeSys.OpIndexTable|TypeSys.OpDecorator.NameTable|ExpLowering.OpSymbols"` 通过。
- [x] 1.4 更新本组文档：`docs/grammar/exp.md` §5 / §5.1 的 22 → 23 成员与 `Convert` 行（无语法、arity 1、索引 16、位置 22）、`docs/type_sys.md` §5.2.1 的索引表 16 → 17；验证：文档两个表与 `op_enum.h` / `biu_op_index_table` 逐项对照无缺项/错位。

## 2. Convert 注册与表校验

- [x] 2.1 在 `src/biu_rt/type_sys.c` 的 `biu_op_impl_add` 中特判 `BIU_OP_IDX_CONVERT`：要求 1 个参数且约束为 `Self`，读取函数描述 `body[4]` 返回约束，要求非 NULL 类型对象，并以 `(目标类型, NULL, fn)` 追加；同时更新 `type_sys.h` 的 `op_impl_list` 注释（Convert 左槽为目标类型）。验证：新增 `TypeSys.OpImplAddConvert` 用例确认条目布局、Self 参数校验、返回 None / 非类型对象 / 错误参数个数均不写入并置错。
- [x] 2.2 在 `src/biu_rt/type_sys.c` 的 `biu_op_table_check` 中特判 Convert：右槽必须 NULL、左槽非 NULL 且为类型对象（可为 `Self`），实现槽合法；其它一元运算符规则保持不变。验证：`TypeSys.OpTableCheckConvert` 用例覆盖合法 `(B, NULL, fn)`、`(Self, NULL, fn)`、非法 `(NULL, NULL, fn)` / 右槽非 NULL / 非类型左槽，并与普通一元规则对照。
- [x] 2.3 更新 `src/biu_rt/bigint.c` 的运算符安装断言：`builtin.Int` 仍只装 14 项（`BIU_OP_COUNT - 3` 或显式 14，Convert 槽为 NULL）；更新 `test/int_test.cpp` 的 `Int.ClassObject`（跳过 `BIU_OP_IDX_CONVERT`，断言其为 NULL、其余 14 项不变）；验证：`ctest -R "Int.ClassObject|Int.OpDispatch"` 通过。
- [x] 2.4 更新注册文档：`docs/type_sys.md` §5.2.1 的格式不变量（Convert 的 `(目标类型, None, 实现)` 与左槽语义）与 `docs/grammar/class.md` §6.3 的 `@op(Operator.Convert)` 声明 / 返回类型即目标；验证：文档中的布局与 `biu_op_impl_add` / `biu_op_table_check` 实现逐条一致。

## 3. 转换分派 `biu_call_convert`

- [x] 3.1 在 `src/biu_rt/type_sys.h` / `.c` 新增 `biu_call_convert(ctx, obj, targetType)`：校验 target 为具体类型对象（拒绝 NULL / 普通实例 / `type_var`），解析源对象所属类的 `__op_table[Convert]`，逆序匹配右槽 NULL、左槽 `Self` 解析为源类后与 target **精确相等**（同一对象或互相扩展），以类方法调用传入 `obj` 单实参，并校验结果满足 target；对比目标类型 / 无表 / 无匹配 / 结果不符返回 NULL 并置错。同时让 `biu_call_op_at` 在入口拒绝 `BIU_OP_IDX_CONVERT`。验证：新增 `TypeSys.CallConvert` / `TypeSys.CallConvertErrors` 用例覆盖多目标、逆序优先、精确匹配（基类不匹配）、`-> Self` 显式恒等、无匹配、目标非类型、`biu_call_op_at` 拒绝、结果类型不符。
- [x] 3.2 增加 GC 与调用形态测试：两轮 GC 后 Convert 表 / 实现仍可转换且结果与回收前一致；实现收到 `obj` 作为唯一位置实参、Self 上下文为源类；转换失败不修改 `obj`。验证：`TypeSys.CallConvertGC` / `TypeSys.CallConvertCallShape` 通过。
- [x] 3.3 更新分派文档：`docs/type_sys.md` §5.2.2 新增 `biu_call_convert` 的匹配 / 调用 / 错误语义与 `biu_call_op_at` 拒绝 Convert 的说明；`docs/grammar/exp.md` §5 增加 Convert 协议段（精确目标、无隐式回退）；验证：文档与 `biu_call_convert` 的测试场景逐项对应。

## 4. builtin.convert 函数

- [x] 4.1 在 `src/biu_rt/builtin_var_enum.h` 尾部追加 `BIU_BUILTIN_CONVERT`（索引 20）、名字 `"convert"`，`BIU_BUILTIN_COUNT` 20 → 21 并更新 static_assert；在 `src/biu_rt/builtin.c` 增加 `Convert` 运算符符号、`biu_builtin_convert` 原生函数（校验 2 槽、目标为具体类型对象，委托 `biu_call_convert`）、函数描述 / 函数对象（`(obj: Any, type: Any) -> Any`）并在 closure 尾部填充；在 `src/biuc/import.hpp` 的 builtin 公开名字表追加 `convert`。验证：`ninja -C build biu_rt unit_test` 编译通过，`Builtin.ClosureVariables` / `Builtin.OperatorSymbols` 与 import 的 builtin 公开表对表用例通过。
- [x] 4.2 增加 `convert` 函数测试：closure 第 21 个变量名为 `convert`、形状为函数对象（2 参数、返回 Any、默认可见）；经 `biu_call` 调用成功转换；目标为 `NULL` / 普通实例 / `type_var` / arity 不符均置错；`from builtin import convert` 可用（import 公开表）。验证：新增 `Builtin.ConvertFunction` / `Ops.BuiltinConvert` / `Import.BuiltinConvert` 用例通过。
- [x] 4.3 更新 builtin 文档：`docs/builtin.md` 的 Operator 23 成员、导出变量 20 → 21（`convert` 行）、`convert` 函数形状与默认可见性、builtin.Int 的 14 项说明；同步 `docs/runtime/runtime.md` 的 builtin 变量数 20 → 21；验证：文档变量表与 `builtin_var_enum.h` / closure 填充逐项一致。

## 5. `@op(Operator.Convert)` 前端

- [x] 5.1 确认 / 补强 `src/biuc/op.hpp` 与 `src/biuc/decorator.hpp` 对 Convert 的校验：类体中只能修饰 def、恰好 1 个参数且约束为 `Self`、`__init__` 拒绝、重复 `@op` 拒绝；返回类型表达式的“类型对象 / 非 None”由运行期注册拒绝；更新相关注释。验证：`test/class_test.cpp` / `test/class_runtime_test.cpp` 新增 `@op(Convert)` 合法与非法声明（0 / 2 参数、无 Self、类体外、`__init__`）用例通过。
- [x] 5.2 增加 `@op(Convert)` 注册的生成级测试：类定义后 `__op_table[Convert]` 条目为 `(返回类型, NULL, 实现)`，`biu_op_table_check` 通过；多个不同目标 / 同目标重复登记顺序正确；验证：`test/class_runtime_test.cpp` 的 `ClassRuntime.OpConvertRegistration` 通过。
- [x] 5.3 更新 class 文档：`docs/grammar/class.md` §6.3 写明 Convert 的声明形状、返回类型即目标、注册布局与错误限制；验证：文档示例与 class 测试的源码形状一致，`grep` 无“Convert 不能 / 不支持”之类的旧表述。

## 6. 端到端、文档收尾与全量回归

- [x] 6.1 新增 `grammar_test/exp/demo_convert.biu`：源类声明两个 `@op(Operator.Convert)`（目标 B / C），模块级 `let` 调用 `convert(obj, B)` / `convert(obj, C)`；在 `test/exp_lowering_test.cpp` 增加 `ExpLowering.JitConvert`，JIT 执行后断言 `ctx.error == nullptr` 且结果满足目标类型；另加无重载目标 → 运行期错误用例。验证：`ctest -R "ExpLowering.JitConvert"` 通过。
- [x] 6.2 更新 `docs/PROJECT_OVERVIEW.md` 的目录注释、builtin / 类型系统状态段、测试计数与文件行数；同步 `docs/roadmap.md` 中运算符 / builtin 变量 / 转换协议相关行、`docs/runtime/bigint.md` 的 14 项与 `BIU_OP_COUNT` 描述、`docs/grammar/exp.md` §9 的计数；验证：文档计数与 `ctest -N` / `wc -l` 实际一致，`grep -rn "22 个成员\|16 槽\|20 个导出变量\|14 项" docs` 逐处核对无旧计数残留（非目标/历史说明除外）。
- [x] 6.3 全量回归：`cmake --build build` 后运行 `ctest --test-dir build --parallel 8 --output-on-failure`，并执行 `openspec validate "add-convert-protocol" --type change --strict`；验证：全部 ctest（含 unit_test / mlir_smoke_test / mlir_gen_test）通过、无新增编译警告、change 校验通过。

## Workflow follow-up

- 按项目评审要求完成代码与文档评审后再归档。
- 归档前确认 `type-conversion` 是唯一新增能力，且 `builtin-int` 主规格无需变更。
