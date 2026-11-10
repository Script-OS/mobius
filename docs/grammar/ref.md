# refExp：ref 表达式组件

> 组件规格。`biu_ref` 是**值代理**：它把一个「值的位置」抽象成对象，读取时才调用
> getter 求值。本文件是语法、AST 表示、代码生成、运行期原语与「默认解 ref」规则的
> 唯一 oracle。

## 1. 语法

`refExp` 是**表达式组件**，不是独立语句：它不注册 `StmtRule`、不产生语句节点，只提供
一颗可复用的表达式文法节点，由宿主语句在需要的位置接进来。

```
refExp = Keyword("ref") + Symbol("(") + commonExp + (Symbol(",") + commonExp)? + Symbol(")")
```

- `Keyword("…")` / `Symbol("…")` = `TokenNode`（词法分类 + 词形精确匹配），`commonExp` = 一般表达式（[exp.md](exp.md)）。
- `+` = `SeqNode` 顺序拼接；`( … )?` = 可选 0 或 1 次（`RepeatNode{…, 0, 1}`，与
  `var.md` / `import.md` 的 `(0, 1)` 记法等价）。
- **`ref` 是保留关键字**（`KeywordTokenId`）：不可再作标识符 / 成员名 / 变量名。这是文法
  可判定的前提——否则 `ref(a, b)` 会被 `commonExp` 的 `{Word, IdentifierTokenId}` 通配
  当成普通的 `FuncCall{Var(ref), …}` 吃掉。

实现：`src/biuc/ref.hpp` 的 `makeRefExp(commonExp, keywords)`（返回
`SelectNode{ refCall, commonExp }`，并把 `ref` 插入 keywordSet）。

### 1.1 与 `letStmt` / `constStmt` 的接线

`refExp` 本体**不含** `commonExp` 回退分支；回退放在**槽位**上：

| 语句 | 初始化槽 |
|---|---|
| `letStmt` | `refExp / commonExp` |
| `constStmt` | `refExp / commonExp` |

`/` = 选择（`SelectNode`，第一分支优先）。两条分支互斥且与顺序无关：`refExp` 必以关键字
`ref` 起首，`commonExp` 的原子表里没有它。因此 `let a: Int = 1` 与 `let r: Any = ref(a, b)`
都解析。

**类型约束槽仍用 `commonExp`**——`ref` 只涉及初始化值（约束本身必写，见
[var.md](var.md) §1）。

## 2. 语义

| 形式 | 含义 |
|---|---|
| `ref(getter, setter)` | 新建 `biu_ref` 对象，两个成员分别存放两个表达式的求值结果 |
| `ref(x)` | **保持 ref 结构**：把 `x` 按「不解 ref」的方式求值，结果必须确实是一个 `biu_ref`，否则**运行时报错**；结果就是那个 ref（不新建对象） |

### 2.1 不变量：getter 不得返回 ref

**解 ref 必须产出「值」**。`ref` 是值的代理，如果 getter 又交出一个 `biu_ref`，代理链
就没有终点——这不是「多解一层」，而是一个错误：

> `biu_ref_resolve` 拿到 getter 的结果后，若该结果是 `GC_TYPE_REF` → **置错并返回 NULL**
> （`docs/grammar/ref.md` §6、`ops.h` §10）。

`NULL`（`builtin.None`）是**合法**结果——None 不是 ref。

## 3. AST 形状与规整

`SelectNode` 的两个分支直接返回子规则的解析结果，成功的 `refExp` 节点因此是**无 rule、
无 subId** 的组合子节点（与 VarLike 的 `(expr)` / `{… -> …}` 同一处境，见
[exp.md](exp.md) §9.1）：

```
refSeq: SeqNode [ Token(ref), Token("("), <getter AST>, <逗号组>, Token(")") ]
逗号组: RepeatNode 结果 —— 空（1 参数）或 [ SeqNode [ Token(","), <setter AST> ] ]
```

求值降级要求节点有身份，故在转 `$IR` 时由 `normalizeRefExp` 规整为：

| 字段 | 值 |
|---|---|
| `rule` | `builtin/expression-stmt` |
| `subId` | `CommonExpId::Ref` |
| `subNodes` | `[getter]` 或 `[getter, setter]`（标点与可选组包装全部剥掉） |

