# 变量定义与初始化语句（`let` / `const`）

> 实现：`src/biuc/var.hpp`（文法 + 三阶段回调 + `$IR/var_def` 构造）、
> `src/biu_rt/ops.c` §8.1（`biu_var_def` / `biu_frame_var_value`）、
> `src/biu_rt/layout.h`（var_desc 三槽）。
> 相关：[exp.md](exp.md) §9（表达式求值）与 §9.8（词法作用域）、
> [runtime/layout.md](../runtime/layout.md) §2.4 / §2.5 / §4、[compile.md](../compile.md) §3 / §5。

---

## 1. 语法

本节用与 [macro.md](macro.md) **§2.5 的 `macro stmt` 格式 + §2.6 的运算符与 Repeat 记法**
同一表示法描述这两条内置语句规则（`macro stmt <规则名> <子块槽位> <根节点文法>`；EBNF 层
记号见 §2.1、原子词形见 §2.7）：

```
macro stmt letStmt   None Keyword("let") + Identifier() + (Symbol(":") + commonExp)(1, 1) + (Symbol("=") + (refExp | commonExp))(0, 1)
macro stmt constStmt None Keyword("const") + Identifier() + (Symbol(":") + commonExp)(1, 1) + (Symbol("=") + (refExp | commonExp))(1, 1)
```

**内层括号必需**：`+` 的优先级**高于** `|`（[macro.md](macro.md) §2.6 的优先级 2 vs 3），
所以 `refExp | commonExp` 必须用 `( … )` 分组（SubExp，优先级 0），否则会被读成
`(Symbol("=") + refExp) | commonExp`。

**记号约定**：

1. **表示法** `macro stmt <规则名> <子块槽位> <根节点文法>`（定义见 [macro.md](macro.md) §2.5）。
   第二段 = 根节点文法；`None` = **无子块**（`StmtRule` 的 `subBlock` 为空）→ 语句必须直接
   以行尾 `EOL` 结束。
2. **macro 格式层**（本文两条产生式所在的层）：`+` = **Seq** 顺序拼接（`SeqNode`，优先级 2）；
   `|` = **选择**（`SelectNode`，优先级 3，**低于 `+`**——需要时用 `( … )` 分组，即 SubExp）；
   `( … )(min, max)` = **Repeat 后缀**（`RepeatNode{…, min, max}`，优先级 1；与
   [macro.md](macro.md) §2.2 的 `(Identifier() + "." )(0, inf)` 同一写法）。本文用到两种：
   `(0, 1)` = 可选 0 或 1 次、`(1, 1)` = 必需恰好 1 次；未写 `(min, max)` 的元素即必需 1 次。
   运算符与优先级的出处：[macro.md](macro.md) §2.6。
3. **原子与外部规则引用**：`Keyword("…")` / `Identifier()` / `Symbol("…")` = `TokenNode` 的三种
   词法分类（`Word + KeywordTokenId` / `Word + IdentifierTokenId` / `Symbol`，见
   [macro.md](macro.md) §2.7）；`commonExp` = 一般表达式文法（[exp.md](exp.md)）、
   `refExp` = ref 表达式组件（[ref.md](ref.md)）——它们是**外部规则引用**，本文不重复定义。
   [macro.md](macro.md) 的 `qualified_name` 一类派生规则名同样可出现在位置 4。
4. **产生式名 = 规则键第二段**：`letStmt` ↔ `builtin/letStmt`、`constStmt` ↔
   `builtin/constStmt`（与 `macro.md` 的 `macro_stmt` ↔ `builtin/macro_stmt` 同构）。

**与 [macro.md](macro.md) 的对账**（三处写法差异，均非矛盾）：

