# interface 定义语句

> 状态：**已实现**（文法 / 语义检查 / `$IR` / 代码生成 / 运行期原语 / JIT 全链路）。
> 实现：`src/biuc/interface.hpp`（文法与三阶段回调）、`src/biuc/mlir_gen.hpp`
> （`irGenerateInterface`）、`src/biu_rt/ops.c` §15（`biu_interface_new`）；
> 测试：`test/interface_test.cpp`（`[interface]`）。

`interface` 在**当前词法上下文中定义一个接口类型**：运行期创建一个类型对象，并把它绑定
成一个 **`const`** 变量。它同时引入一个**专用 block 类别** —— 正文块里**只能**写接口成员。

---

## 1. 文法与专用 block

### 1.1 产生式

三条内置**块 / 语句**条目（与 [macro.md](macro.md) §2 的 macro 表示法同形，`RuleKey`
第二段 == 产生式名）：

```
macro block interfaceBlock
macro stmt iVar None (Keyword("let") | Keyword("const")) + Identifier()
                    + Symbol(":") + commonExp
macro block interfaceBlock + iVar
macro stmt iFunc None Keyword("def") + Identifier() + argList + Symbol("->") + commonExp
macro block interfaceBlock + iFunc

macro stmt interfaceStmt interfaceBlock Keyword("interface") + Identifier()
```

`interfaceStmt` 的根节点是 `Keyword("interface") + Identifier()` 的**序列组合**
（`+` 即 `MacroExpId::Seq`，见 [macro.md](macro.md) §2）→ 解析成 `SeqNode` 的两个元素：
关键字 token `interface` 与标识符 token。第三栏 `interfaceBlock` 是**缩进子块**，故语句
形态为

```
interface I:
    const name: Any
    let count: Int
    def greet(who: Any) -> Bool
```

（`:` + 行尾 EOL + 缩进块；与 `def` / `enum` / `if` 的子块语法一致，见 `StmtRule::parse`。）

### 1.2 两类接口成员

| 成员 | 产生式 | 语义 |
|---|---|---|
| **属性** `iVar` | `(let \| const) 名 : 类型约束` | 成员名 + 类型约束 + **可读写性**（`let` 可写 / `const` 只读） |
| **方法** `iFunc` | `def 名 (参数列表) -> 返回约束` | 成员名 + 参数 + 返回约束 |

`iFunc` 的参数表**与 `defStmt` 共用同一份文法**（[def.md](def.md) §1）：直接复用 `def.hpp`
的 `defArgItemNode` / `defListPayload` / `defMakeList` 三件装配器，因此「参数名 + `:` 约束
（**必写**）」这段规则完全一致，允许空表 `()`，**不接受尾逗号**（`def m(a: Int,)` 解析失败）。

与 `defStmt` 有**三处刻意的差别**（尾逗号两边都拒绝，不构成差别）：

* **没有类型特化参数** —— 产生式里没有 `typeArgList`，`def m{T: Any}() -> Any` 在解析期
  即失败（名字之后必须是 `(`）；
* **参数不接受默认值** —— 参数表以 `allowDefault = false` 装配，`argItem` 只有「名字 +
  `:` 约束」两个子节点，`def m(a: Int = 1) -> Any` 在解析期即 `block parse failed.`
  （§3.6）；
* **没有函数体** —— `iFunc` 的第二栏是 `None`，故

```
interface I:
    def m() -> Any:      # ✗ 接口方法没有函数体 → block parse failed.
        pass
```

属性成员的约束里当然仍可写 `FuncType`（`let f: {Int -> Bool}`），只是它以 `let` 起首，
走的是 `iVar`。

参数**不接受默认值**（§3.6）—— 这不是语义检查，而是文法层：参数表以 `allowDefault = false`
装配，写了 `= 值` 就 `block parse failed.`。理由：接口方法没有实现，默认值无处存放。

### 1.3 `interfaceBlock`：第三个内置 block

`commonBlock` 是文件级 / 函数体级的通用块；`enumBlock` 是第二个；`interfaceBlock` 是
本项目的**第三个**内置 block（`CompileContext` 构造时随 `initInterfaceStmt` 的返回值
注册进 `blocks`）。差别只在语句集：

