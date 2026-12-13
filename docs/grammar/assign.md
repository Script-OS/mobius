# 赋值语句（`assignStmt`）

> 语句规格。等号右侧是被赋的值，左侧是赋值目标；目标按**最终形态**分三条通路落地。
> 本文件是语法、`$IR` 表示、代码生成、运行期原语与错误边界的唯一 oracle。

## 1. 语法

```
macro stmt assignStmt None commonExp + Symbol("=") + commonExp
```

- `commonExp` = 一般表达式（[exp.md](exp.md)）；`Symbol("=")` = `TokenNode`（词法分类 +
  词形精确匹配）；`+` = `SeqNode` 顺序拼接。
- 规则键：`builtin/assignStmt`（`StmtRule`，category 0，`subBlock = nullptr`）。
- 实现：`src/biuc/assign.hpp` 的 `initAssignStmt(commonBlock, commonExp, keywords, transforms)`。

### 1.1 为什么 `=` 不会与表达式文法冲突

| 事实 | 结论 |
|---|---|
| `=` **不是** `commonExp` 的运算符（`exp.hpp` 的 `opTable` 里没有它） | `a = 1` 里左侧的 `commonExp` 解析到 `=` 处就停住，语句层因此能接着匹配 `Symbol("=")` |
| `==` 是 `commonExp` 层的比较运算符 | `a == b` 被表达式**整体**吃掉；赋值规则因「下一个 token 不是 `=`」失败回退 → 仍归 `expression-stmt` |
| `commonExp` 里唯一的 `Identifier '=' commonExp` 只在**列表槽位**（`FuncCall` / `TypeSpec` 的具名实参） | 与语句层无关：`a = f(1, y = 2)` 两侧都合法且互不干扰 |
| `let` / `const` / `macro` / `import` / `pass` 的首 token 是关键字，`commonExp` 的 `Var` 原子只吃 `<Word,0>` | 与赋值语句首 token 不重叠，规则顺序不影响它们 |

### 1.2 装配位置

`compile.hpp` 的 `CompileContext` 构造里按 **vars → assign → imports** 的顺序注册
（`BlockRule::parse` 按子规则**逆序**匹配，故实际尝试顺序是
`import > assign > let/const > macro > pass > expression-stmt`）。赋值语句必须在
`expression-stmt` **之前**被尝试——否则 `a = 1` 会先落到表达式语句上并在 `=` 处失败。

`test/grammar_test_util.hpp` 的 `makeStandardBlock` 同步调用（**装配双点纪律**）。

## 2. AST 与 `$IR`

### 2.1 解析结果

根节点是 `StmtRule` 的包装，`subNodes[0]` = `rootNode`（`SeqNode`）的解析结果：

```
assignStmt                       rule = {builtin, assignStmt}, subId = 0
└── SeqNode  subNodes = [目标 AST, '=' token, 值 AST]
```

`assignStmtInfo(stmt)` 按此固定形状提取 `{target, value}`；形状不符 → 语义检查报「赋值语句
结构非法」。

### 2.2 转换结果

`$IR/assign`（`subId = 0`）**直接带两个表达式子节点**（与 `$IR/exp` 同款，不加载荷包装）：

```
$IR/assign
├── subNodes[0]  目标表达式（builtin/expression-stmt + subId = CommonExpId）
└── subNodes[1]  值表达式
```

构造时对两者各调一次 `normalizeCommonExpVarLike`（括号 / 函数类型等 VarLike 节点规整）与
`normalizeRefExp`（`ref(...)` 组件规整），父链置空交给 `linkParents` 重建——与
`$IR/exp` / `$IR/var_init` 的同一组 helper。

三阶段回调（[../compile.md](../compile.md) §5）：

| 阶段 | 行为 |
|---|---|
| SemanticCheck | 结构校验（见 §2.1） |
| VarRegister | **不设置**——赋值不引入新名字 |
| SyntaxConvert | 就地替换为 `$IR/assign`（返回 1 个节点） |

## 3. 三条赋值通路

代码生成按目标表达式的**最终形态**分档（`irAssignClassify`）。分类前先**递归剥掉外层
括号**（`(a) = 1` 与 `a = 1` 同义——括号是层 0 的 VarLike，节点 `subId = SubExp`）。

| 目标最终形态 | 通路 | 生成的调用 |
|---|---|---|
| `Var` | 向变量赋值（§3.1） | `biu_frame_var_set` / `biu_closure_var_set` |
| `Member`（`a.b`） | 成员写（§3.2） | `biu_set` |
| 其它 | 经 ref 的 setter 赋值（§3.3） | `biu_ref_assign` |

