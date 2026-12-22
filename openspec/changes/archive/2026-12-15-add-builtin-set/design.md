# Design

## Context

现有容器实现提供了两组可复用模式：

- `builtin.Dict`：泛型 class、`$impl` = 保序 hash map、Hashable 校验、`find(value)` 按值扫描并返回 key、隐藏 Iterator class、方法同名 lowerCamelCase。
- `builtin.List`：单类型参数泛型 class、`biu_list_new(ctx, elemType)` 经 `biu_type_spec` + `biu_new` 构造空实例。
- `commonExp` 层 0 的 `{...}` 当前只有 DictLiteral（允许空 `{}`）与 FuncType 两种形态；`normalizeCommonExpVarLike` 通过直接 `->` 区分。

Set 需要同时补齐类型、运行时、字面量与内置导出；同时 `{}` 的空 Dict 支持会与“Set 不支持空集合”产生语义冲突，因此本次删除 Dict 空字面量。

## Goals / Non-Goals

**Goals**

- `builtin.Set` 泛型 class：`Set{Elem}`（默认 `Any`）、Hashable 元素、唯一性、保序、方法、集合运算符、迭代器。
- 非空 Set 字面量 `{e1, e2, ...}`；`{}` 不再是合法字面量。
- 删除 Dict 空字面量，`Dict{}()` 构造器不变；Dict 字面量重复 key 改为报错（与 Set 一致）。
- 追加 builtin 导出 `Set`（下标 26，count 27），既有下标不变。
- 保持 List/Dict/Exception/控制流和无 Set 代码的生成形状不变。

**Non-Goals**

- 不实现集合相等、子集判断、排序、切片、深拷贝；集合代数仅提供 `&` / `|` / `^` / `-` 四个二元运算。
- 不支持空 Set 字面量；空集合只能经 `Set{}()` / `Set{T}()` 构造。
- 不把 `Elem` 做成静态类型约束对象；Hashable 仍按既有运行期 Hash/Compare 协议校验。
- 不改变 Dict/List 内部布局与方法，也不改变 Exception 的导出下标。

## Decisions

### D1：Set 的布局与 `$impl`

新增 `set.h` / `set.c`，Set 实例布局：

| 槽 | 名称 | 内容 |
|---|---|---|
| 0 | `$impl` | 保序 hash map |
| 1 | `insert` | 方法对象 |
| 2 | `remove` | 方法对象 |
| 3 | `size` | 方法对象 |
| 4 | `has` | 方法对象 |
| 5 | `find` | 方法对象 |
| 6 | `iter` | 方法对象 |

class 额外槽保存隐藏 `builtin.Set.Iterator` class。Set 不设 Index，不暴露 key/value/index 槽。

hash map 的每个条目 MUST **key = value = 元素对象**。这样：

- `has(elem)` / `insert` 唯一性使用 key；
- `remove` 返回 value（即被删元素）；
- `find(value)` 可沿用 Dict.find 的“扫描 value、返回 key”算法，并返回集合中实际存储的元素；
- `find(value)` 的查询参数不要求 Hashable；它只做 Compare EQ / identity 扫描。

### D2：类型参数、默认值与 Hashable

`Set` 的 spec_desc 只有一个参数 `Elem`，约束 Any、默认 Any（`Set{}` ≡ `Set{Any}`）。`Elem` 不是静态 Hashable 类型对象；`insert` / `has` / `remove` 在运行时：

1. 从 Set 实例的 type_spec 取 Elem；
2. 用 `biu_obj_is_type(ctx, elem, Elem)` 校验元素类型；
3. 通过 Hash 协议计算 hash，通过 Compare EQ（失败/不可用回退 identity）检查唯一性。

Hash/Compare 失败时异常经 `ctx->exception` 传播；不得修改集合。

### D3：方法语义