| block | 语句集 |
|---|---|
| `builtin/commonBlock` | `expression-stmt`（`commonExp`）+ 全部语句规则 |
| `builtin/enumBlock` | **只有** `builtin/enumItem` |
| `builtin/interfaceBlock` | **只有** `builtin/iVar` 与 `builtin/iFunc` |

`interfaceBlock` **不配置**默认的 expression 规则 —— 这是「interface 的 block 中仅能定义
接口成员」的**全部实现**：`BlockRule::parse` 逐句按 `subRules` **逆序**尝试，非成员一律
`block parse failed.`，因此下面这些都**解析失败**（不需要任何额外的校验代码）：

```
interface I:
    let a: Int = 1     # ✗ 带初始化的是变量定义语句，不是 iVar
interface I:
    1 + 2              # ✗
interface I:
    if True:           # ✗
        pass
interface I:
    def m() -> Any:    # ✗ 接口方法没有函数体（iFunc 无子块）
        pass
interface I:
    enum E:            # ✗
        A
```

（块内 `def` 本身是**合法**的 —— 那就是 `iFunc`；只有给它加缩进体才失败。）

由此得到一个直接后果：**源码层写不出「空 interface 体」** —— `:` 之后必须至少有一个
成员（缩进块里至少要有一条语句，而唯一可用的是 `iVar` / `iFunc`）。运行期原语本身容忍
0 成员（见 §5），但语言层不提供该写法。

### 1.4 分组属性

```cpp
interfaceStmt->attr = StmtAttr{ /*category=*/1, /*head=*/true, /*next=*/true,
                                /*tail=*/true, /*tailable=*/true };
```

* `category = 1` —— 与 `defStmt` / `enumStmt` **同组号**；
* `tail = true` —— 命中它的分组**立即收尾**，故 `category 1` 的分组恒为**单条**语句：
  两条 `interface` 各自成组，`interface` 与相邻 `def` / `enum` 也**不会**被并进同一组；
* 分组出口因此按**唯一子节点的规则**分派（`compile.hpp` 的 `builtin/commonBlock`
  `SyntaxConvert`）：`$IR/def` → `irMakeDefFromGroup`、`$IR/enum` →
  `irMakeEnumFromGroup`、`$IR/interface` → `irMakeInterfaceFromGroup`（见 §2.3）。

`iVar` / `iFunc` 自身 `category = 0`（不参与分组），且**无子块**（第二栏 `None`：行尾即
结束）。

### 1.5 关键字

`interface` 在装配时被插入保留关键字表 → 不再可能是标识符：

```
let interface: Any = 1   # ✗ 解析失败（`interface` 是关键字）
let interfaces: Any = 1  # ✓（前缀相同的标识符不受影响）
```

**装配顺序**：`initInterfaceStmt` 在 `CompileContext` 构造中于 `initEnumStmt` **之后**
调用 —— `BlockRule::parse` 逆序匹配，故 `interface` 语句最先被尝试；首 token 是关键字，
与既有语句规则零重叠。`test/grammar_test_util.hpp` 的 `makeStandardBlock` 同步调用
（**装配双点纪律**）。

---

## 2. AST 与 `$IR`

### 2.1 语句 AST

```
builtin/interfaceStmt
├─ [0] SeqNode                            ← Keyword("interface") + Identifier()
│   ├─ token(Word, Keyword, "interface")
│   └─ token(Word, Identifier, "I")
└─ [1] builtin/interfaceBlock             ← 正文子块
    ├─ builtin/iVar
    │   └─ SeqNode{ token(let|const), token(名), token(":"), <类型约束表达式> }
    └─ builtin/iFunc
        └─ SeqNode{ token("def"), token(名), <类型参数组>, <参数列表>,
                    token("->"), <返回约束表达式> }
```