- **两层记号**：§2.1 的 `A / B` 是 **EBNF 层**（`X := …` 行）的选择记法；本文两条产生式属
  **macro 格式层**，故选择写作 `|`（§2.5 自己的宏格式行同样是 `( Identifier("None") | qualified_name )`）。
  其他文档里散文式的 `refExp / commonExp`（[ref.md](ref.md) §1.1、[compile.md](../compile.md) §3 等）
  读作「`refExp` 优先、否则 `commonExp`」，与本文的 `refExp | commonExp` 同一含义。
- **`Keyword("let")` 与 `Identifier("stmt")`**：[macro.md](macro.md) §2.5 把 `stmt` / `None`
  写作 `Identifier("…")`，因为它们是**普通标识符**（§2.7 末段明示 `Identifier("someText")`
  只匹配 `<Word,0>` 且值为该词）；`let` / `const` 是**真关键字**（`initVarsStmt` 里
  `keywordSet->insert`），故写作 `Keyword("let")` / `Keyword("const")`——两者是**不同原子**，
  不可互换。`block` 现在也已是关键字，[macro.md](macro.md) §2.3–§2.4 使用
  `Keyword("block")`，不得再写成 `Identifier("block")`。
- **裸字面与 `Symbol`**：§2.2 的裸字面 `"."` 与本文的 `Symbol(".")` 是同一个
  `TokenNode{Symbol, 0, "."}`（§2.7 的「派生记法」）；本文统一写 `Symbol(…)` 并统一用双引号
  （[exp.md](exp.md) 里 `Symbol(…)` 用单引号，同一记号、仅排版差异）。

四个部分与含义：

| 部分 | 形式 | 语义 |
|---|---|---|
| ① 种类 | `Keyword("let")` / `Keyword("const")` | `let` = 一般可读写变量；`const` = read-only 变量，**仅在本次初始化过程中可写** |
| ② 变量名 | `Identifier()` | 在当前**控制流级词法作用域**内不得重复；模块级还与模块根 scope 查重（§4） |
| ③ 类型约束 | `(Symbol(":") + commonExp)(1, 1)` | **必须写**（源码不允许省略）。描述变量的具体约束；省略 `:` 的源码在解析期失败（`block parse failed.`）。放弃约束请显式写 `Any`（§5.2） |
| ④ 初始化 | `(Symbol("=") + (refExp \| commonExp))(0, 1)`（`letStmt`）/ `(Symbol("=") + (refExp \| commonExp))(1, 1)`（`constStmt`） | `let` 可选（省略 → 值 = `builtin.None`）；`const` **必需**。值为 **`refExp` 组件优先**（`ref(...)`），否则回退 `commonExp`，见 [ref.md](ref.md) §7 |

规则键：`builtin/letStmt`、`builtin/constStmt`（与 `builtin/import*`、`builtin/pass` 同级）。
两条语句都以 EOL 结束（`StmtRule` 无 `subBlock`，即上面第二段的 `None`），与 `pass` / `import` 一致。

### 1.1 终结符与歧义

- `let` / `const` 注册为**保留关键字**（subtype 1），因此 `expression-stmt`（以标识符
  subtype 0 开头）不会误吃它们。`BlockRule::parse` 按子规则**逆序**匹配：`initVarsStmt`
  在 `initImportsStmt` **之前**注册（`import` 保持「最后注册 → 最先尝试」的既有约定），
  两条规则因此在其后、`expression-stmt` 之前被尝试；三者首 token 各不相同，互不干扰。
- `:` 与 commonExp **层 13 的 `Range`** 不冲突：变量名由 `TokenNode` 单独吃掉，`:` 之后的
  `commonExp` 从新位置开始；因此 `let x: a : b` 的类型约束是 `Range(a, b)`。
- `=` **不在** commonExp 的运算符表里，所以类型约束的 `commonExp` 自然在 `=` 处截断
  （`let x: Int = 1` → 约束 `Int`、初始化 `1`）。
- 畸形语句（`const k` 缺 `=`、`let = 1` 缺名、**`let x` / `let x = 5` / `const k = 5` 缺类型约束**）
  在**解析期**失败：`block parse failed.` ——与 import 的畸形语句同一约定（无规则匹配即语法错误）。