- 判据：`rule` 为空 且 首个 subNode 是 `Token` 且 `subtype == KeywordTokenId` 且 `data == u8"ref"`。
- 逐节点递归，风格与 `normalizeCommonExpVarLike` 一致（`exp.hpp`）。
- 调用点：`var.hpp` 的 `varMakeExprNode`（`$IR/var_type` / `$IR/var_init` 载荷构造），在
  `normalizeCommonExpVarLike` 之后。

**为什么用 `subId` 而不是新 `$IR` 规则**：`irLowerExp` 只接受 `builtin/expression-stmt` +
`subId` 分派，`Ref` 是表达式节点，沿用同一表示后 `irGenTable` 仍是 14 项，无需新规则。

`CommonExpId::Ref` 追加在枚举**末尾**（`Range` 之后）——既有 35 个 id 数值不变；它**不在**
`commonExp` 的 `wordMap` / `opTable` 里，只由本组件产生。

## 4. 代码生成

`mlir_exp.hpp` 的 `irLowerRef`（表项 `{CommonExpId::Ref, "Ref", …, &irLowerRef}`，节点表 35 → 36）。

### 4.1 两种形态

| 形式 | 生成序列 | 结果槽 |
|---|---|---|
| **2 参数** | getter → 槽 d；setter → 槽 d+1；`biu_ref_new(ctx, read d, read d+1)` 覆写 d；`pop d+1` | d |
| **1 参数** | 内层表达式按 **keep-ref** 求值 → 槽 d；`biu_ref_check(ctx, read d)` 覆写 d | d |

`subNodes.size()` 只能是 1 或 2，其它 → 编译期报错（防御）。

### 4.2 keep-ref 求值路径

`irLowerExp(state, stack, node, keepRef)`：`keepRef = true` 只接受**可能产出 ref** 的形态。

| 内层节点 | 处理 |
|---|---|
| `SubExp`（`( … )`） | 递归（括号透传，仍 keep-ref） |
| `Var` | `irLowerVar` —— 槽原语本就返回裸值，**不加** `biu_ref_resolve` |
| `Ref` | 本身就是 ref |
| `FuncCall` | `biu_invoke_keep_ref`（不解 ref） |
| `Member`（`a.b`） | **编译期报错**：「ref(...) 的内层表达式不能是成员访问」——见下 |
| 其它（`Int` / 二元 / `Index` / `TypeSpec` …） | **编译期报错**：「refExp 的内层表达式必须可能产出 ref」 |

即允许的内层形态是 **4 类**：`Var` / `Ref` / `括弧` / `FuncCall`。

**为什么成员访问不行**：成员读只有 `biu_get` 一个入口，而它**默认解 ref 且不可撤销**；
同时成员槽里不可能存在 ref——写成员槽的唯一入口 `biu_set` 对 `FIELD_TAG_REF` 槽**保守拒绝**
（"REF 语义未实现"），全仓没有任何代码写入该标签（代码生成确实会发射 `biu_set`——赋值语句
的成员通路，见 [assign.md](assign.md) §3.2——但槽 tag 检查在它之前）。运行期因此**不提供**
`biu_get_keep_ref`（见 §6），「保持成员的 ref」在本语言里没有正当语义。形态检查**先于**子节点降级（同 `irLowerIndex` 的惯例），所以错误不取决于
base 是否可见。

实现上 `irLowerFuncCall` 拆成 `Impl(…, bool keepRef)` + 两参包装：表项签名必须保持
`size_t(*)(IrGenState&, IrExpStack&, const AST&)`；`irLowerMember` 不需要——它只有一条路径。

### 4.3 `Var` 读默认解 ref

`irLowerExp` 的**后置步骤**（handler 之外）统一处理：

```cpp
slot = entry->handler(state, stack, node);
if (id == CommonExpId::Var)   // 且 keepRef == false
    irFramePush(state, slot, biu_ref_resolve(ctx, irFrameRead(state, slot)));
```

槽原语（`biu_frame_var_value` / `biu_closure_var_at` / `biu_builtin_var_at`）保持**裸值**
语义不变——解 ref 是语言层规则，落在生成侧。