参数列表是 `SeqNode{ '(', 载荷, ')' }`；载荷是 `SeqNode{ 首项, (',' 项)* 重复节点 }`
—— **没有尾逗号节点**，与 [def.md](def.md) §1 的 `argItem` / `plainItems` 完全同一份文法。
（`iFunc` 没有类型参数组，故本节不再有 `{…}` 那一层。）

### 2.2 `$IR`

`SyntaxConvert` 就地转换（**不保留** `interfaceBlock` 包裹节点，与 `$IR/def` / `$IR/enum`
丢掉分组 block 同理）：

```
$IR/interface
├─ $IR/interface_name { token "I" }              ← 名字（裸 token）
├─ $IR/interface_member { subId = 0 }            ← iVar（属性）
│   ├─ $IR/interface_member_name { token "name" }
│   ├─ $IR/interface_member_tag   { subId = 1 }  ← 0 = let（可写）/ 1 = const（只读）
│   └─ $IR/interface_member_type  { <类型约束表达式> }
└─ $IR/interface_member { subId = 1 }            ← iFunc（方法）
    ├─ $IR/interface_member_name { token "greet" }
    ├─ $IR/def_param { subId = 1 } …             ← 值参数（与 $IR/def 同形）
    │   └─ $IR/def_param_type { <约束表达式> }
    └─ $IR/interface_member_ret { <返回约束表达式> }
```

| `$IR` 规则 | 语义 | 约束 |
|---|---|---|
| `$IR/interface` | 一条 interface 定义 | `irGenTable` 里是**生成项**（`irGenerateInterface`） |
| `$IR/interface_name` | 接口名（裸 token） | 载荷，no-op，由 `irGenerateInterface` 读取 |
| `$IR/interface_member` | 单个成员（`subId` 0 = `iVar` / 1 = `iFunc`） | 载荷，no-op |
| `$IR/interface_member_name` | 成员名（裸 token） | 载荷，no-op |
| `$IR/interface_member_tag` | `iVar` 的可读写性（`subId` 0 = `let` / 1 = `const`） | 载荷，no-op；**只有 `iVar` 有** |
| `$IR/interface_member_type` | `iVar` 的类型约束表达式 | 载荷，no-op；**只有 `iVar` 有** |
| `$IR/def_param` | `iFunc` 的一个值参数（`subId` 恒 1） | **与 `$IR/def` 的载荷完全同形**（[def.md](def.md) §2）；载荷，no-op；iFunc **不产生** `subId` 0 |
| `$IR/interface_member_ret` | `iFunc` 的**返回**约束表达式 | 载荷，no-op；恰好 1 个 |

`iFunc` 的参数**只作保真**（诊断 / 后续轮次的输入），代码生成不使用 —— 理由见 §5.2。
它们**不新增** `$IR` 规则：复用 `def.hpp` 的 `defMakeParamNode`（`$IR/def_param` +
`$IR/def_param_type`），读取也用同一套 `irDefParamsOf` / `irDefParamNameOf` / `irDefExprOf`。
因为参数不接受默认值（§3.6），iFunc 侧**不会**产生 `$IR/def_param_default`。

### 2.3 分组出口

`irMakeInterfaceFromGroup`（`interface.hpp`）与 `irMakeEnumFromGroup` /
`irMakeDefFromGroup` 同构：校验分组里**唯一**的 AST 子节点是 `$IR/interface`、展平并清空
`parent`。分组内出现别的规则 → 抛错。

---

## 3. 语义检查与名字登记

### 3.1 结构校验

根 `SeqNode` 恰 2 个裸 token（关键字 `interface` + 标识符），且 `subNodes[1]` 必须是
`builtin/interfaceBlock`，块内每个子节点必须能按 §2.1 的形状取出成员。不符 →
`"interface 语句结构非法"`。

### 3.2 成员名唯一性

同一个 interface 内成员**不得重名** —— `iVar` 与 `iFunc` **共用同一命名空间**（运行期
描述表按名定位，重名无法区分）→ `"接口成员重复：<名>"`。

### 3.3 名字唯一性（在 **SemanticCheck** 阶段）

