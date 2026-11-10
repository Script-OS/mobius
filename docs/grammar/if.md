# 条件控制语句 `if` / `elif` / `else`

**规则键**：`builtin/ifStmt`、`builtin/elifStmt`、`builtin/elseStmt`（`StmtRule`，注册在 `commonBlock`）
**实现**：`src/biuc/control.hpp`（文法 / 三阶段回调 / `$IR` 组装）、`src/biuc/mlir_gen.hpp`（`irGenerateIf`）
**相关**：[compile.md](../compile.md) §5.3（block-category 分组）、[parser.md](parser.md) §5（`StmtRule`）

---

## 1. 文法

```
macro stmt ifStmt   commonBlock Keyword("if")   + commonExp
macro stmt elifStmt commonBlock Keyword("elif") + commonExp
macro stmt elseStmt commonBlock Keyword("else")
```

三条规则的 `subBlock` 都是 **`commonBlock` 自身**（自递归）：`rootNode` 之后按语句规则的通例
要求 `:` + 行尾，随后以 `level + 1` 解析缩进子块（[parser.md](parser.md) §5）。因此

```
if cond:
    <commonBlock 语句…>
elif cond2:
    <commonBlock 语句…>
else:
    <commonBlock 语句…>
```

- 语句体里可以出现任何 `commonBlock` 语句：`let` / `const` / 赋值 / 表达式语句 / **嵌套 `if` 链**。
- `if` / `elif` / `else` 三词进关键字词表（与 `let` / `pass` 同处理），不能再用作标识符。

### 1.1 条件表达式：`commonExp` 去掉 `Range`

条件用的是**派生**表达式 `condExp = makeCondExp(commonExp)`：复制 `commonExp` 的 `rule` /
`wordMap` / `wordTypes` / `opTable`，再从每层里移除「二元 `:`」项（即层 13 的 `Range`）。

**原因**：`:` 在 `commonExp` 里既是层 13 的二元 `Range` 运算符，又是语句块的引入符
（`StmtRule::parse` 在 `rootNode` 之后要求 `: EOL`）。若条件用完整的 `commonExp`，
`if cond:` 会把 `cond` 之后那个 `:` 当成 `Range` 并索要右操作数，行尾 EOL 使整条表达式
失败 —— `if` 语句根本无法成立。

**代价与写法**：条件里**不能裸写 Range**（`if a:b:` 不成立，那个 `:` 归语句块）。需要 Range
时加括号——层 0 的 `( … )` 走的是完整 `commonExp`：

```
if (a:b):          # ✓ 括号内是完整表达式，Range 可用
    pass
```

**演进方向（未做）**：让表达式引擎在「运算符右侧无法解析出操作数」时回退（把 `:` 归还原处），
即可取消本限制；本轮不改表达式引擎（[roadmap.md](../roadmap.md)）。

---

## 2. 分组属性与 `$IR` 形态

### 2.1 四个分组属性（[compile.md](../compile.md) §5.3）

| 语句 | `category` | `head` | `next` | `tail` |
|---|---|---|---|---|
| `ifStmt` | 2 | **true** | **false** | false |
| `elifStmt` | 2 | **false** | true | false |
| `elseStmt` | 2 | **false** | true | **true** |

BlockCategory 阶段把连续的同号分组语句打包成一个分组 block（`rule` 仍是
`builtin/commonBlock`、`subId` = 分组编号 2）。三旗标的实际作用：

- `head = false`（`elif` / `else`）→ 不能作分组第一条：前面没有 `if` 时报
  「第一条语句不允许作为开头（head = false）」——这正是「`elif` / `else` 无处可依」的诊断。
- `next = false`（`if`）→ 不能并入已有分组：**连续两个 `if` 各自成组**（两段独立的 if 链），
  而不是被并进同一组再判成「ifStmt 不允许作为接续语句」。
- `tail = true`（`else`）→ 分组封口：`else` 之后再来 `elif` / `else` 会另起分组，再因
  `head = false` 报错 —— 覆盖「两个 `else`」「`else` 之后又 `elif`」。

### 2.2 AST

```
builtin/ifStmt
├── <rootNode 结果>            -- SeqNode{Keyword(if), condExp}
│   ├── <Word,1> `if`
│   └── builtin/expression-stmt  -- 条件表达式（subId = CommonExpId）
└── builtin/commonBlock        -- 语句体子块（通常 subId = 0）
```

`builtin/elseStmt` 的 `rootNode` 只是一个关键字 token，因此只有「关键字 + 子块」两个子节点。

### 2.3 `$IR`（分两跳）

**第一跳**（控制语句自身的 SyntaxConvert，注册在最后 → **最先**应用）：

```
builtin/ifStmt   → $IR/if_branch { $IR/if_cond{ <条件> }, $IR/if_body{ <子块语句…> } }
builtin/elifStmt → 同上
builtin/elseStmt → $IR/if_branch { $IR/if_body{ <子块语句…> } }        （无条件）
```

子块包装层被**展平**：`$IR/if_body` 直接承载子块原有语句（保持原规则名与顺序），它们各自
在**后续** SyntaxConvert 轮次降级（`let` → `$IR/var_def`、赋值 → `$IR/assign`、表达式语句 →
`$IR/exp`、嵌套 `if` 链 → 内层 `$IR/if`）。

**第二跳**（`builtin/commonBlock` 规则，`subId != 0` 的分组 block）：

```
builtin/commonBlock(subId=2) { $IR/if_branch… }  →  $IR/if { $IR/if_branch… }
```