### 4.4 峰值

| 形式 | 峰值 |
|---|---|
| 2 参数 | `max(peak(getter), 1 + peak(setter))` |
| 1 参数 | `peak(getter)`（`biu_ref_check` 在同槽覆写，不额外占槽） |

帧容量公式不变：`BIU_FRAME_VAR_BASE + 语句峰值（+ 帧变量）`。

## 5. 运行期原语（`ops.h` §10）

五条原语：构造 / 解 ref / 保持 ref 校验，以及两个「不解 ref」变体。

| 原语 | 契约 |
|---|---|
| `biu_ref_new(ctx, getter, setter)` | 新建 `GC_TYPE_REF`；`setter` 可为 `NULL`；`pin=false`（调用方立即存帧槽保活，与 `biu_tuple_new` 同纪律） |
| `biu_ref_resolve(ctx, value)` | 非 ref → **原样返回**（幂等）；ref → 以空实参调用 getter 并返回结果。getter 为 `NULL` / 调用失败 / **结果是 ref** → 置错 + `NULL`。结果为 `NULL`（None）合法 |
| `biu_ref_check(ctx, value)` | 必须是 `GC_TYPE_REF`，否则置错 + `NULL`；命中则原样返回 |
| `biu_call_keep_ref(ctx, callee, args, kwargs)` | 同 `biu_call`，但**不解 ref**（`biu_ref_resolve` 调 getter 用它；`ref(f())` 也用） |
| `biu_invoke_keep_ref(ctx, callee, args, kwargs)` | 同 `biu_invoke`，但**不解 ref**（class 分支仍走 `biu_new`；`ref(f())` 用） |

`biu_ref_resolve` 内部用 `biu_call_keep_ref` 调用 getter——这样「getter 返回 ref」能被
下面的检查显式捕获，而不是被 `biu_call` 自己的解 ref 静默穿透：

```c
if (result != NULL && ((biu_object *)result)->head.type == GC_TYPE_REF) { ops_error(ctx); return NULL; }
```

对象布局（`biu_ref { gc_head head; biu_ptr getter; biu_ptr setter; }`）与 GC 遍历见
[../runtime/gc.md](../runtime/gc.md) §3.4/§6。

**`setter` 的调用点** = 赋值语句的「其它」通路：`biu_ref_assign(ctx, 目标, 值)` 以值作唯一
位置实参调用 setter（[assign.md](assign.md) §3.3、§5）。它同样用 `biu_call_keep_ref`——
setter 的返回值不参与赋值语义，若恰为 ref 不该顺带触发一次 getter。

## 6. 默认解 ref 的规则

「不存在保持 ref 条件时，取值路径一律解 ref」——落在下面这些点上：

| 取值路径 | 行为 |
|---|---|
| `biu_call`（含 `biu_call_op` / `biu_call_op_at` —— 它们经 `biu_call`） | 返回值是 ref → 解 ref |
| `biu_invoke` → `biu_call` | 传递获得解 ref |
| `biu_get` | 返回值是 ref → 解 ref |
| `Var` 节点求值（生成侧） | 槽值经 `biu_ref_resolve` |

**「保持 ref」通道**只有一条：`refExp` 的单参数形式 `ref(x)`。它把内层表达式换成
`*_keep_ref` 变体求值（§4.2），再经 `biu_ref_check` 校验——因此内层只允许 4 类形态
（`Var` / `Ref` / `括弧` / `FuncCall`）。

**刻意没有 `biu_get_keep_ref`**（成员读的「保持 ref」变体）：

1. `biu_get` 的解 ref **不可撤销**，而成员读的设计语义就是「取值」（本文件 §6 第一张表）；
2. 成员槽里**不可能存在 ref**——写成员槽的唯一入口 `biu_set` 对 `FIELD_TAG_REF` 槽保守拒绝
   （"REF 语义未实现"），全仓没有任何代码写入该标签（赋值语句的成员通路会发射 `biu_set`，
   见 [assign.md](assign.md) §3.2，但槽 tag 检查先于写入）；
3. ref 只可能来自 `ref(...)`，而它只能出现在 `let` / `const` 的初始化槽 → ref 只落进
   **变量槽**（`var_desc` 第 3 槽）；变量读走槽原语（本就裸值）+ 生成侧 `biu_ref_resolve`，
   **从不经过 `biu_get`**。

