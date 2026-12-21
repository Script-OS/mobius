# 循环 / 块区域控制语句（while / for / block / label / break / continue）

> 状态：**已实现**（六条文法规则、`tailable` 属性、`$IR` 两跳、语句级 CFG 代码生成、
> 运行期语义与 JIT 用例）。相关：[if.md](if.md)（条件控制语句，同一套 CFG 机制）、
> [iter.md](iter.md)（`for` 依赖的迭代协议）、[var.md](var.md) §2（帧 vs closure）、
> [../compile.md](../compile.md) §5.3（分组属性与转换）、`src/biuc/loop.hpp`（前端）、
> `src/biuc/mlir_gen.hpp`（`irGenerateLoop` / `irGenerateBreak` / `irGenerateContinue`）。

---

## 1. 文法

```
macro stmt whileStmt    commonBlock Keyword("while") + condExp
macro stmt forStmt      commonBlock Keyword("for") + Identifier() + Keyword("in") + condExp
macro stmt blockStmt    commonBlock Keyword("block")
macro stmt labelStmt    None Symbol("~>") + Identifier()
macro stmt breakStmt    None Keyword("break") + Identifier()(0, 1)
macro stmt continueStmt None Keyword("continue") + Identifier()(0, 1)
```

* 前三条的 `subBlock` 是 **`commonBlock` 自身**（自递归）——语句体是缩进子块，可任意嵌套。
* 后三条没有子块（`subBlock = None`），且 `Identifier()(0, 1)` 表示标签名可选。
* `condExp` = `commonExp` **去掉二元 `Range`（`:`）**，与 `if` 的条件同源
  （`control.hpp` 的 `makeCondExp`）：语句块的 `:` 归语句规则，条件里要写 Range 必须加括号
  （`while (a:b):` 成立，`while a:b:` 不成立，见 [if.md](if.md) §1.1）。
* 新增 6 个保留关键字：`while` / `for` / `in` / `block` / `break` / `continue`。
  **注意**：`block` 此前是普通标识符；`macro block` 的 `block` 因此改为按
  `Keyword("block")` 匹配（[macro.md](macro.md) §2 的词形随之统一）。

### 1.1 分组属性（`StmtAttr`，[../compile.md](../compile.md) §5.3.1）

| 语句 | category | head | next | tail | tailable |
|---|---|---|---|---|---|
| `whileStmt` / `forStmt` / `blockStmt` | 3 | true | true | **true** | true |
| `labelStmt` | 3 | true | **false** | false | **false** |
| `breakStmt` / `continueStmt` | 0 | —（不参与分组） | | | |

`tailable` 是随本轮引入的**第 5 个**分组属性（默认 `true`），语义是「允许作为 sub-block
（= 分组 block）的最后一条语句」。`labelStmt` 取 `false`，于是「只有标签、没有循环/块」
在 BlockCategory 阶段就报错（§3）。

---

## 2. AST 与 `$IR`

### 2.1 解析后的 AST（builtin 规则集）

前三条语句的 AST 形如 `builtin/<rule>`，子节点 = rootNode 结果（`while`/`for` 里含条件
或迭代对象表达式）+ 语句体子块（`builtin/commonBlock`）。名字类语句的结构是：

```
builtin/forStmt      → SeqNode{ 'for', <迭代变量 token>, 'in', <commonExp> } + 子块
builtin/labelStmt    → SeqNode{ '~>' , <标签名 token> }
builtin/breakStmt    → SeqNode{ 'break',    RepeatNode{ <标签名 token> }(0,1) }
builtin/continueStmt → SeqNode{ 'continue', RepeatNode{ <标签名 token> }(0,1) }
```

（`blockStmt` 的 rootNode 是单个关键字 token，没有 AST 子节点——`loopInfoOf` 对它的
`root == nullptr` 放行，其余五条语句必须有 rootNode 结果。）

### 2.2 第一跳：语句 → `$IR/loop_*` 载荷（`builtin/<rule>` 的 SyntaxConvert）

```
builtin/whileStmt    → $IR/loop_while{    $IR/loop_cond{cond},     $IR/loop_body{语句…} }
builtin/forStmt      → $IR/loop_for{      $IR/loop_var{名},
                                          $IR/loop_iterable{exp},  $IR/loop_body{…} }
builtin/blockStmt    → $IR/loop_block{                             $IR/loop_body{…} }
builtin/labelStmt    → $IR/loop_label{名}
builtin/breakStmt    → $IR/break{名?}
builtin/continueStmt → $IR/continue{名?}
```