- 各组一律用 `RepeatNode`：**类型组恒 `RepeatNode{…, 1, 1}`（必写）**；初始化组 `letStmt` 为
  `RepeatNode{…, 0, 1}`、`constStmt` 为 `RepeatNode{…, 1, 1}`。两条语句因此具有**相同的
  AST 形状**（SeqNode 的 4 个子节点：种类 token / 名 token / 类型组 / 初始化组），语义提取
  与 `$IR` 构造共用一套代码。类型组由可选改为必写**没有改变这个形状**（仍是 1 个
  `SeqNode{ ':', commonExp }`），故 `varStmtInfo` / `varGroupExpression` / `$IR` 构造零改动。
- `ref` 注册为**保留关键字**（由 `makeRefExp` 完成，装配双点自动同步），因此 `ref` 不能作
  变量名 / 成员名；初始化槽的两条分支（`refExp` 与 `commonExp`）互斥，与顺序无关。

---

## 2. 变量的运行期位置

**存放位置由声明所在的词法层决定**——不同层用不同载体，槽号都是编译期常量
（[runtime/layout.md](../runtime/layout.md) §2.4 / §4）：

| 声明所在层 | 载体 | 落地原语 | 生命周期 |
|---|---|---|---|
| **模块级**（文件根 block） | **模块 closure**（`module.body[BIU_MODULE_VARS_FIELD]`） | `biu_scope_var_def` | 随 module 存活——`init` 返回后变量仍在 |
| **嵌套 block 内**（控制流语句体，如 `if` 分支体） | 本函数栈帧的 `[frameVarBase, frameVarBase + n)` 段 | `biu_var_def` | 随栈帧（函数返回即回收） |
| **被内层 `def` 捕获** | **本函数 closure** 的变量槽 | `biu_closure_var_def` | 随函数**对象**存活——本栈帧销毁后内层函数仍可读写 |
| — | 模块 closure / 函数级 closure | `biu_scope_define`（`import` 绑定）、`ambientVars`（宿主预置） | 随宿主作用域 |

- **为什么模块级必须进 closure**：文件根 block 的语句就是模块初始化语句，运行在 module
  的 `init` 入口里；该入口的栈帧在返回时经 `biu_frame_leave` 断链回收。变量若留在帧里，
  `init` 一返回就失联。模块 closure 由 module 对象持有，是唯一能跨 `init` 存活的载体
  ——这也是 `import` 绑定一直以来的落点。
- **模块级槽号**＝模块 closure 的预扫描槽序：`generateIR` 先把模块作用域的全部名字
  （`$IR/import` 的绑定名 + `$IR/var_def` 的变量名 + 顶层定义名）按**源码顺序**预扫描进
  `LexicalScope`（`irBindModuleScope`）；module init 入口先按总数调用
  `biu_scope_reserve` 预分配 closure，运行期按同一顺序写入第一个空槽（无空槽才追加）→
  编译期槽号 == 运行期槽号。
- **模块环境稳定性**：预分配的 closure 被顶层函数/类在定义点保存；后续模块级绑定原位
  填入，不会替换它们的闭包。因此 `def` / `class` 即使早于后续 `let` / `const` / `import`
  创建，之后调用仍能读取这些后置绑定；未初始化槽保持 NULL，提前读取报运行期错误。
- **嵌套 block 的槽号**＝`frameVarBase`（= 本函数求值栈峰值）+ 函数级变量序数。
- 名字**只用于编译期解析**：生成代码里既没有变量名字符串的比较，也没有运行期查表
  ——模块级 `Var` 取值为 `biu_closure_var_at(模块 closure, 常量槽号)`，嵌套 block 内为
  `biu_frame_var_value(ctx, frame, 常量槽号)`（[exp.md](exp.md) §9.8）。
- var_desc 里的名字槽是给诊断 / 内省用的，**不参与查找**。