interface 名与同块**先前**语句声明的名字冲突 → `"变量名在当前词法作用域中已定义：<名>"`，
比对范围：`defStmt` / `enumStmt` / `interfaceStmt` / `letStmt` / `constStmt`。

必须放在本阶段的理由与 `def` / `enum` 相同：`BlockCategory` 分组发生在 `VarRegister`
**之前**，分组之后每条 `def` / `enum` / `interface` 各自成组，兄弟扫描已看不到相邻语句。

### 3.4 `const` 登记（VarRegister）

interface 名是一个 **`const` 变量**（与 `def` 的函数名、`enum` 的枚举名同款）：

* **只**在模块根（承载 block 是 `builtin/commonBlock` 且其父是 `builtin/moduleRoot`）时
  写入 `ImportState::rootScope`（`isConst = true`），使**后续**语句（`let` / `const` /
  `import` / `def` / `enum` / `interface`）能看到它；
* 嵌套 block 只落栈帧，与模块 closure 不同域。

赋值的拒写在既有通路里（[assign.md](assign.md) §3.1）：`I = 1` → 生成期
`"不能给 const 变量赋值：I"`。

### 3.5 运行期三种落点

与 `let` / `const` / `def` / `enum` **完全一致**（[var.md](var.md) §2、[def.md](def.md) §3）：

| 位置 | 落点 | 生成的原语 |
|---|---|---|
| 模块根（`$IR/func` `subId = 0` 的顶层） | 模块 closure | `biu_scope_var_def(...)`，`isConst = true` |
| 被内层函数捕获 | 本函数 closure | `biu_closure_var_def(...)`，`isConst = true` |
| 其它（如 `if` 分支体、`def` 体内） | 本函数栈帧 | `biu_var_def(...)`，`isConst = true` |

### 3.6 参数默认值：**文法层**拒绝

接口方法的参数**不接受默认值**，且拒绝点不在语义检查，而在**文法层**：

`initInterfaceStmt` 装配参数表时传 `allowDefault = false`（`defMakeList(condExp, "(", ")",
false)`），于是 `argItem` 只有**两个子节点**「名字 + `:` 约束组」，没有默认值组。
`def m(a: Int = 1) -> Any` 因此连成员都解析不出来，直接 `block parse failed.`。

这样处理而不是写语义检查，理由有两条：

* 接口方法**没有实现**，默认值无处存放（也不进描述表）—— 这是**结构性**的不可表达，
  用文法表达比用校验代码更贴近事实，也与 `interfaceBlock` / `enumBlock` 的既有风格一致
  （能用 `BlockRule::parse` 表达的一律不写校验代码）；
* 顺带让 `interfaceSemanticCheck` 不需要任何默认值相关的分支，也就没有死代码。

`def.hpp` 的三个装配器为此多了一个**默认 `true`** 的 `allowDefault` 形参：`defStmt` 两处
调用一字不改（仍支持 `= 默认值` 与默认值 thunk），只有接口侧传 `false` —— 「参数名 + `:`
约束」这段文法仍然只有一份，不会在两处漂移。`defItemOf` 同步支持 2 / 3 个子节点：
2 子节点形态下 `DefItem::defaultExpr` 恒为 `nullptr`。

### 3.7 尾逗号：**文法层**拒绝（与 `defStmt` 一致）

参数列表**不接受尾逗号**：`def m(a: Int,) -> Any`、`def m(a: Int, b: Any,) -> Any` 在解析期
即 `block parse failed.`。这条**不是** interface 独有的收紧 —— `defStmt` 的 `argList` 与
`typeArgList` 同样拒绝（`def f(a: Int,)` / `def f{T,}(a: T)` 都失败），因为尾逗号根本不在
`defListPayload` 里：载荷是 `SeqNode{ 首项, (',' 项)* }`，只有两个节点。

这正好是 [def.md](def.md) §1 形式文法 `(argItem + (Symbol(",") + argItem)(0, inf))(0, 1)` 的
形态 —— 早先的实现多挂了一个 `','?` 节点，与自己的文档不一致；本次改动是让实现回到文档。

