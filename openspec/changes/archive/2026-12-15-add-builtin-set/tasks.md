# Tasks

## 1. Set runtime

- [x] 1.1 新增 `src/biu_rt/set.h` / `set.c`，定义 Set 实例槽位（`$impl` + insert/remove/size/has/find/iter）、class 容量与隐藏 Iterator 槽；加入 `CMakeLists.txt`。
- [x] 1.2 实现 `builtin.Set` 泛型 class：唯一 `Elem` 参数（默认 Any）、spec_desc、member index、`biu_set_create_class`、`biu_set_new`、`biu_set_is`、`biu_set_impl_of`、构造/预填充与 GC 契约。
- [x] 1.3 实现 Hashable 校验与相等性：从 type_spec 取 Elem、`biu_obj_is_type`、Hash 协议、Compare EQ/identity fallback；insert 重复置错且不改集合。
- [x] 1.4 实现 `insert` / `remove` / `size` / `has` / `find` 原生方法；`remove`/`find` 返回存储元素或 None；`find` 按值扫描、查询参数不要求 Hashable。
- [x] 1.5 实现 Set 隐藏迭代器（set + pos + next/done）与 `iter()`；按插入顺序返回元素。
- [x] 1.6 实现 Set 集合运算符：为 `__op_table` 的 `BitAnd` / `BitOr` / `BitXor` / `Sub` 注册 `Self` 约束的实现；支持交集/并集/对称差/差集、同 Elem 校验、结果顺序、空结果、输入不变与结果 GC 根。

## 2. Builtin and import wiring

- [x] 2.1 `builtin_var_enum.h` 尾部追加 `BIU_BUILTIN_SET`（下标 26，count 27）；更新名字表与 `static_assert`；`Exception` 保持 25。
- [x] 2.2 `builtin.c` 构造 `builtin.Set`、装配 class、closure 变量与迭代器；`import.hpp` 默认可见 / import public 名单追加 `Set`。
- [x] 2.3 更新 builtin/import/compile 相关测试与 26→27 计数，保留既有 `Builtin.VarIndexContract` 的 Exception 下标断言。

## 3. Literal grammar and lowering

- [x] 3.1 `exp.hpp`：尾部追加 `CommonExpId::SetLiteral`；新增非空 `setItems` 分支（condExp、逗号、尾逗号）；删除 Dict `{}` 空分支。
- [x] 3.2 `normalizeCommonExpVarLike`：`{` 按直接 `->` → FuncType、直接 `:` → DictLiteral、否则 SetLiteral 消歧；`{}` 不再产生节点。
- [x] 3.3 `mlir_exp.hpp`：`irExpTable` 增至 40，新增 `irLowerSetLiteral`（构造 `Set{Any}`、从左到右 `biu_set_insert`）；`irLowerDictLiteral` 改用 `biu_dict_insert`（重复 key 报错）；`mlir_util.hpp` 声明 `biu_set_new` / `biu_set_insert`。
- [x] 3.4 更新 `CommonExpId` 相关计数与 `$IR` 测试，确认 FuncType/TypeSpec/Dict/List 的既有 id 和生成形状不变。

## 4. Tests

- [x] 4.1 更新 `common_exp_test.cpp` / `exp_lowering_test.cpp` / `demo_list_dict_literals.biu`：`{}` 改为解析失败，`{1}` 改为 SetLiteral，移除 JIT 空 Dict 与重复 key 成功样例；保留 `Dict{}()` 构造器测试。
- [x] 4.2 新增 `set_test.cpp`：构造与默认 Elem、Hashable/类型校验、insert 重复、remove/has/find、迭代顺序/空迭代、GC；注册到 CMake。
- [x] 4.3 新增 Set 字面量 JIT 测试/demo：单元素、多元素、尾逗号、嵌套、重复元素错误、插入顺序、与非空 Dict/FuncType/TypeSpec 消歧；新增 Dict 重复 key 报错 demo/测试。
- [x] 4.4 跑全量 ctest 与 JIT；确认既有 List/Dict/Exception/控制流/入口行为及 builtin 导出不变。
- [x] 4.5 新增 Set 运算符测试/demo：四种运算、结果顺序、空结果、同 Elem 检查、非 Set 分派错误、输入不变、GC，并更新计数。

## 5. Documentation and validation

- [x] 5.1 新增 `docs/runtime/set.md`；将 Set 字面量文法收拢到 `docs/grammar/exp.md` §4.2；更新 `docs/builtin.md`、`docs/PROJECT_OVERVIEW.md`、`docs/roadmap.md` 的 Set、count 27、Dict 空字面量移除与测试数量。
- [x] 5.2 更新 `docs/runtime/exception.md` 中 `BIU_BUILTIN_COUNT` 相关表述（Exception 仍 25）。
- [x] 5.3 验证 `openspec validate "add-builtin-set" --type change --strict` 与 `openspec validate --specs`；确认 `list-dict-literals`、`exception-handling` 的 MODIFIED 要求与实现/主 spec 一致。
- [x] 5.4 更新 `docs/runtime/set.md`、`docs/grammar/exp.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md` 的集合运算符、测试计数与覆盖说明；重新验证 change/specs。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
