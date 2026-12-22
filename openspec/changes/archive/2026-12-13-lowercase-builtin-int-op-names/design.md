# Design

## Context

`builtin.Int` 的运算符实现在 `src/biu_rt/bigint.c` 的 `biu_int_op_entries` 表中登记，每项带有 `index`、`shortName`、`arity` 与原生函数指针。`biu_int_mk_op_fn` 用 `snprintf("builtin.Int.%s", entry->shortName)` 生成函数描述对象的 `body[BIU_FUNC_NAME_FIELD]`；该名字只用于内省 / 诊断，不参与 `__op_table` 索引或分派。现有 14 个 `shortName` 全为 PascalCase；仓库内没有依赖这些字符串的消费者。测试 `Int.ClassObject` 只检查描述对象形状，尚未逐项断言名字。

## Goals / Non-Goals

**Goals:**

- 把 14 个 `builtin.Int` 运算符实现函数描述名的后缀改为首字母小写的小驼峰形式。
- 保持 `builtin.Int.` 前缀、运算符符号、`__op_table` 布局、arity、参数名、实现函数与所有数值 / 错误行为不变。
- 用测试固定完整名字集合，并用既有运算符测试保证分派无回归。

**Non-Goals:**

- 不修改 `builtin.Operator` 的成员名（仍为 `Neg`、`BitNot`、`ShiftLeft` 等）。
- 不修改 `builtin.op`、`builtin.convert`、`builtin.Int.__prefill` 的名字。
- 不修改用户 `@op` 声明的方法名（由用户自行选择）。
- 不对 builtin 的全部函数名做超出本次 14 项的审计或重命名。
- 不引入运行期“自动小写化”机制。

## Decisions

### D1：直接改静态 `shortName` 字面量，而不是运行时转换

`biu_int_op_entries` 的 `shortName` 改为小驼峰字面量，`biu_int_mk_op_fn` 的 `builtin.Int.` 前缀拼接逻辑保持不变。

- 理由：名字是编译期常量，直接改表最直观、可 grep、无额外分配 / 格式化，也不会给未来维护者留下隐式命名魔法。
- 备选方案：在 `biu_int_mk_op_fn` 中把第一个字符 `tolower`。缺点是所有名字都经过隐式变换、调试时表内值与最终值不一致，且无法对非法大写输入给出编译期可见的约束。未采用。

### D2：只小写短名首字符，保留 `builtin.Int.` 前缀

最终名字形如 `builtin.Int.neg` / `builtin.Int.bitNot` / `builtin.Int.shiftLeft`。前缀仍标识所属类型，短名保持词段可读性。

映射表：

| `__op_table` 索引 | 运算符符号 | 新短名 | 完整函数描述名 |
|---|---|---|---|
| `BIU_OP_IDX_NEG` | `Neg` | `neg` | `builtin.Int.neg` |
| `BIU_OP_IDX_BIT_NOT` | `BitNot` | `bitNot` | `builtin.Int.bitNot` |
| `BIU_OP_IDX_MUL` | `Mul` | `mul` | `builtin.Int.mul` |
| `BIU_OP_IDX_DIV` | `Div` | `div` | `builtin.Int.div` |
| `BIU_OP_IDX_MOD` | `Mod` | `mod` | `builtin.Int.mod` |
| `BIU_OP_IDX_ADD` | `Add` | `add` | `builtin.Int.add` |
| `BIU_OP_IDX_SUB` | `Sub` | `sub` | `builtin.Int.sub` |
| `BIU_OP_IDX_SHIFT_LEFT` | `ShiftLeft` | `shiftLeft` | `builtin.Int.shiftLeft` |
| `BIU_OP_IDX_SHIFT_RIGHT` | `ShiftRight` | `shiftRight` | `builtin.Int.shiftRight` |
| `BIU_OP_IDX_BIT_AND` | `BitAnd` | `bitAnd` | `builtin.Int.bitAnd` |
| `BIU_OP_IDX_BIT_XOR` | `BitXor` | `bitXor` | `builtin.Int.bitXor` |
| `BIU_OP_IDX_BIT_OR` | `BitOr` | `bitOr` | `builtin.Int.bitOr` |
| `BIU_OP_IDX_COMPARE` | `Compare` | `compare` | `builtin.Int.compare` |
| `BIU_OP_IDX_HASH` | `Hash` | `hash` | `builtin.Int.hash` |

### D3：测试按索引逐项断言，而不是只检查“首字母小写”

新增 `Int.OpFunctionNames`：从 `builtin.Int.__op_table` 逐槽取函数对象 → 描述对象，按上表断言完整名字；未实现槽位仍断言 NULL。另保留既有 `Int.OpDispatch` / `Int.ClassObject` 覆盖分派与结构。

- 理由：只断言首字母小写无法发现短名拼写错误；逐项对照表同时锁定映射。
- 备选方案：在测试中把 `biu_op_index_name(i)` 首字母小写后比较。它验证的是测试侧算法而非规范给出的具体名字，无法发现“规范映射写错”的情况。未采用。

### D4：文档只更新名字说明，不重写运算符语义章节

`docs/runtime/bigint.md` 的函数对象说明由笼统的 `builtin.Int.<名>` 改为明确的小驼峰示例与完整名字约束；`docs/PROJECT_OVERVIEW.md` 的测试计数在实现后按实际数量同步。

## Risks / Trade-offs

- **外部内省消费者依赖旧名** → 仓库内无引用；在 proposal 中标记为名字字符串层面的 **BREAKING**，并在文档中明确新名字。
- **14 个名字逐项手改出现拼写错误** → 用 `Int.OpFunctionNames` 的精确字符串断言兜住。
- **误改运算符符号或分派路径** → 设计上只改 `shortName`；`Int.OpDispatch`、`Int.ClassObject` 与全量回归验证 `__op_table` / 结果不变。
- **名字长度超出描述缓冲区** → 最长 `builtin.Int.shiftRight` 远小于现有 64 字节缓冲；`snprintf` 截断检查保留。
- **把函数描述名误认为类成员名** → 文档保持“仅描述名、不是类成员”的既有说明，不新增类成员索引项。

## Migration Plan

1. 修改 `biu_int_op_entries` 的 14 个 `shortName`。
2. 新增 `Int.OpFunctionNames` 并运行 Int 相关测试。
3. 更新 `docs/runtime/bigint.md`；如需，更新 `docs/PROJECT_OVERVIEW.md` 的计数。
4. 全量构建 / 测试；回滚只需还原 14 个字符串与测试 / 文档改动，无数据迁移。

## Open Questions

无。