> **不受影响**：`commonExp` 的列表（FuncCall / FuncType / TypeSpec / Index / namedValue）由
> `exp.hpp` 的 `plainItems` 装配，**是另一套规则**，尾逗号继续合法（`f(a, b,)`、
> `{a, -> b}`、`a[1, 2,]`，见 [exp.md](exp.md) §6）。

---

## 4. 代码生成

### 4.1 `irGenerateInterface`

求值栈规划（`irInterfacePeak` = `3 + max(成员约束表达式的峰值)`；空接口为 2）：

```
槽 0   接口名       biu_bytes_new("Named")
槽 1   描述表       biu_tuple_new(2 × 成员数)     ← 空接口同样建 0 长度元组，不传 NULL
槽 2   成员名       biu_bytes_new(名) → 立即 biu_tuple_set(desc, 2i, …)
                    （biu_frame_push 是**无条件覆写**，故同一槽反复使用是安全的）
槽 3…  成员约束     iVar 的类型 / iFunc 的**返回**类型，各自从槽 3 起求值
                    → 读回 → biu_tuple_set(desc, 2i + 1, …)
接口对象            biu_interface_new(ctx, 槽0, 槽1, constMask)
const 绑定          三落点之一（§3.5），isConst = true
弹栈                irPopRange(state, 0, 2)
```

`constMask` 的**第 i 位** = 成员 i 是否只读：`iVar` 的 `const` → 1、`iVar` 的 `let` → 0、
`iFunc` → 恒 1（方法不是可写成员）。它由 `$IR/interface_member_tag` 的 `subId` 与成员种类
在生成期拼出，作为**立即量**传给原语（与 `biu_frame_push(ctx, frame, i64 slot, ptr)` 同款
形态）。

### 4.2 模块作用域预扫描

`irBindModuleScope` 在生成前按源码顺序为模块 closure 规划槽号，`$IR/interface` 与
`$IR/def` / `$IR/enum` 一样把名字以 `isConst = true` 登记进去。漏登记会在生成期报
`"模块级 interface 名「…」未在预扫描（irBindModuleScope）中登记"`。

嵌套 `interface` 的帧槽由 `irDirectVarDefCountOfBlock` 统计（未被捕获时占 1 个槽），
否则 `biu_var_def` 会因槽越界置错。

### 4.3 `irGenTable`

表项 **47**（原 39）：新增 `$IR/interface`（→ `irGenerateInterface`）及其 7 个载荷规则
`interface_name` / `interface_member` / `interface_member_name` / `interface_member_tag` /
`interface_member_type` / `interface_member_arg` / `interface_member_ret`（后 7 者 no-op）。

---

## 5. 运行期语义

### 5.1 `biu_interface_new`（`ops.h` §15，唯一新增原语）

```c
biu_ptr biu_interface_new(runtime_ctx *ctx, biu_ptr name, biu_ptr desc, int64_t constMask);
```

* `name`：非空 `biu_bytes`（接口名）；
* `desc`：长度**偶数**的 `biu_tuple` —— 偶数槽 = 非空 `biu_bytes` 成员名、奇数槽 = 成员
  类型约束（**可为 `NULL`** = `builtin.None` 严格约束）；
* `constMask`：第 i 位 = 成员 i 是否只读（`1` → `FIELD_TAG_CONST` / `0` → `FIELD_TAG_COMMON`）；
* 返回接口对象；入参非法 / `builtin` 锚点缺失（`Interface`）/ OOM → 置错 + `NULL`
  （错误纪律同 §8–§14：**只置不清**）。

**为什么 `constMask` 是整数而不是让生成代码直接写 tagged 字段**：`biu_field` 是
「tag | ptr」的裸字（[layout.md](../runtime/layout.md)），生成的 `$IR` 无法构造它；把 tag
决策留在运行期后，生成代码只传普通指针 + 一个立即量，构造出的对象与 `builtin.c` 的
`mkInterface` / `mkIfaceDesc` **逐字段一致**。

### 5.2 对象形状：与 `builtin` 的接口对象完全同构