---

## 3. 编译阶段（docs/compile.md §5 的五阶段，本语句用三阶段）

| 阶段 | 行为 |
|---|---|
| **SemanticCheck** | 结构校验：必须是 `let` / `const` 之一，且能取到变量名；`const` 必须带初始化。失败 → `变量定义语句结构非法` |
| **VarRegister** | ① 在**当前控制流级词法作用域**（= `node.parent`，直接外层 block）内查重：同一 block 中**先前**的兄弟语句已定义同名变量 → `变量名在当前词法作用域中已定义：x`；② 文件根 block 的语句额外与**模块根 scope**（`ImportState::rootScope`，与 `import` 绑定共用）双向查重 → `模块作用域变量名与已定义的名字冲突：x` |
| **VarAnalysis** | 未使用（留待「定义前使用」检查） |
| **SyntaxConvert** | 语句就地替换为 `$IR/var_def`（返回 1 个节点 → `convertNode` 原位替换） |

`VarRegister` 的查重是**无状态**实现：扫描父 block 中位于本源语句之前的兄弟语句，
不引入跨阶段 side table；因此重复驱动 transform 管线也不会误报。

---

## 4. 控制流级词法作用域

**两层作用域，只有一层在运行期有实体**：

| 层 | 运行期实体 | 嵌套 | 编译期表示 |
|---|---|---|---|
| **函数级词法作用域** | 有（栈帧 / closure） | closure 链（§2） | `LexicalScope` 的 `closures` 栈 |
| **控制流级词法作用域** | **无**（块本身没有实体；模块级变量进模块 closure，嵌套 block 内变量进函数栈帧） | 有 | `LexicalScope` 的 `blocks` 栈 |

规则：

1. **名字可见性**由 block 栈决定：查找时**由内向外**走（内层遮蔽外层），
   `popBlockScope()` 之后内层的名字对外层不可见——与 C++ 的 if-block 完全一致。
2. **槽号是函数级的**：控制流级作用域不下沉到运行期，所以它的变量不重新编号；
   两个不同块里的同名变量拿到**不同的帧槽**（函数级序数单调递增，不复用）。
3. **不重名只在当前块内要求**：同一块内前后重复定义 → 编译错误（§3）；
   嵌套块里同名 → 允许（遮蔽）。
4. **名字绑定发生在源码顺序上**：`let x: Int` 之后的名字才解析到它；`let x: Int = x` 右侧的
   `x` 仍解析到外层，`let x: Int` 之前的 `x` 同样解析到外层（与 C++ 一致）。
5. **与模块作用域的关系**：文件根 block 就是模块作用域，模块级 `let` / `const` 与
   `import` 绑定**同域**（都进模块 closure），因此**同名报错**——两种源码顺序都会被查出
   （`import` 先 → 变量定义侧查到；变量先 → `import` 侧查到）。嵌套 block 内的变量才与
   模块 closure 分属不同载体，可同名（内层遮蔽外层）。
6. **公开与否与分配无关**：模块级 `let` / `const` 与其它模块级声明共用模块根 scope；
   按公开名规则，非下划线开头的名字进入 `publics`，下划线开头的名字不公开。**非公开 ≠
   不分配**——下划线开头或其他任何名字都照样在模块 closure 里拿到槽位、持有值
   （`$IR/var_def` 不区分名字形状）。

block 栈在函数体块之外，现在还多出 **`if` 分支体**一层（`$IR/if_body`，[if.md](if.md) §4.1）：
`irGenerateIf` 进入分支体时 `pushBlockScope`、退出时 `popBlockScope`，因此体内 `let` 的名字
在体外部不可见（体外引用 → 编译期「未定义的标识符」），体内变量也**不进模块 closure**。
后续控制流语句（`for` / `while`）落地时，同样在其入口 / 出口各加一次
`pushBlockScope` / `popBlockScope` 即可。

---

## 5. `$IR/var_def`