**没有「编译期拒绝」档**：除两类编译期已知的只读目标（§3.1）之外，目标能不能写是
**运行期**事实，由 §3.3 的原语裁决。

### 3.1 `Var` 目标：向变量赋值

| 步骤 | 行为 |
|---|---|
| 1 | `LexicalScope::resolve(name)` 得 `VarBinding{place, index, depth, isConst}` |
| 2 | 未定义 → **编译错误**（与读路径同一个 `irUndefinedVar` 消息） |
| 3 | `place == Builtin` → **编译错误**「不能给 builtin 导出变量赋值」（builtin 导出变量恒只读） |
| 4 | `isConst` → **编译错误**「不能给 const 变量赋值」 |
| 5 | 右侧表达式求值到求值栈槽 0 |
| 6 | `Frame` → `biu_frame_var_set(ctx, frame, frameVarBase + index, 值)`；`Closure` → 与读路径**同一个** `irResolveClosure`（本函数有 closure 走 `biu_frame_closure`，否则走 `callee.__closure`，再逐层 `biu_closure_parent`）→ `biu_closure_var_set(ctx, closure, index, 值)` |
| 7 | 弹槽 0 |

`isConst` 的来源（`LexicalScope` 侧）：

| 绑定处 | 只读性 |
|---|---|
| `irBindModuleScope`：`$IR/import` 的 `import_bind` | 恒 `true`（import 绑定只读） |
| `irBindModuleScope`：`$IR/var_def` | `subId == 1`（`const`）为 `true` |
| `irGenerateVarDef` 的帧路径 | 同 `subId`（`const` → `true`） |
| `generateIR` 的 `ambientVars`（宿主预置） | `false`（可写） |

运行期 `biu_frame_var_set` / `biu_closure_var_set` 仍会再查 `var_desc` 值槽的
`FIELD_TAG_CONST`——编译期检查是**主要**拦截，运行期是嵌入宿主绕过前端时的兜底。

### 3.2 `Member` 目标：转 `biu_set`

| 步骤 | 行为 |
|---|---|
| 1 | base 表达式求值到槽 0 |
| 2 | 成员名 = `.名` 子树的**末 token**（`irLastToken`），编译期生成 `biu_bytes` 常量 |
| 3 | 右侧表达式求值到槽 1 |
| 4 | `biu_set(ctx, base, 名字, 值)`（返回 void；语义见 [ops.h](../runtime/runtime.md) §0–§3） |
| 5 | 弹槽 1、弹槽 0 |

`biu_set` 的既有规则在这里第一次被代码生成消费：成员槽 tag `CONST` / `REF` → 拒绝；内部类型
对象 → 只读；**普通实例 → 类型约束校验后写入**；module → 子模块只读 / 覆盖已存在变量 /
新增拒绝 + **类型约束校验**（本轮补齐，与 §5 的按槽写原语同规则）。

### 3.3 其它目标：保持 ref → 调 setter

| 步骤 | 行为 |
|---|---|
| 1 | 目标求值到槽 0：`Ref` / `FuncCall` / `Index` 按**保持 ref**（`irLowerExpKeepRef` → `biu_call_keep_ref` / `biu_invoke_keep_ref` / `biu_call_op_at_keep_ref`；不解 ref）；其余形态按该节点自身的既有求值规则 |
| 2 | 右侧表达式求值到槽 1 |
| 3 | `biu_ref_assign(ctx, 目标, 值)` |
| 4 | 弹槽 1、弹槽 0 |

运行期判定（`biu_ref_assign`）：目标不是 `biu_ref` → **运行期报错**「赋值目标不是 ref」；
`setter == NULL` → **运行期报错**「ref 的 setter 无效」；否则以「值」为唯一位置实参调用
setter，结果丢弃。

> 注意 `Var` 目标**不走**这条路：`let v: Any = keeper()` 之后 `v = 7` 是**覆盖变量**（§3.1），
> 不会调用 `v` 里那个 ref 的 setter。经 setter 赋值只发生在「目标本身求值出一个 ref」时。

## 4. 代码生成（MLIR）

`irGenTable` 新增一项 `{IR_RULE_SET, u8"assign"} → irGenerateAssign`（14 → **15** 项）。
求值栈峰值由 `irAssignPeak` 计入 `irExpPeakOfBlock`（帧容量 = `BIU_FRAME_VAR_BASE` + 峰值 +
帧变量数）。

| 通路 | 求值栈峰值 |
|---|---|
| `Var` | `peak(值)`（目标不占槽：只在编译期解析 + 运行期按槽写） |
| `Member` | `max(peak(base), 1 + peak(值))` |
| 其它 | `max(peak(目标), 1 + peak(值))` |