语句体子块的包装层被**展平**进 `$IR/loop_body`（体语句保持自己的规则名，由后续
SyntaxConvert 轮次各自降级）——与 `$IR/if_body` 同款。

### 2.3 第二跳：分组 block → `$IR/loop`（`builtin/commonBlock` 的 SyntaxConvert）

BlockCategory 阶段把 `[label?, loop]` 打包成一个分组 block（`rule = builtin/commonBlock`、
`subId = 3`）。该规则的 SyntaxConvert 按 `subId` 分派：`2 → irMakeIfFromGroup`、
`3 → irMakeLoopFromGroup`，后者把分组**展平**成：

```
$IR/loop (subId: 1 = while / 2 = for / 3 = block) {
    $IR/loop_label{名}?         ← 可选，恒在首位
    $IR/loop_cond{cond}?        ← while
    $IR/loop_var{名}?           ← for
    $IR/loop_iterable{exp}?     ← for
    $IR/loop_body{语句…}        ← 恒有
}
```

**顺序上的两个关键点**（与 `if` 完全同构）：

1. `loop.hpp` 的六条规则在 `compile.hpp` ctor 里注册在 `initControlStmt` **之后** →
   SyntaxConvert **最先**应用，因此分组组装（`builtin/commonBlock`，注册更早）看到的
   子节点已经是 `$IR/loop_*`；
2. convertNode 是后序递归 → 内层语句先转换，故嵌套循环 / 体语句都被正确降级。

### 2.4 `$IR` 访问器（`loop.hpp`）

| 函数 | 用途 |
|---|---|
| `irLoopKindOf(loop)` | `subId` → `LoopKind::{While, For, Block}` |
| `irLoopPartOf(loop, name)` | 取某个载荷子节点（`loop_label` / `loop_cond` / …） |
| `irLoopCondOf` / `irLoopIterableOf` | 条件 / 迭代对象表达式子树（无则 `nullptr`） |
| `irLoopVarNameOf` / `irLoopLabelNameOf` | 迭代变量名 / 标签名（无则空串） |
| `irLoopBodyOf(loop)` | 语句体（缺失 → 抛 `error`） |
| `irLoopNameOf(node, rule)` | `$IR/break` / `$IR/continue` 的标签名 |

---

## 3. 分组与合法性

分组规则（[../compile.md](../compile.md) §5.3）在 category 3 上的效果：

| 写法 | 结果 |
|---|---|
| `~> L` + `while …` | 一组：`[label, while]` → `$IR/loop{label, cond, body}` |
| `while …` + `while …` | **两组**（循环 `tail = true` 封口） |
| `~> L` + `if …` | 标签独自成组 → `tailable = false` 违例 → **编译错误** |
| `~> L` + `pass` | 同上（`pass` 是 category 0，不并入） |
| `~> L1` + `~> L2` + `while …` | `L1` 独自成组 → 违例（标签 `next = false`，不能并进前一组） |

因此**分组恒为 `[label?, loop]`**——「标签必须应用在某个循环/块区域上」这条规格直接由
属性表达，不需要额外机制。

### 3.1 错误文案

| 情形 | 阶段 | 文案（片段） |
|---|---|---|
| 标签后面没有循环/块 | BlockCategory | `分组 block（category = 3）的第 N 条语句不允许作为结尾出现（tailable = false）：builtin/labelStmt` |
| 两条语句能并组却不合法 | BlockCategory | 见 §5.3.3 的 head / next / tail 三类 |
| 分组里混入非循环语句 | SyntaxConvert | `分组 block（category = 3）只能承载循环/块区域` |
| 结构不完整 | SemanticCheck | `while 语句结构非法`（`for` / `block` / `~>（标签）` / `break` / `continue` 同款） |
| `for` 迭代变量与体内同名定义 | SemanticCheck | `变量名在当前词法作用域中已定义：v` |

---

## 4. 代码生成（语句级 CFG）

### 4.1 为什么用 CFG 而不是 `scf`