所以这条路径本就不可能产出 ref，"保持成员的 ref"没有正当语义；`ref(a.b)` 因此是
**编译期错误**（§4.2/§8），运行期也不必为此多一个 API。

错误传播遵循 runtime 既有纪律（`ops` 入口清错，`ops.h` §9）：本轮的「运行时报错」指的是
**该原语置位 `ctx->error` 并返回 `NULL`**；跨语句的异常传播语义仍是后续轮次。

## 7. 与 `letStmt` / `constStmt` 的接线

1. `var.hpp` 的 `initGroup` 用 `makeRefExp(commonExp, keywords)` 返回值作初始化表达式（槽位
   `refExp / commonExp`）；`makeRefExp` 内部登记 `ref` 关键字 → 装配双点（`compile.hpp`
   构造、`test/grammar_test_util.hpp` 的 `makeStandardBlock`）自动同步。
2. `varMakeExprNode` 在 `normalizeCommonExpVarLike` 之后调用 `normalizeRefExp`（对
   `$IR/var_type` 子树是空操作）。
3. 变量存储规则不变（[var.md](var.md) §2）：模块级 → 模块 closure，嵌套 block → 栈帧变量区。
   ref 就是普通值，随变量一起存。

## 8. 非目标（本轮记录在案的行为）

| 边界 | 现状 |
|---|---|
| `refExp` 只接在 `let` / `const` 的初始化槽 | `ref(x) + 1`、`f(ref(x))`、`a[ref(b)]` 目前**解析期失败**（组件不在 `commonExp` 里） |
| `ref(...)` 的参数位置是 `commonExp` | 嵌套 `ref(ref(a), b)` 目前**解析期失败** |
| 1 参数形式的「保持」只覆盖 4 类内层形态（`Var` / `Ref` / `括弧` / `FuncCall`） | 其它形态**编译期**报错（§4.2），不静默降级 |
| 成员访问不能保持 ref：`ref(a.b)` | **编译期报错**「不能是成员访问」——成员读默认解 ref 且不可撤销，成员槽也无 ref 来源（§4.2/§6） |
| 经 setter 赋值只走「目标本身求值出 ref」这条路 | 赋值语句的 `Var` 目标是**覆盖变量**（不调 setter），见 [assign.md](assign.md) §3.1/§3.3 |
| 异常传播 | 见 §6 末尾 |

## 9. 示例与测试

示例程序：`grammar_test/exp/demo_ref.biu`

```
let r: Any = ref(getter, setter)
const c: Any = ref(r)
let n: Any = 42
```

`getter` / `setter` 是外部注入的 mock（0 参数 native 函数），故该示例由测试夹具提供上下文
（因此它**不能**单独过 CLI——`biu build` 会报未定义标识符，这是既有约定）；
`let n: Any = 42` 覆盖初始化槽的回退分支。类型约束必写（[var.md](var.md) §1），故三行都带 `: Any`。

| 测试 | 覆盖 |
|---|---|
| `test/ref_test.cpp`（`[ref]`） | 文法两形态与错误路径、AST 规整、与 `let`/`const` 接线、非目标守卫 |
| `test/ops_test.cpp`（`[ops][ref]`） | 五条原语的契约：解 ref 幂等 / getter 结果不得为 ref / `*_keep_ref` 裸返回 / `biu_get` 对变量槽里的 ref 解 ref |
| `test/exp_lowering_test.cpp`（`[ExpLowering][ref]`） | MLIR 结构（`biu_ref_new` / `biu_ref_check` / `biu_ref_resolve` / 帧容量）、`ref(a.b)` 编译期拒绝、JIT 端到端（存储形态用测试侧 `var_desc` 裸读断言） |
| `test/var_test.cpp`（`[var][ref]`） | `$IR/var_init` 载荷里的 `Ref` 节点 vs 回退分支 |
| `test/exp_lowering_test.cpp`（`[ExpLowering][assign]`） | setter 的调用点：目标按 keep-ref 求值后 `biu_ref_assign` 调用 setter 并收到右值；非 ref 目标 → 运行期拒绝 |
