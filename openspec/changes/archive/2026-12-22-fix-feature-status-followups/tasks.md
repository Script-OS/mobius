# Tasks

## 1. Self 方法体解析

- [x] 1.1 在 `src/biu_rt/ops.c` 实现 `biu_self_type_value(ctx, callee)` 并在 `ops.h` 声明：callee 为带 `self` / `self_type` 的函数对象时通过 `biu_func_obj_self_source` 与 `biu_self_type_of` 返回当前原始 class，否则返回 `biu_self_type_var` 占位符；非函数 callee 不得置错。验证：新增 `Ops.SelfTypeValue`（`test/ops_test.cpp`），覆盖类方法上下文、实例上下文、type_spec 上下文、普通函数/非函数 callee 回退，运行 `ctest --test-dir build-release --output-on-failure -R "Ops.SelfTypeValue"` 通过。
- [x] 1.2 在 `src/biuc/mlir_util.hpp` 为 `IrGenState` 增加默认 false 的 `resolveSelfExpr` 标志并声明新原语；`src/biuc/mlir_exp.hpp` 的 `irLowerSelf` 仅在标志为真时调用 `biu_self_type_value`，否则继续调用 `biu_self_type_var`；`irGenerateDef` 只为用户 `def` 的 body state 将标志设为 true。验证：新增 `ExpLowering.SelfMethodBodyLowering`（`test/exp_lowering_test.cpp`），确认方法体求值调用新原语、模块初始化和声明点仍使用占位符原语，运行该测试通过。
- [x] 1.3 在 `irGenerateDef` 的定义点装配以及 `irGenerateClass` / `irGenerateInterface` / `irGenerateEnum` 的声明点表达式求值期间保存并临时关闭 `resolveSelfExpr`，结束后恢复，防止外层方法的 `Self` 泄漏到嵌套函数参数/返回约束或嵌套类型成员约束。验证：新增 `JitRun.SelfUnresolvedContexts`，覆盖普通函数、嵌套函数体、嵌套函数的 `Self` 参数约束、方法内带 `Self` 成员约束的嵌套类型定义，以及模块初始化/类字段初始化的占位符结果，运行该测试通过。
- [x] 1.4 增加方法体端到端测试 `JitRun.SelfMethodBodyResolution`：类方法返回 `Self`、泛型类 `Box{Int}` 的类方法返回原始 `Box`、`@op(Operator.LogicNot)` 实现体返回所属类、实例方法返回 `Self` 且 mixin 派生实例得到对应类、`__init__` 与类方法/实例方法体内的 `let x: Self` 和 `x is Self` 通过。验证：运行 `ctest --test-dir build-release --output-on-failure -R "JitRun.SelfMethodBodyResolution"` 通过。
- [x] 1.5 更新 Self 用户文档与语言参考，至少覆盖 `docs/grammar/exp.md`、`docs/grammar/class.md`、`docs/grammar/def.md`、`language-reference/src/types.md`、`language-reference/src/classes.md`、`language-reference/src/expressions.md`、`language-reference/src/appendix/feature-status.md` 的 5.2 第 3 条，并检查 `docs/roadmap.md` / `docs/PROJECT_OVERVIEW.md` 中的旧限制描述；保留普通函数和无自身 Self 上下文嵌套函数的占位符限制，删除“方法体内不能使用 Self / `let x: Self` 不在范围”的旧表述。验证：逐项检查上述文件中方法体 Self 行为与 spec 一致，且旧限制语句不再存在。
- [x] 1.6 更新实现文档 `docs/type_sys.md`、`docs/runtime/runtime.md` 与 `ops.h` 契约说明，记录 `biu_self_type_value` 原语、`resolveSelfExpr` 的启用范围和声明点抑制规则。验证：文档中能找到原语签名、方法体解析和嵌套声明占位符边界，`docs` 与实现一致。

## 2. 相等与不等身份回退

- [x] 2.1 在 `src/biu_rt/type_sys.c` 抽出只做匹配、不调用实现的运算符查询 `biu_op_has_impl`（在 `type_sys.h` 声明）：返回是否找到匹配实现，无匹配不置错，畸形 `__op_table` 等结构错误置错；让 `biu_call_op_at_impl` 复用同一匹配 helper。验证：新增 `TypeSys.OpAvailability`，覆盖左右表匹配/反射、无表、畸形表和错误状态，运行该测试通过。
- [x] 2.2 更新 `src/biu_rt/ops.c` 的 `biu_compare`：`==` / `!=` 在任一操作数为 `None` 时直接按身份得到 Bool；两侧非空时先查询 `Compare`，无匹配才按解包接口视图后的指针身份回退，匹配后调用 `Compare` 并传播其错误；`<` / `<=` / `>` / `>=` 保持现有 `Compare` 要求和 NULL 拒绝。验证：更新 `Compare.OperandValidation` 并新增 `Compare.IdentityFallback`，覆盖同一/不同无 Compare 对象、Bool、None、Compare 优先、Compare 异常不回退和排序不回退，`ctest --test-dir build-release --output-on-failure -R "Compare\."` 通过。
- [x] 2.3 增加语言级测试 `JitRun.EqualityIdentityFallback`：`True == True`、`None == None`、`None == 1`、同/不同 `List` 对象、无 Compare 用户类同/不同实例、带 Compare 对象仍优先使用 Compare、Compare 实现出错不回退。验证：运行该测试通过，并确认既有 `Compare` 系列测试仍通过。
- [x] 2.4 更新文档：`docs/grammar/exp.md` 比较运算符章节、`docs/type_sys.md` Compare 协议与运行期 `biu_compare` 说明、`docs/runtime/runtime.md`；语言参考 `expressions.md`、`builtin-types.md`（Bool/None/容器判等说明）与 `appendix/feature-status.md` 的 5.3 第 1 条。说明 Compare 优先、身份回退、排序不回退和容器键 Compare/identity 协议不变，并保留 Bool 无 Hash、不能作为容器键的限制。验证：检查上述文件不再把 `True == True`、`None == None` 等描述为必然报错，且边界说明与 spec 一致。

