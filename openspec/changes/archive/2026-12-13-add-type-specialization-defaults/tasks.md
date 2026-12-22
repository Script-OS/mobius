# Tasks

## 1. Source defaults and spec descriptors

- [x] 1.1 `def`：移除 `defSemanticCheck` 对类型参数默认值的拒绝；在 `irGenerateDef` 的类型特化参数表中为每个 `def_param_default` 生成 default thunk 并写入 `BIU_PARAM_DEFAULT_OFF`，补 `test/def_test.cpp` 的编译 / MLIR 结构用例。
- [x] 1.2 `class`：在 `irGenerateClass` 中用 `irClassSpecParamsOf` 构造 class `spec_desc`（名 / 约束 / 默认 thunk），把 `body[2]` 传给 `biu_class_new`；新增 `kSpec` 槽、`kBase` 6、同步 `irClassPeak` 的类型参数约束峰值；补 class 泛型 `C{Int}` / `C{}` 的 JIT 用例。

## 2. Runtime specialization

- [x] 2.1 扩展 `biu_type_spec`：允许实参数 ≤ 参数数；尾部缺失逐个调用 `spec_desc` 默认工厂，结果须为类型且满足约束；缺失无工厂 / 工厂错误 / 结果不合法 → 置错；显式实参仍按原规则校验。新增 `TypeSys.TypeSpecDefaults`（全省略 / 部分省略 / 缺失无默认 / 不满足约束 / 显式过多 / None 默认）。
- [x] 2.2 支持函数对象特化：`biu_type_spec` 接受函数对象，返回保留 body（self / self_type / closure）且 `type` 指向特化函数描述对象的新函数对象；扩展 `biu_callee_closure` 支持 class / 函数描述对象的定义处 closure；新增 `TypeSys.FunctionSpecDefaults` 与 JIT `f{}()` / `f{Int}()` 用例。
- [x] 2.3 `biu_new` 拒绝带非空 `spec_desc` 的裸 class（错误信息明确要求显式 `{}`）；确认 `List()` 失败，`List{}()` / `List{Int}()` 路径分别测通；同时确认无 `typeArgList` 的 `class Plain` 与空 `class Plain{}` 的 `Plain()` 均成功。

## 3. List default and integration

- [x] 3.1 给 `builtin.List` 的 Elem 注册默认工厂返回 `builtin.Any`；新增 `List.EmptySpec` 用例：`List{}()` 等价 `List{Any}()`，push Int + Str 成功；`List{Int}()` push Str 仍失败；`List()` 失败。
- [x] 3.2 跑全部单元 / JIT / ctest；补 `grammar_test/exp/demo_type_specialization_defaults.biu` 示例；更新 `docs/type_sys.md` §4/§7.3、`docs/grammar/def.md` §1/§3/§4、`docs/grammar/class.md` §9、`docs/runtime/list.md`、`docs/PROJECT_OVERVIEW.md` 的计数 / 行数。
- [x] 3.3 验证 `openspec validate "add-type-specialization-defaults" --type change --strict` 与 `openspec validate --specs`；确认既有显式特化、值参数默认值、List 布局 / 方法 / Index / 迭代器契约未变。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
