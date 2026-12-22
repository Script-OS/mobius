# Design

## Context

`commonExp` 的层 0 VarLike 目前只有 `(expr)` 与 `{参数 -> 返回}` 两种，解析引擎把 VarLike 子规则结果直接入栈（没有 rule/subId），由 `normalizeCommonExpVarLike` 按首 token 补成 `CommonExpId`。层 1 已有 `[...]` Index 与 `{...}` TypeSpec；两者都要求左值，因此表达式首部的 `[`/`{` 可以安全承载新原子。

`builtin.List` / `builtin.Dict` 已有泛型 class 与默认类型参数（List Elem=Any，Dict Key/Value=Any），并提供 `biu_list_new` / `biu_list_push`、`biu_dict_new` / `biu_dict_index`。Dict 的 `insert` 明确拒绝重复 key；字面量需要 upsert，故新增一个运行期 `biu_dict_put`（与 Index setter 同语义），不复用 `insert`。

## Goals / Non-Goals

**Goals**

- level-0 `[]` / `[a,b]` / `[a,b,]` 与 `{}` / `{a:b}` / `{a:b,}` 文法。
- 与 Index / TypeSpec / FuncType 的精确消歧。
- 字面量类型固定 `List{Any}` / `Dict{Any,Any}`；Dict 重复 key 后值覆盖。
- 完整 AST / 峰值 / lowering / JIT / 文档 / 测试。

**Non-Goals**

- 不推断元素类型（不尝试 `[1,2]` → `List{Int}`）。
- 不新增 List/Dict 字面量语法以外的构造协议、不改变 List/Dict 运行时布局/方法/Index/迭代器。
- 不支持无括号 Range 作为 Dict key/value 分隔内容；需要 Range 时加括号（`(a:b)`）。
- 不支持 Dict 键值省略、展开运算符、尾逗号以外的空项。

## Decisions

### D1：Grammar 与消歧

在 `CommonExpId` 末尾追加 `ListLiteral`、`DictLiteral`，保持既有 enum id 数值稳定。层 0 VarLike 顺序：

1. `SubExp`：`(` commonExp `)`
2. `ListLiteral`：`[` plainList `]`
3. `DictLiteral`：`{` dictList `}`
4. `FuncType`：`{` plainList `->` commonExp `}`

`plainList` 复用既有 `(x (',' x)* ','?)?` 结构（空分支允许 `[]` / `{}` / `[a,]`）。
`dictItem = condExp ':' condExp`；`dictList = (dictItem (',' dictItem)* ','?)?`。`condExp` 是去掉 Range 层的 `commonExp`（与 `if` 条件同一 helper）——否则 `{a:b}` 的 `a:b` 会被 Range 吞掉，`:` 无法作为分隔符。嵌套字面量 / 括号内使用完整 `commonExp`，所以 `{a: (b:c)}` 可保留 Range 语义。

消歧依赖上下文与顶层 token：

- `[` 只在没有左值时作为 ListLiteral；有左值时层 1 Index 先匹配（引擎的 `latestValue` 规则）。
- `{` 在没有左值时尝试 DictLiteral / FuncType；Dict 无 `->`，FuncType 的 `->` 是 VarLike 结果的**直接 token**。`normalizeCommonExpVarLike` 只看当前节点直接 token 是否存在 `->`：有 → FuncType，否则 → DictLiteral。不能递归扫描，否则嵌套 Dict 内的函数类型会误判外层。
- 有左值时 `{` 是层 1 TypeSpec，行为不变。
- `{}` 为空 Dict；`{ -> R}` 仍是空参数 FuncType。

### D2：AST 归一化

`normalizeCommonExpVarLike` 扩展首 token：

- `(` → SubExp
- `[` → ListLiteral
- `{` → 直接 token 含 `->` ? FuncType : DictLiteral