| 槽 | 值 |
|---|---|
| `type` | `builtin.Interface` |
| `extendType` | `BIU_INTERFACE_EXTEND_TYPE`（7） |
| `body[BIU_INTERFACE_NAME_FIELD]`（0） | `biu_bytes` 名 |
| `body[BIU_INTERFACE_DESC_FIELD]`（1） | `biu_tuple` 描述表（长度 2n） |

描述表每组成员：

| 槽 | 值 |
|---|---|
| `value[2i]` | `biu_bytes` 成员名 |
| `value[2i + 1]` | `biu_field(ptr = 类型约束, tag = 可读写性)` |

这与 `builtin.c` 的 `mkInterface` / `mkIfaceDesc` 逐字段一致（见
[type_sys.md](../type_sys.md) §12），因此 `biu_obj_interface_check`、
`biu_fill_composite`（保留 tag）**零改动**即可工作。构造期的 pin/unpin 纪律同
`biu_enum_new`：接口对象先建并 pin（描述表在构造期间必须存活），描述表建好后 pin，
写完 `body[1]` 后逆序 unpin（返回后由调用方写入变量槽 / 帧 / closure 保活）。

**方法成员只存返回约束**：运行期描述表**没有签名槽**，duck-typing 以「成员名 + 一个约束」
逐名比对，故 `iFunc` 的约束槽 = `-> commonExp` 的**返回**类型，`constMask` 恒给 1 ——
与 `builtin` 既有的接口（如 `Iterable` / `Iterator`，见 [iter.md](iter.md)）约定一致。

> **备选方案（本轮不做）**：用 `biu_func_type_new` 把「参数类型表 + 返回类型」构成函数
> 描述对象作为成员约束，从而按**签名**而非仅返回类型校验。不做原因：会偏离 `builtin`
> 既有接口的约定，并改变 duck-typing 的命中结果 —— 属语义变更，需单独评估。

### 5.3 duck-typing 判定（既有规则，零改动）

`biu_obj_interface_check`（`type_sys.c`，§16.1 步骤 5）：

1. `desc == NULL`（空接口）→ **真**；
2. 实例 `type == NULL` → **真**（`NULL` 是所有类型的扩展）；
3. 否则经实例所属 class 的成员索引表（`BIU_CLASS_MEMBER_INDEX_FIELD`）**逐名**定位成员；
   成员缺失 / 索引越界 → **假**；
4. 成员的约束槽为 `NULL`（= `builtin.None`）→ 仅当实例成员值同为 `NULL` 时满足；
5. 否则 `biu_obj_is_type(成员值, 约束)`。

`biu_slot_ptr` 会掩掉 tag，故**可读写性 tag 不参与** duck-typing 判定 —— 它目前的用途是
内省与后续轮次的写检查（§6）。

`interface` 对象与 `builtin.Interface` 的关系是**实例 ↔ 元类型**（同 `enum` 与
`builtin.Enum`）：`biu_type_is_type(I, builtin.Interface)` 命中步骤 5b 恒为真。

### 5.4 内省

接口名可经 `body[0]` 读到；描述表是 `biu_tuple`，逐成员按 `value[2i]` 名字与
`value[2i + 1]` 的 constraint 内省。

---

## 6. 非目标

> 注：`interface` **可以被装饰器装饰**（`@dec` + `interface …`），装饰结果仍以接口名绑为
> const 变量、对象形状不变（`extendType` 仍是 `BIU_INTERFACE_EXTEND_TYPE`）。
> 详见 [decorator.md](decorator.md)。

* **接口继承 / 接口之间的 `is` 关系**：沿用既有 `biu_type_is_type` / `biu_obj_is_type`
  规则，不新增判定通路。
* **按签名校验方法成员**：描述表只存返回约束（§5.2 的备选方案留待单独评估）—— `iFunc`
  的参数**只保留在 `$IR`**，不参与判定。
* **接口成员的写检查**：可读写性 tag 已写入描述表，但运行期尚无「按接口 tag 拒绝写」的
  通路。
* **源码层空 interface 体**（§1.3）。
* 接口的默认实现 / 方法体（`iFunc` 无子块）、参数默认值（§3.6 **文法层**拒绝）、
  接口到具体 class 的实例化（`biu_new`）。