```
$IR/var_def   subId 0 = let / 1 = const
   subNodes[0] = $IR/var_name  （1 个 Word token = 变量名）
   subNodes[1] = $IR/var_type  （子节点[0] = 类型约束表达式 AST）  ← 源码侧恒在（约束必写）
   subNodes[2] = $IR/var_init  （可选；子节点[0] = 初始化表达式 AST）     ← 源码有 "=" 才有
```

> `$IR/var_type` 对**源码路径恒在**；只有宿主手写 `$IR/var_def` 时才可能缺它 ——
> 此时生成器按 §5.2 的兜底填 `builtin.Any`。

- **有无靠子节点规则名判定**（`$IR/var_type` / `$IR/var_init`），不用 `subId` 位掩码，
  与 `$IR/import_pkg` / `$IR/import_seg` / `$IR/import_bind` 的载荷风格一致；将来追加
  `$IR/var_attr` 之类不破坏顺序语义。
- **省略的部分不伪造空节点**——`$IR` 如实反映源码。「缺省值」在生成期落定。
- 三个载荷规则在 `irGenTable` 里登记 `irGenerateNoop`（只被 `irGenerateVarDef` 直接读取）。

### 5.1 代码生成

`irGenerateVarDef`（`mlir_gen.hpp`）的生成序列。**公共前半段**：

1. 类型约束子表达式（有 `$IR/var_type` 时）降到求值栈槽 0；
2. 初始化子表达式（有 `$IR/var_init` 时）降到下一槽；
3. `name = biu_bytes_new(变量名)`；
   `type` = ① 的结果，**或缺省时 `biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)`**；
   `value` = ② 的结果，或缺省时 `NULL`（`builtin.None`）；
4. 弹出 ①② 的临时槽（结果已由 var_desc 持有）。

**存放位置二分**（`IrGenState::moduleScope`，由 `$IR/func` 的 `subId` 决定：

| 路径 | 判据 | 发出的调用 | 名字绑定 / 帧槽 |
|---|---|---|---|
| **模块级** | `subId == 0`（`biu_module$init$` 入口 = 文件根 block） | `biu_scope_var_def(ctx, callee, name, type, value, isConst)`——`callee` 就是模块对象，与 `irGenerateImport` 同源 | 槽号由预扫描（`irBindModuleScope`）确定，生成时只 `closureVarIndexOf` 校验；**不占帧槽**、`nextVarSlot` 不增 |
| **嵌套 block** | `subId != 0` | `biu_var_def(ctx, frame, frameVarBase + n, name, type, value, isConst)` | 生成后 `bindFrameVar(name, n)`（此刻才对后续语句可见）、`n += 1` |

模块级路径**不再写栈帧**——这是「`init` 返回后变量仍存在」的原因。帧容量公式随之变为
「求值栈峰值 + （模块级路径下 0，否则该 block 的 `$IR/var_def` 数）」。此外，
`biu_module$init$` 入口先调用 `biu_scope_reserve` 预分配全部模块槽位；上表的
`biu_scope_var_def` 调用优先填入第一个空槽。

### 5.2 「无约束 = Any」只剩 `$IR` 兜底

var_desc 的**类型约束槽里 `NULL` 就是 `builtin.None`**（=「只允许 None」的约束，交给
`biu_obj_is_type` 的既有语义），**不承担「Any」的含义**
（[runtime/layout.md](../runtime/layout.md) §4）。因此：

- **源码层不可达**：类型约束必写（§1 的 `(1, 1)`），`let x` / `let x = …` 在**解析期**就
  失败。要「不约束」必须显式写 `Any`，它是一条普通的 `commonExp` → 生成代码把它**当作
  表达式求值**（`biu_builtin_var_at` + 求值栈），与 `Int` / `None` 走同一条路径。