节点 rule 统一设为 `builtin/expression-stmt`，`subId` 为对应 `CommonExpId`。新增 `irExpTable` 项与 `irExpPeak` case；表大小 37 → 39。

### D3：Lowering

ListLiteral（结果占槽 d）：

```text
%list = biu_list_new(ctx, Any)        ; push d
对每个元素：
  elem = 求值(d+1)                    ; push d+1
  biu_list_push(ctx, list, elem)      ; 无结果
  pop d+1
return d
```

DictLiteral：

```text
%dict = biu_dict_new(ctx, Any, Any)   ; push d
对每项：
  key = 求值(d+1)                     ; push d+1
  val = 求值(d+2)                     ; push d+2
  biu_dict_put(ctx, dict, key, val)   ; upsert，无结果
  pop d+2；pop d+1
return d
```

峰值：

- List：`max(1, 1 + max(peak(elem)))`
- Dict：`max(1, 1 + max(peak(key)), 2 + max(peak(value)))`（key 保留在 d+1，value 从 d+2 起）

失败（元素求值 / push / new / put）由 runtime 置错；生成代码不额外检查，表达式结果为 NULL 或后续调用失败。

### D4：`biu_dict_put`

```c
biu_ptr biu_dict_put(runtime_ctx *ctx, biu_ptr dict, biu_ptr key, biu_ptr value);
```

语义 = 现有 Index setter：校验 Dict / Key Hashable / Value 约束，`biu_hash_map_set` upsert，失败置错返回 NULL。`biu_dict_index` setter 改为复用该函数；`biu_dict_insert` 保持重复 key 错误。

### D5：Runtime declarations / JIT

`mlir_util.hpp` 增加声明：

- `biu_list_new(ctx, Any) -> ptr`
- `biu_list_push(ctx, list, value) -> ptr`
- `biu_dict_new(ctx, Any, Any) -> ptr`
- `biu_dict_put(ctx, dict, key, value) -> ptr`

所有 JIT 测试符号表加入这四个符号（至少 exp_lowering；其余 JIT 测试保持一致）。

### D6：测试与文档

- commonExp：`[]`/`[1,2,]`/`{}`/`{1:"a",}`/嵌套、非法空项/缺逗号/缺冒号、Index/TypeSpec/FuncType 消歧。
- JIT：`[1, 2]` 的 size/Index；`{1:"a", 2:"b"}` 的 size/Index；重复 key `{1:"a",1:"b"}` → "b"；嵌套 `[[1],{2:3}]`；Dict 非 Hashable key 错误。
- 文档：`docs/grammar/exp.md` 层 0 表 / 原子 / 求值矩阵、`docs/runtime/dict.md` 字面量说明、`docs/PROJECT_OVERVIEW.md` 计数。
- 不修改主 specs；新 capability 单独落盘。

## Risks / Trade-offs

- **花括号三义**：Dict / FuncType / TypeSpec。消歧依据「左值上下文 + 顶层 `->`」，必须用 direct token 判别而非递归 token 收集。
- **冒号被 Range 吞掉**：Dict 项必须用 `condExp`；代价是裸 Range 不能作 key/value，需括号。
- **重复 key 语义**：字面量 upsert 与 `insert` 的重复错误不同；必须用 `biu_dict_put`，不能误用 `biu_dict_insert`。
- **Any 类型**：字面量不推断，`[1,2]` 是 `List{Any}`；类型检查/性能不如显式 `List{Int}`，但语义与默认参数一致。
- **峰值**：Dict key 在 value 求值期间必须保留在帧槽，峰值公式要加 1；漏算会触发帧越界。
- **尾逗号**：复用 plainList 的独立可选逗号节点；空项 `[,]` 仍失败。

## Migration Plan

1. 扩展 exp.hpp / normalize / CommonExpId；补文法测试。
2. 加 runtime `biu_dict_put` 与 declarations。
3. 加 lowering / peak / JIT 符号与端到端测试。
4. 文档/计数；全量回归。