* `publics` 导出规则（与 `def` / `enum` 一致，interface 名**不**导出）。
* 任何类型判定规则的增删改：`biu_obj_interface_check` / `biu_fill_composite` /
  `biu_vtable_*` / `biu_func_type_new` 均**不改**。

---

## 7. 测试索引

`test/interface_test.cpp`（标签 `[interface]`）：

| 用例 | 覆盖 |
|---|---|
| `Interface.ParseShapes` | 只含属性 / 只含方法 / 混合；`let` 与 `const`；`def m()` / `def m(a: Int)` / 多参数 / 返回 FuncType；**`def m{T: Any}()`、`def m{}()`、`def m(a: Int,)`（尾逗号）解析失败**；`let f: {Int -> Bool}`；嵌套在 `def` 体内；缺子块失败 |
| `Interface.BlockRejectsNonMembers` | `pass` / 表达式 / `if` / `enum` / 带初始化的 `let` / **带函数体的 `def`** 在 interfaceBlock 里一律 `block parse failed.` |
| `Interface.MemberShapesMalformed` | 缺类型约束 / 缺 `()` / 缺 `->` / 缺返回 / 参数缺约束 / 类型参数缺约束 / **参数带默认值（文法层）** 全部失败；合法形态通过 |
| `Interface.KeywordReserved` | `interface` 为保留关键字；`interfaces` / `my_interface` 不受影响 |
| `Interface.Attributes` | 五个分组属性 = `{1,true,true,true,true}`；`iVar` / `iFunc` `category = 0` 且无子块；`interfaceBlock` 只含这两条规则 |
| `Interface.StmtInfo` | `interfaceInfoOf` 的名字 / 成员序 / 种类 / 可读写性 / 返回约束 / `typeArgs` 与 `params` 的名字与约束（无默认值） |
| `Interface.SemanticErrors` | 成员重名（`iVar`↔`iVar`、`iVar`↔`iFunc`、`iFunc`↔`iFunc`）；与同块 `let` / `def` / `enum` / `interface` 重名；不同名合法 |
| `Interface.IrShapes` | `$IR/interface` + `interface_name` + N × `interface_member`；`subId` 0/1；`tag` / `type` / `ret` 的分布；参数是 `$IR/def_param`（subId 0/1），**无** `interface_member_arg`；空参数表不伪造节点 |
| `Interface.Grouping` | 两条 interface 各自成组、展平为单个 `$IR/interface`；与相邻 `let` 的次序保持 |
| `Interface.MlirStructure` | `biu_interface_new` 1 次；`biu_tuple_set` = 2n 次；模块级走 `biu_scope_var_def`；嵌套走 `biu_var_def` |
| `Interface.ConstWriteRejected` | 模块级 / `def` 体内对接口变量赋值 → 生成期 `不能给 const 变量赋值` |
| `Interface.JitObjectShape` | 对象形状（`type` / `extendType` / `size` / `body[0]` / `body[1]`）、成员名、三者的可读写性 tag、约束槽、`builtin.Interface` 的实例关系、变量为 `const` 且类型约束为 `Any` |
| `Interface.JitModuleLevel` | 模块级接口在 `init` 返回后仍可读；多接口互不干扰 |
| `Interface.RuntimeDuckTyping` | 齐全且匹配 → 真；缺成员 → 假；类型不符 → 假；空接口 → 真；`Any` 约束 → 真；`constMask` 位映射到 tag |
| `Interface.RuntimeRejectsBadDesc` | 奇数长度描述表 / 空成员名 / 空接口名 / 非元组 → `NULL` + 置错；0 成员合法 |
| `Interface.JitNestedInDef` | `def` 体内的 `interface` 落栈帧，函数返回该接口对象（无槽越界） |

相关标签：`[BlockCategory]` 的 `BlockCategory.InterfaceOwnGroup`（分组行为）、
`[Compile]` 的 `transforms` 计数（27）与 `interfaceStmt` 三阶段回调分类、
`[ExpLowering]` 的示例结构断言。