- **`$IR` 层仍是兜底**：宿主可以手写 `$IR/var_def` 而不带 `$IR/var_type` 载荷，此时
  `irGenerateVarDef` 产出 `biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)` 作为 `type` 实参。
  这条分支保留（嵌入方契约不变），只是 `compile.hpp` 的源码路径不再产生它。
- 运行期**不存在** `type == NULL → Any` 的分支。

效果（都有测试守护）：

| 源码 | 类型约束槽 | 结果 |
|---|---|---|
| `let x: Any = 1` | `builtin.Any` 对象 | 通过 |
| `let x: Any`（无初始化） | `builtin.Any` | 通过（值 `None` 对任意类型恒真） |
| `let x: Int`（无初始化） | `builtin.Int` | 通过（值 `None` 对任意类型恒真） |
| `let x: Any = True` | `builtin.Any` | 通过 |
| `let x: Int = True` | `builtin.Int` | **置错**（约束真的生效） |
| `let e: None`（无初始化） | `NULL`（= `builtin.None`） | 通过 |
| `let e: None = 1` | `NULL` | **置错**（None 约束只接受 None） |
| `let x = 1` / `const k = 5` / `let x` | — | **解析期失败**（约束必写） |

`biu_scope_define`（import 绑定）与 builtin init 入口的 16 个导出变量，由**各自的构造器**
显式填 `builtin.Any`；那是构造器自己声明的默认值，同样不是对 `NULL` 的重解释。

### 5.3 `const` 的写保护

两条原语（`biu_scope_var_def` / `biu_var_def`）都按 `isConst` 给**值槽**打 `FIELD_TAG_CONST`：

- 读路径经 `biu_slot_ptr` 归一化 tag，不受影响；
- `biu_set` 遇 CONST 一律拒绝覆盖（`ops.h` §7），§11 的按槽写原语
  （`biu_frame_var_set` / `biu_closure_var_set`）同样拒绝——所以「`const` 只在此次
  初始化可写」在**赋值语句落地之前就已成立**。

赋值语句在此之上还多一层**编译期**拦截：`LexicalScope::VarBinding::isConst`（`const` 定义与
import 绑定为 `true`）使 `const k: Int = 1` 之后的 `k = 2` 直接报编译错误，而不是等到运行期
（[assign.md](assign.md) §3.1）。

---

## 6. 帧容量与槽位规划

```
biu_frame_enter(ctx, peak + frameVars)       // 内部再加 BIU_FRAME_VAR_BASE
  frame.size      = BIU_FRAME_VAR_BASE + peak + frameVars
  frameVarBase    = peak                     // 两段分界：暂存（裸值）/ 变量（var_desc）
  变量 n 的槽号    = frameVarBase + n
```

- `peak` = 承载 block 内 `$IR/exp`、`$IR/var_def` 与 `$IR/assign` 语句的求值栈峰值
  （`irExpPeakOfBlock`）。一条 `var_def` 的峰值按「顺序求值、结果同时存活」算：
  `max(类型峰值, 1 + 初始化峰值)`；`$IR/assign` 的峰值见 [assign.md](assign.md) §4。
- `frameVars` = 承载 block 内 `$IR/var_def` 语句数（`irVarDefCountOfBlock`），
  与生成时的 `nextVarSlot` 同源同序，二者必须相等；但**模块作用域 block 取 0**——
  模块级变量落模块 closure（§2），不占帧槽。只有嵌套 block（如 `if` 分支体）内的变量才计入帧
  ——`irFrameVarCountOfBlock(carrier, moduleScope)` 按此二分统计（[if.md](if.md) §4.1）。
- 槽号是编译期常量；运行期只做边界校验（越界 = 生成代码与规划不一致 → 置错）。

---

## 7. 已知限制与非目标

1. **赋值语句**（`x = …`）已实现，规格见 [assign.md](assign.md)；`const` 目标的编译期
   拦截在 `LexicalScope` 的 `isConst` 上（§5.3）。