- `insert(elem)`：重复元素置错且不改集合；成功返回 None（C NULL）。
- `remove(elem)`：不存在返回 None；存在返回被删除的元素；不因缺失置错。
- `size()`：返回 `biu_int_from_u64`。
- `has(elem)`：返回 `builtin.Bool.True` / `False`。
- `find(value)`：按插入顺序扫描 `biu_hash_map_value_at`，用 Set 相等性（identity → Compare EQ，失败回退 identity）；命中返回 `biu_hash_map_key_at`，未命中 None。
- `iter()`：返回隐藏 `builtin.Set.Iterator`；迭代器保存 Set 与位置，`next` 返回 key，`done` 判断末尾。

`remove` / `find` 的返回元素是 **集合中存储的 key**，不是刚传入的查询对象；`find` 未命中 / `remove` 缺失均用 NULL 表示 None。

### D4：builtin 导出与装配

- `builtin_var_enum.h` 在 `BIU_BUILTIN_EXCEPTION` 之后追加 `BIU_BUILTIN_SET`，下标 26，`BIU_BUILTIN_COUNT` 27。
- `builtin.c` 与 `import.hpp` 的默认可见/import public 名单追加 `Set`；`builtin.Exception` 保持下标 25。
- Set class 由 `biu_set_create_class` 构造，init 末尾装配到 closure；`ctx->builtins` 锚点机制不变。
- 既有 `builtin.Dict` 测试、`Builtin.VarIndexContract`、导入 public 表与 module 计数同步更新。

### D5：Set 字面量文法可行性

现有层 0 的 `{` 是 VarLike 起点，以下形态需要同时成立：

| 输入 | 结果 |
|---|---|
| `{}` | 解析失败（本次删除 Dict 空字面量，Set 不支持空集） |
| `{a}` | SetLiteral（单元素） |
| `{a,b}` | SetLiteral |
| `{a:b}` | DictLiteral |
| `{a:b,c:d}` | DictLiteral |
| `{a -> b}` | FuncType |
| `{a,b -> c}` | FuncType |
| `{ -> c}` | FuncType |
| `C{...}` | TypeSpec（后缀形态，不受影响） |

实现约束：

- 删除 `dictList` 的空分支；Dict 至少一个 `condExp ':' condExp` 项。
- 新增 `setItems` 非空分支：`condExp` 项 + 逗号 + 可选尾逗号。
- Set 元素也使用去掉 Range 的 `condExp`。否则 `{a:b}` 会被 Set 元素当作 Range 吞掉；使用 `condExp` 后顶层 `:` 只能走 Dict，`{a:b,c}` 作为 Set/Dict 都失败。
- 文法尝试顺序沿用 Dict → FuncType → Set 的安全解：Set 元素在顶层没有 `:`/`->`；Dict 必须有 `:`；FuncType 必须有 `->`。
- `normalizeCommonExpVarLike` 对 `{`：直接 token 含 `->` → FuncType；否则含 `:` → DictLiteral；否则 SetLiteral。空 `{}` 已无产生式，不会进入 normalize。
- `CommonExpId` 尾部追加 `SetLiteral`（保持既有 id），`irExpTable` 从 39 增至 40，新增 `irLowerSetLiteral`。
- Set 字面量构造 `Set{Any}`，逐项求值并调用 `biu_set_insert`；重复元素按 insert 报错。构造失败时异常粘性，后续语句边界按既有规则停止。
- Dict 字面量保持非空、每项 key → value，但 lowering 改用 `biu_dict_insert` 而非 `biu_dict_put`：重复 key 置错且不覆盖；`biu_dict_put` 继续供 `Dict` Index 赋值/显式 upsert 使用。

**可行性结论**：可在现有扩展式解析框架内完成，不需要改动 FuncType / TypeSpec / Dict / List 的既有产生式；代价是删除空 Dict 产生式、修改 `CommonExp` 空 `{}` 用例，以及新增一种字面量分支。该方案不会为 Set 引入空集歧义。

### D6：构造器与字面量分离

- `Set{}()`、`Set{Any}()`、`Set{Int}()` 仍走 TypeSpec 构造器，产生空 Set；它们不是字面量。
- `{}` 不再由 Dict 或 Set 字面量产生；`Dict{}()` 仍合法。
- 有左值的 `C{}` 仍是 TypeSpec，不受字面量限制影响。