## 3. 函数类型兼容

- [x] 3.1 更新 `src/biu_rt/type_sys.c` 的 `biu_func_desc_is_type`：缺失参数表与空参数表按等价零参数签名处理；目标/期望侧参数名槽为 NULL 时跳过该位置参数名比较，目标侧有参数名时保留名称匹配；参数数量、默认值、参数逆变和返回协变检查不变。验证：在 `test/type_sys_test.cpp` 增加 `TypeSys.FuncDescUnnamedParamNames` 与 `TypeSys.FuncDescZeroArg`，覆盖具名函数对无名函数类型、参数/返回不匹配、具名目标侧名称不一致、零参数 NULL/空参数表，两个测试均通过。
- [x] 3.2 增加语言级测试 `JitRun.FunctionTypeCompatibility`：`def f(x: Int) -> Int` 的 `f is {Int -> Int}` 与 `{Int -> Int}` 约束、`f is {Str -> Int}` / `{Int -> Str}` 失败、`def g() -> Int` 的 `g is { -> Int}` 成功且 `g is {Int -> Int}` 失败。验证：运行该测试及现有接口签名相关测试（`ctest --test-dir build-release --output-on-failure -R "Interface\."`）均通过，接口方法签名仍按参数名匹配。
- [x] 3.3 更新文档：`docs/type_sys.md` 函数描述对象与兼容规则，必要时同步 `docs/grammar/exp.md`；语言参考 `types.md` 函数类型章节、`builtin-types.md`、`expressions.md` 与 `appendix/feature-status.md` 的 5.3 第 9 条，说明目标侧无参数名时跳过名称匹配、零参数表示统一，接口方法签名规则不变。验证：旧的“函数类型 `is` 可能因参数名/零参数表示而失败”限制已移除，文档补充目标侧无参数名与具名目标的规则，语言参考和 `docs` 描述一致。

## 4. Dict Key 类型检查

- [x] 4.1 在 `src/biu_rt/dict.c` 增加 `dict_key_type_ok`（用 `dict_param_types` 的 `Key` 实参与 `biu_obj_is_type`），并在 `biu_dict_insert`、`biu_dict_put`、`biu_dict_remove`、`biu_dict_has`、`biu_dict_index` 的 key 类型检查中置于 Hashable 之前；Index setter 经 `biu_dict_put` 复用检查，失败路径不修改 Dict。验证：新增 `Dict.KeyTypeChecks`（`test/dict_test.cpp`），覆盖错误 Key 类型对 insert/has/remove/Index 读取/写入的错误与不变性、`Dict{Any, ...}` 接受 Hashable key、Value 检查不变，`ctest --test-dir build-release --output-on-failure -R "Dict\."` 通过。
- [x] 4.2 增加语言级测试 `JitRun.DictKeyTypeChecks`，覆盖 `Dict{Int, Str}` 使用 `Str` key 的 insert、has、remove、Index 读取/写入错误，以及 `Dict{Any, Str}` 使用 Hashable `Str` key 成功。验证：运行该测试通过，并确认既有 Dict JIT/GC 测试仍通过。
- [x] 4.3 更新文档：`docs/runtime/dict.md` 的 Key 类型实参检查与检查顺序；语言参考 `builtin-types.md` 的 Dict Key 说明与 `appendix/feature-status.md` 的 5.3 第 8 条；保留 Hashable、Value 检查和 Compare/identity 键查找规则。验证：检查文档中不再有“Key 类型实参不检查”的表述，且 `Key` 类型、Hashable、Value 的顺序与 spec 一致。

## 5. 集成验证

- [x] 5.1 运行完整构建与测试：`cmake --build build-release -j 4` 后执行 `ctest --test-dir build-release -j 4 --output-on-failure`，确认全部通过。
- [x] 5.2 运行语言参考构建：`npm_config_cache="$PWD/build/npm-cache" npm --prefix language-reference run build`，确认构建成功且无新增文档错误。
- [x] 5.3 运行 `openspec validate fix-feature-status-followups --strict`，确认本变更的 proposal、specs、design、tasks 通过严格校验。
- [x] 5.4 跨文件复核 feature-status 和旧限制描述：确认 5.2 第 3 条只保留普通/嵌套函数限制，5.3 第 1 条只保留 Bool 无 Hash/排序限制，5.3 第 8 条不再声称 Key 类型不检查，5.3 第 9 条不再声称无名函数类型 `is` 不可靠；在 `docs/` 和 `language-reference/src/` 中不再把相应已修复行为描述为限制。验证：用 `grep -R` 检索上述旧表述并逐条人工确认，语言参考构建由 5.2 验证。

## Workflow follow-up

- 实现完成后使用 `openspec-verify-change` 核对实现与四个 delta spec、design 和 tasks 的一致性。
- 审查通过后使用 `openspec-archive-change` 同步主 specs 并归档本变更；归档后按项目常规检查 `openspec/specs` 的新增/更新需求。