`scf.if` / `scf.while` 的 region 必须是**单块**，而 `break` / `continue` 要跳到循环之外
的块、甚至跨越多层区域。因此**语句级**控制流（`if` / `while` / `for` / `block` /
`break` / `continue`）一律生成显式 CFG 块 + `cf.br` / `cf.cond_br`；表达式级短路
（`and` / `or`）也使用显式 CFG——右操作数内部的异常 guard 需要从分支内直接跳到
函数级异常目标（[if.md](if.md) §4 同步改写）。

与运行期模型的配合：本编译器是**栈式**的，中间值都落在运行期帧槽里，跨块传递**不依赖
SSA phi**；块的切换只影响「后续指令写进哪个块」。

### 4.2 三种区域形状

```
while：  <入口>: cf.br ^cond
         ^cond : <条件> → biu_bool_test → cf.cond_br ^body, ^exit
         ^body : <语句体> ; cf.br ^cond
         ^exit :

for：    <入口>: <迭代对象求值> → biu_iter_new → 存隐藏帧槽 H ; cf.br ^cond
         ^cond : biu_iter_done(H) → cf.cond_br ^exit, ^body
         ^body : biu_iter_next(H) → biu_var_def(迭代变量) ; <语句体> ; cf.br ^cond
         ^exit :

block：  <入口>: cf.br ^body
         ^body : <语句体> ; cf.br ^exit        （等价 C 的 do { … } while(0)）
         ^exit :
```

* `continue` 的去处 = `^cond`（while / for）；`block` 区域的 `continue` **非法**。
* `break` 的去处 = `^exit`。
* 循环栈（`IrGenState::loops`，元素为 `IrLoopContext{label, continueTarget, breakTarget,
  isLoop, node}`）在生成区域时入栈、退出时弹栈；`irGenerateFunc` 入口 `clear()`，
  **每函数独立**——这就是「不允许越过函数级词法区域」的实现。

### 4.3 帧与词法作用域

| 位置 | 变量落点 |
|---|---|
| 循环体 / 块区域体 | `moduleScope = false` → 本函数**栈帧**（`biu_var_def`），并压入一层块作用域 |
| 迭代变量（`for`） | 同上：每次迭代用**同一个**函数级槽重写，`bindFrameVar` 记录相对序数 |
| 隐藏迭代器槽（`for`） | `frameVarBase + nextVarSlot++`，**不绑名字**（语言层不可见） |

帧容量由 `mlir_exp.hpp` 递归统计，与生成顺序逐项一致：

* `irExpPeakOfBlock` 增 `$IR/loop`：`max(条件/迭代对象峰值, 体峰值)`；
* `irFrameVarCountOfBlock` 增 `$IR/loop`：`irHiddenVarCountOfLoop(loop)` **+** 体块递归计数，
  其中 `irHiddenVarCountOfLoop` 对 `for` 返回 **2**（隐藏迭代器槽 + 迭代变量槽）、
  `while` / `block` 返回 0。

### 4.4 死代码与终结符

* 语句生成跟着「当前块」走：`break` / `continue` 之后的语句会被放进**新建的死块**
  （AST 结构不跳段，`irDispatch` 每个子语句前调用 `irEnsureOpenBlock`）；
* 函数收尾分两步（`irGenerateFunc` 末尾）：
  1. **剪掉不可达块**（除入口块外 `hasNoPredecessors()` 的块）——`convert-to-llvm` 的 CFG
     转换会跳过不可达块，残留的 `cf.br` 会让 JIT 翻译失败；
  2. 对仍存在的块补 `llvm.unreachable`（典型来源：`while True:` 的退出块虽然条件恒真，
     但仍是 `cond_br` 的分支目标，必须终结）。

---

## 5. 运行期语义

### 5.1 `while`

先求值条件 → `biu_bool_test` **严格真值化**（恰为 `builtin.Bool.True` / `.False`；
其它值置 `ctx->error` 并视为假，即「条件不是 `Bool` 类型时运行时报错」）→ 真则执行体，
执行完回到条件；假则退出。

### 5.2 `for`

```
迭代对象求值 → biu_iter_new（Iterable → iter()；已是 Iterator → 原样）
每轮： done() ? 退出 : next() → 写入迭代变量 → 执行体
```

* `done()` 结果为 `True` 表示**已结束**（[iter.md](iter.md) §2）。
* `iter()` **只调用一次**（在进入循环之前）。
* **迭代变量是局部变量**：逻辑上定义在语句体里，只有语句体内的控制流级词法作用域可见，
  外面访问不到（体外引用 → 代码生成报「未定义的标识符」）。它**不进**模块 closure。