2. **嵌套 block 的代码生成**：`if` 分支体已让 `biu_var_def` 的**帧路径真正可达**
   （[if.md](if.md) §4.1）——体内 `let` 落 `frameVarBase + n`、体内可见、体外不可见；
   `[ExpLowering][if]` 的 `JitIfBodyVar` / `JitIfBodyVarNotVisible` 端到端守护。
   `for` / `while` 分支体仍待控制流语句扩展。
3. **显式导出语法**：没有 `export` / `public` 或显式隐藏声明；模块级名字是否公开只由是否以
   `_` 开头控制。非公开变量照样正常分配（落模块 closure），只是不外露。
4. **函数级 closure 变量 / 变量捕获**：`needsClosure()` 恒 false；嵌套函数落地时，被捕获
   的变量需要改分配到 closure。
5. **常量折叠 / 未使用变量告警**：未实现。
6. **类型约束的静态检查**：约束在**运行期**由 `biu_var_def` 用 `biu_obj_is_type` 判定；
   编译期不做静态类型推导（`Int` 之类的约束表达式本身仍按普通表达式求值）。

---

## 8. 示例与测试基准

示例程序（`grammar_test/exp/`）：

```
demo_let.biu      let a: Any = 1 / let b: Int / let c: Any = True  （三种写法：约束 + 初始化 /
                                                                   仅约束 / 约束 + 初始化）
demo_const.biu    const k: Int = 42                              （const 必须初始化）
```

> 类型约束**必写**（§1）：上面每个示例都带 `:`，`let a = 1` 这种写法已不合法。

测试：

| 文件 | 覆盖 |
|---|---|
| `test/var_test.cpp`（`[var]`） | 文法四种组合 / `const` 两组合 / 畸形语句（**含缺类型约束 `let x` / `let x = 5` / `const k = 5` → 解析失败**）/ 类型里的 `:` 边界；同块重名；模块级与 `import` 绑定的双向重名（两种源码顺序）；非导出（`_p` / `_k`）变量照样分配、且不进 `publics`；`$IR/var_def` 的 `subId` 与载荷子节点存在性组合（**`var_type` 恒在**）；运行期 `biu_var_def` / `biu_frame_var_value` 三槽、const tag、类型约束（含 `None` 约束）、非法入参 |
| `test/exp_lowering_test.cpp`（`[var]` 6 用例） | MLIR 结构：模块级走 `biu_scope_var_def`、模块 init 入口 `biu_scope_reserve` 的槽位数与调用顺序、帧容量 = `peak + 0`、**类型实参来自源码约束表达式（求值栈读回）**、`const` 的 `isConst` 立即量、临时槽弹出顺序；**模块 closure 槽序**（`let a: Any` / `import builtin` / `let b: Any` → 0/1/2）；JIT 真实执行：**`init` 返回后 `biu_get` 仍取回值**、非导出变量同样可取、`const` 拒绝覆盖；示例程序跑通 |
| `test/scope_test.cpp`（`[Scope]`） | 块作用域栈 push / pop、内层遮蔽外层、外层不可见内层、同块重名拒绝 / 不同块同名允许；与 closure / builtin 兜底的查找顺序；`closureVarIndexOf` 只查 closure 层 |
| `test/ops_test.cpp`（`[ops]`） | `biu_scope_var_def`：三槽内容、约束**真的执行**（`Int` 约束 + `True` 值 → 置错）、`NULL` 类型槽 = `builtin.None`（不是 Any）、同名重复拒绝、非法入参、GC 后仍可达；与 `biu_scope_define` 的不对称（后者填 Any 且不检查） |
| `test/builtin_test.cpp`（`[builtin]`） | 16 个导出变量的 var_desc 恒 3 槽、类型约束槽 = `builtin.Any` 对象（不是 NULL） |
| `test/layout_test.cpp`（`[layout]`） | `biu_var_create` 恒 3 槽、槽位清零 |
| `test/compile_test.cpp`（`[Compile]`） | `transforms` 表注册两条变量定义规则及其阶段组合 |
