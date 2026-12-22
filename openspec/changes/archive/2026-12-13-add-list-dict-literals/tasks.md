# Tasks

## 1. Grammar and AST

- [x] 1.1 `exp.hpp`：追加 `CommonExpId::ListLiteral` / `DictLiteral`（尾部），层 0 增加 ListLiteral / DictLiteral VarLike 规则；新增 `dictItem`（`condExp ':' condExp`）与 `dictList`；复用 `plainList` 支持空与尾逗号。补 `test/common_exp_test.cpp` 的合法 / 非法 / 嵌套 / 尾逗号用例。
- [x] 1.2 扩展 `normalizeCommonExpVarLike`：`[` → ListLiteral；`{` 仅看直接 token 的 `->` 消歧 FuncType / DictLiteral；补 ListLiteral / DictLiteral / FuncType / TypeSpec / Index 消歧测试。

## 2. Lowering and runtime

- [x] 2.1 `dict.h` / `dict.c` 新增 `biu_dict_put`（upsert；校验 Key Hashable / Value；失败置错），并让 Dict Index setter 复用；补 `Dict.Put` 测试。
- [x] 2.2 `mlir_util.hpp` 声明 `biu_list_new` / `biu_list_push` / `biu_dict_new` / `biu_dict_put`；`mlir_exp.hpp` 增加 `irLowerListLiteral` / `irLowerDictLiteral`、`irExpTable`（39 项）与 `irExpPeak` 公式；补 JIT 符号表。
- [x] 2.3 新增 `grammar_test/exp/demo_list_dict_literals.biu` 与 `ExpLowering.JitListDictLiterals`：`[]` / `[1,2]` / `{}` / `{1:"a",2:"b"}` / 重复 key 覆盖 / 嵌套 / Dict 非 Hashable key 错误；验证通过。

## 3. Integration and documentation

- [x] 3.1 跑全部单元 / JIT / ctest；更新 `docs/grammar/exp.md` 层 0 表、原子/覆盖矩阵与求值限制；更新 `docs/runtime/dict.md` 字面量说明、`docs/PROJECT_OVERVIEW.md` 计数 / 行数。
- [x] 3.2 验证 `openspec validate "add-list-dict-literals" --type change --strict` 与 `openspec validate --specs`；确认既有 Index / TypeSpec / FuncType、List/Dict 布局 / 方法 / Index / 迭代器契约未变。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