### D7：Set 集合运算符

Set 在 `__op_table` 中重载现有二元运算符（不新增语法）：

| 用法 | 运算符槽 | 语义 |
|---|---|---|
| `a & b` | `BIU_OP_IDX_BIT_AND` (`BitAnd`) | 交集：左中且右中 |
| `a \| b` | `BIU_OP_IDX_BIT_OR` (`BitOr`) | 并集：左中或右中 |
| `a ^ b` | `BIU_OP_IDX_BIT_XOR` (`BitXor`) | 对称差：只在其中一侧 |
| `a - b` | `BIU_OP_IDX_SUB` (`Sub`) | 差集：左中且右不中 |

规则：

- 两操作数 MUST 都是 `Set` 且 Elem 类型相同；`Set{Int}` 与 `Set{Any}` 混用置错。`Set{Any}` 与 `Set{Any}` 合法。
- 结果 MUST 是新的 `Set{T}`（左操作数 Elem），不得修改任一输入；空结果合法（运算符不是字面量）。
- 顺序：交集/差集按左操作数插入顺序；并集先左操作数全部，再按右操作数顺序追加右独有元素；对称差先左独有（左顺序），再右独有（右顺序）。
- 结果元素是左/右集合中实际存储的对象；不复制元素对象。
- 判定/插入沿用 Hash + Compare EQ/identity；Hash 或类型错误经粘性 `ctx->exception` 传播；失败不修改输入。
- 运算符实现通过 Set class `__op_table` 的 4 个槽注册（实现描述名 `builtin.Set.bitAnd` / `bitOr` / `bitXor` / `sub`，参数/返回约束为 `Self`，Self 上下文为 Set class）；复用现有二元运算符分派，不改 commonExp 文法。
- Set 是泛型 class，`Self` 在运算符分派中只解析到 Set 家族而非具体 `Set{T}`；因此运算符表用 `Self` 约束接受 Set 家族，函数入口 MUST 再比较两侧 Elem 类型并按左 Elem 构造结果，混用置错。
- 结果在构造期间必须作为 GC 根（pin 或帧槽）保护；返回未 pin 的新 Set。
- `a - b` 仅在左操作数为 Set 时走 Set 重载；非 Set 操作数按既有 Int/其他类分派。

### D8：兼容性与测试

- `CommonExp_ListDictLiterals`：`{}` 从成功样例变为解析失败；`{1}` 从解析失败变为 SetLiteral。
- `ExpLowering.JitListDictLiterals` 删除空 Dict 样例与重复 key 成功样例；新增 Set 字面量 JIT 测试（单元素、尾逗号、重复元素错误、迭代顺序）和 Dict 重复 key 报错测试。
- 新增 Set 运算符测试：四种集合运算、结果顺序、空结果、输入不变、同 Elem 检查、非 Set 分派错误与 GC。
- 新增 Set 运行时测试：类型/导出、默认 Elem、Hashable、重复 insert、remove/has/find、迭代、集合运算符、GC。
- 更新 builtin/import/compile 对 26 的计数与 public 表测试。
- 不修改 List/Dict 方法、Index ref、迭代器、异常绑定；无 Set 代码生成形状不变。

## Risks / Trade-offs

- **`{}` 的迁移**：删除空 Dict 字面量会影响现有用户代码与示例；`Dict{}()` 仍可用。文档与测试需明确替代写法。
- **Set 元素同时作为 key/value**：牺牲一个条目槽，但使 `find` 能直接返回存储元素并复用 Dict 的 value 查找语义；set 没有独立 value，语义清晰。
- **Hashable 是运行期协议**：`Elem` 约束仍需运行时校验，不能保证所有 Set{Any} 插入成功。
- **重复字面量元素/key**：Set 元素与 Dict key 均按 insert 报错、不静默去重或覆盖；运行期显式 `Dict.put` / Index 赋值仍保持 upsert。
- **空集合**：只能构造器创建，不能写 `{}`；需要文档强调避免与旧 Dict 行为混淆。