组装时校验：至少 1 个分支、每个子节点都是 `$IR/if_branch`、`else` 分支只能是最后一个；
违例抛「分组 block（category = N）只能承载控制流分支语句」/「else 分支必须是 if 链的最后一个分支」。

---

## 3. 合法性

| 写法 | 结果 |
|---|---|
| `if` → `elif`* → `else`? | ✓ 一条 if 链（一个分组 block → 一个 `$IR/if`） |
| `if` → `if` | ✓ 两条独立的 if 链（`next = false` → 各自成组） |
| `elif` / `else` 打头 | ✗ 编译错误「第一条语句不允许作为开头（head = false）」 |
| `if … else … else` | ✗ 同上（第二个 `else` 另起分组却是 `head = false`） |
| `if … else … elif` | ✗ 同上（`tail = true` 让 `elif` 另起分组） |

错误位置取违规语句的源码位置，消息里带规则名（`builtin/elifStmt` 等）。

---

## 4. 代码生成（`irGenerateIf`）

**语句级 CFG（`cf.cond_br`）**（三分支为例；`cond_br` 的第一个目标 = 条件为真）：

```
^cur  : %c0 = biu_bool_test(ctx, <cond0>)
        cf.cond_br %c0, ^then0, ^else0
^then0: <body0> ; cf.br ^join
^else0: %c1 = biu_bool_test(ctx, <cond1>)       ; 条件只在**需要时**求值
        cf.cond_br %c1, ^then1, ^else1
^then1: <body1> ; cf.br ^join
^else1: <body2> ; cf.br ^join
^join :
```

- **为什么不用 `scf.if`**：`scf.if` 的 region 必须是**单块**，而循环体的 `break` /
  `continue` 要求在「循环内部的 if 分支体内」跳到循环之外的块。语句级控制流统一走 CFG 后，
  区域嵌套不再限制跳转（[loop.md](loop.md) §4.1）。
- **命中即跳出**：命中一支后其余分支的块不可达——即「执行完 block 内容后跳出当前 `ifStmt`
  所在的 sub-block」。
- **条件求值**：降到求值栈槽 0 → `biu_bool_test(ctx, value)` 得 `i1` → **立即弹槽**
  （与 `$IR/exp` 同纪律），再进入分支体。
- **终结符**：分支体生成完若当前块未终结，补 `cf.br ^join`；函数收尾统一处理残留块
  （剪不可达块 + `llvm.unreachable` 兜底，见 [loop.md](loop.md) §4.4）。
- **插入点**：一律显式 `setInsertionPointToEnd`（链在多个块间切换，不依赖保存点）；
  续接目标取 `state.block`——嵌套控制流的汇合块可能已经不是分支块本身。

### 4.1 帧容量与作用域

- 分支体内的变量是**函数局部变量**：进入分支体时 `moduleScope = false` → `biu_var_def`
  写本函数栈帧，并压入一层控制流级块作用域；退出时弹出 → 体内名字**体外部不可见**
  （体外引用 → 编译期「未定义的标识符」，[var.md](var.md) §2）。
- 帧容量规划随之**递归**（[exp.md](exp.md) §9.8）：峰值取 `max over 分支( max(条件峰值, 体峰值) )`，
  变量槽数按分支体**求和**（各分支的槽不共享）；文件根 `let` / `const` 仍落模块 closure、不占帧槽。
- 分支体内 `import` 仍被既有语义检查拒绝（「import 语句必须在文件根 block 下」）。

---

## 5. 运行期语义

- 条件结果**恰为** `builtin.Bool.True` → 进入该支；恰为 `.False` → 跳过。
- **其它任何值 → 运行时报错**（`ctx->error` 置错）且**不进入任何分支**。判据由
  [ops.h](../runtime/runtime.md) 的 `biu_bool_test` 提供：严格真值化，非 `Bool` 元素一律置错并给 `false`。
- 不新增运行期原语：条件真值化沿用既有的 `biu_bool_test`（`libbiu_rt.so` 的导出符号未因 `if` 变化）。

---

## 6. 非目标

- `for` / `while` / `break` / `continue` 属 [loop.md](loop.md)（已实现，与本节共用 CFG 机制）；
  控制语句作为**表达式**（`x = if c: 1 else: 2`）。
- 条件里的**裸 Range**（`if a:b:`）——需要时加括号；不改表达式引擎的运算符回退。
- 分支体内的闭包捕获（`needsClosure` 仍恒 false，体内变量只落本帧）。
- `$IR/if` 带结果值（表达式化的 if）。

---

## 7. 用例与示例

| 位置 | 覆盖 |
|---|---|
| `test/control_test.cpp`（`[control]`） | 解析形状 / 分组 / 五类非法写法 / `$IR` 形状 / 体内与嵌套降级 / `irMakeIfFromGroup` 结构校验 / 关键字与属性注册 / `if (a:b):` 与裸 Range 的取舍 |
| `test/block_category_test.cpp`（`[BlockCategory]`） | `next` 准入（`NextStartsNewGroup`）、`head` / `tail` / `tailable` 违例 |
| `test/compile_test.cpp`（`[Compile]`） | 三条规则各注册一条 `TransformRule`（语义检查 + 语法转换，无 block-category / 变量名注册 / 变量分析） |
| `test/exp_lowering_test.cpp`（`[ExpLowering][if]`） | CFG 形状（`cf.cond_br` 层数）、真/假分支、非 Bool 运行时报错、elif 选择、嵌套 if、体内 `let` 的可见性与帧容量、示例 |
| `grammar_test/control/demo_if.biu`（包 `control_demo`） | `let x: Any = 0` / `if True:` / `x = 1` / `elif False:` / `x = 2` / `else:` / `x = 3`（JIT 后 `x == 1`） |