### 5.3 `block`

一次性块区域：体执行一次后正常落到区域之后，行为等价 C 的 `do { … } while(0)`。
`break L` 可提前跳出，`continue` 对它非法。

### 5.4 `~>`（标签）

给紧邻的循环/块区域命名，供 `break L` / `continue L` 指名跳转。标签本身不产生任何
运行期动作（`$IR/loop_label` 是纯载荷节点）。

### 5.5 `break` / `continue`

| 语句 | 目标解析 | 限制 |
|---|---|---|
| `break` | 无名 → 最内层区域；有名 → 由内向外第一个同名区域 | 必须在某个 `while` / `for` / `block` 内；目标必须是**本函数内**的区域 |
| `continue` | 无名 → 最内层**循环**；有名 → 第一个同名**循环** | 必须在某个循环内；目标不能是 `block` 区域（`continue` 对块区域不生效） |

三条编译期错误（位置取该语句）：

| 情形 | 文案片段 |
|---|---|
| 不在任何区域里 | `break 语句必须位于 while / for / block 区域内` |
| 名字不存在 | `break 的目标标签不存在：「L」（只能跳转到本函数内的循环/块区域…）` |
| `continue` 指向 block | `continue 只能用于循环（「L」是 block 区域…）` |

**「内层局部变量的清理」**：语言没有析构 / RAII，栈帧是**函数级**的（`biu_frame_leave`
统一回收），块级局部变量只占帧槽。因此 `break` / `continue` 只是 `cf.br`，运行期
**没有**清理动作；「清理」义务只在编译期——块作用域退栈由生成器在区域返回时完成
（[var.md](var.md) §2、`runtime/layout.md` §2.5）。

---

## 6. 非目标

* `break` / `continue` 携带值；`for … else`；多变量解构（`for k, v in …`）。
* 标签的 `goto` 语义：`~>` 只能贴在 `while` / `for` / `block` 上，不能自由跳转。
* 循环变量捕获进闭包（`needsClosure` 仍恒 false）。
* 块级变量的「作用域结束即释放」（帧是函数级的）。
* `Iterable` → `Iterator` 的跨循环缓存、循环不变量外提等优化。
* 类定义语法与对象实例化（`biu_new`）：自定义迭代器只能由宿主构造
  （**接口本身**的定义语法已实现，见 [interface.md](interface.md)；[iter.md](iter.md) §1.2）。

---

## 7. 用例与示例索引

| 内容 | 位置 |
|---|---|
| 文法规则、属性、分组、`$IR` 形状、非法写法 | `test/loop_test.cpp`（`[loop]`，15 用例） |
| `tailable` 违例、五属性断言 | `test/block_category_test.cpp`（`[BlockCategory]`） |
| MLIR 结构（`cf.cond_br` / 死块剪除）+ JIT 端到端 + 两个示例 | `test/exp_lowering_test.cpp` 的 `[ExpLowering][loop]`（19 用例） |
| 迭代协议三原语与接口对象 | `test/iter_test.cpp`（`[iter]`，9 用例） |
| 规则表分类（语义检查 + SyntaxConvert） | `test/compile_test.cpp` 的 `Compile.TransformTableMacroRules` |

JIT 端到端覆盖：`while` 迭代到条件为假、`break` 提前退出、`continue` 跳过剩余体、
两层循环用命名 `break` 跳出外层、`~> L block:` 一次性执行 + `break L`、`for` 走 mock
迭代器逐元素取到正确序列、`for` 变量在体外引用报错且不进模块 closure、非 `Bool` 的
`while` 条件与非迭代对象的 `for` 对象都置 `ctx->error` 且不进入循环。

**示例程序**（`grammar_test/control/`，包 `control_demo`）：

| 文件 | 内容 |
|---|---|
| `demo_if.biu` | `if` / `elif` / `else`（[if.md](if.md) §7） |
| `demo_while.biu` | `while True:` + `break`（自包含，可 JIT 执行） |
| `demo_block.biu` | `~> L block:` + `break L` + 死代码（自包含，可 JIT 执行） |

`for` 需要宿主注入的迭代器对象（语言还没有类定义语法），因此**没有** `.biu` 示例，
端到端用例只在 `[ExpLowering][loop]` 里以 mock 迭代器完成。