语句本身不产出值：两条临时槽用完即弹（先高后低），与 `$IR/exp` 的收尾同款。语句级诊断位置
取 `$IR/assign` 节点的源码位置。

## 5. 运行期原语（`ops.h` §11）

```c
bool biu_frame_var_set(runtime_ctx *ctx, biu_ptr frame, size_t slot, biu_ptr value);
bool biu_closure_var_set(runtime_ctx *ctx, biu_ptr closure, size_t index, biu_ptr value);
bool biu_ref_assign(runtime_ctx *ctx, biu_ptr target, biu_ptr value);
```

| 原语 | 契约 |
|---|---|
| `biu_frame_var_set` | 帧变量按槽写：`frame` 须为帧、`slot` 在容量内、槽内为合法 `var_desc`（三槽）；否则置错 + `false` |
| `biu_closure_var_set` | closure 变量按槽写：`closure` 须为 closure 元组（`size >= BIU_CLOSURE_VAR_BASE`）、`index` 在 `[0, size - BIU_CLOSURE_VAR_BASE)` 内、槽内为合法 `var_desc`；否则置错 + `false` |
| `biu_ref_assign` | 目标必须是 `GC_TYPE_REF`（否则置错）；`setter` 为 `NULL` → 置错；否则以 `value` 为唯一位置实参调用 setter，结果丢弃，返回 `true` |

两条写变量的原语（共用 `var_desc` 写入段）：

1. 值槽 tag `FIELD_TAG_CONST` → 置错 + `false`，**不写**；
2. 类型约束槽非 `NULL` → `biu_obj_is_type(ctx, value, type)` 判定，不满足 → 置错 + `false`，
   **不写**（`NULL` 值 = `builtin.None` 对任意约束恒真，故 `let x: Int` 之后 `x = None` 合法）；
3. 通过 → 值槽写**裸指针**（tag = `FIELD_TAG_COMMON`）。

`biu_ref_assign` 用 `biu_call_keep_ref` 调 setter（**不解 ref**）：setter 的返回值不参与赋值
语义，若它恰是 ref 不该顺带触发一次 getter。实参元组 `pin=true` 创建、调用结束即 unpin
（与 `biu_call_op` 的实参装配同款）。

错误纪律同 `ops.h` §8/§9：**只置不清** `ctx->error`（参与线性生成代码，失败必须存活到函数
返回）。

## 6. 非目标

| 边界 | 现状 |
|---|---|
| 复合赋值（`+=` 等） | 未实现；`Symbol("+=")` 不在词法层，`a += 1` 在 `+` 处解析失败 |
| 链式赋值（`a = b = c`） | 右侧是 `commonExp`，在第二个 `=` 处停住 → 解析失败 |
| 赋值表达式化（`if (a = 1)`） | 赋值只在**语句层**；`commonExp` 里没有 `=` 运算符 |
| 成员级编译期 const 检查（`const m` 的 `m.x = 1`） | 不做——由运行期 `biu_set` 定夺 |
| 嵌套 block 的控制流代码生成 | 帧变量写原语已实现并单测，但当前没有可达的控制流语句使其生效 |
| 跨语句的异常传播 | 与既有一致（见 [exp.md](exp.md) §9 末尾） |

## 7. 示例与测试

示例程序：`grammar_test/exp/demo_assign.biu`

```
let x: Any = 1
x = 2
const k: Any = 3
x = k
```

> 类型约束必写（[var.md](var.md) §1）：`let x = 1` / `const k = 3` 这种写法在**解析期**失败。

| 测试 | 覆盖 |
|---|---|
| `test/assign_test.cpp`（`[assign]`） | 文法形态与错误路径、`a == b` 仍归 `expression-stmt`、根 `SeqNode` 形状、`$IR/assign` 两个子节点与规整（括号 / `ref` 组件 / Member） |
| `test/ops_test.cpp`（`[ops][assign]`） | 三条原语契约：正常写 / const 拒绝 / 类型约束拒绝 / 非法入参 / 非 ref 目标 / `setter == NULL` / 检查先于写入 / module 变量 `biu_set` 的约束补齐 |
| `test/exp_lowering_test.cpp`（`[ExpLowering][assign]`） | MLIR 结构（槽号、峰值、`biu_set` / `biu_ref_assign` / `biu_invoke_keep_ref` 的实参）、编译期拦截（`const` / builtin）、JIT 端到端（变量改写、setter 收到右值、类型不符不写、非 ref 目标不触碰变量） |
| `test/compile_test.cpp`（`[Compile]`） | transform 规则表条目数与 `assignStmt` 的阶段形状（无 `varRegister`） |
