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
| `$IR/def_param` | `iFunc` 的一个值参数（`subId` 恒 1） | **与 `$IR/def` 的载荷完全同形**（[def.md](def.md) §2）；由 `irGenerateInterface` 读取并求值进方法签名表；iFunc **不产生** `subId` 0 |
| `$IR/interface_member_ret` | `iFunc` 的**返回**约束表达式 | 由 `irGenerateInterface` 读取并写入描述表；恰好 1 个 |

`iFunc` 的参数保留在 `$IR` 中，代码生成时按源码顺序求值参数名、参数约束与“无默认值”，
装入接口对象的方法参数签名表（§5.2）。它们**不新增** `$IR` 规则：复用 `def.hpp` 的
`defMakeParamNode`（`$IR/def_param` + `$IR/def_param_type`），读取也用同一套
`irDefParamsOf` / `irDefParamNameOf` / `irDefExprOf`。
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

求值栈规划（`irInterfacePeak` = `5 + max(成员/参数约束表达式的峰值)`；空接口为 3）：

```
槽 0   接口名       biu_bytes_new("Named")
槽 1   描述表       biu_tuple_new(2 × 成员数)     ← 空接口同样建 0 长度元组，不传 NULL
槽 2   方法签名表   biu_tuple_new(成员数)         ← 属性项 NULL；方法项 = 参数描述表
槽 3   参数表暂存   biu_tuple_new(参数数 × BIU_PARAM_STRIDE)
槽 4   复用名字     biu_bytes_new(成员名 / 参数名) → 立即写入
槽 5…  约束         iVar 的类型 / iFunc 的**返回**类型 / iFunc 各参数约束
                    → 读回 → biu_tuple_set(描述表或参数表, …)
接口对象            biu_interface_new(ctx, 槽0, 槽1, 槽2, constMask)
const 绑定          三落点之一（§3.5），isConst = true
弹栈                irPopRange(state, 0, 3)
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
biu_ptr biu_interface_new(runtime_ctx *ctx, biu_ptr name, biu_ptr desc, biu_ptr sigs,
                          int64_t constMask);
```

* `name`：非空 `biu_bytes`（接口名）；
* `desc`：长度**偶数**的 `biu_tuple` —— 偶数槽 = 非空 `biu_bytes` 成员名、奇数槽 = 成员
  类型约束（**可为 `NULL`** = `builtin.None` 严格约束；方法成员该槽为返回约束）；
* `sigs`：长度等于成员数的 `biu_tuple` —— 属性项 `NULL`，方法项为参数描述表（每参数
  `BIU_PARAM_STRIDE` 槽：名 / 类型约束 / 恒 `NULL` 的默认值槽）；方法签名项必须为元组；
* `constMask`：第 i 位 = 成员 i 是否只读（`1` → `FIELD_TAG_CONST` / `0` → `FIELD_TAG_COMMON`）；
* 返回接口对象；入参非法 / `builtin` 锚点缺失（`Interface`）/ OOM → 置错 + `NULL`
  （错误纪律同 §8–§14：**只置不清**）。

**为什么 `constMask` 是整数而不是让生成代码直接写 tagged 字段**：`biu_field` 是
「tag | ptr」的裸字（[layout.md](../runtime/layout.md)），生成的 `$IR` 无法构造它；把 tag
决策留在运行期后，生成代码只传普通指针 + 一个立即量，构造出的对象与 `builtin.c` 的
`mkInterface` / `mkIfaceDesc` / `mkIfaceNoArgMethodSigs` **逐字段一致**。

### 5.2 对象形状：与 `builtin` 的接口对象完全同构

| 槽 | 值 |
|---|---|
| `type` | `builtin.Interface` |
| `extendType` | `BIU_INTERFACE_EXTEND_TYPE`（7） |
| `body[BIU_INTERFACE_NAME_FIELD]`（0） | `biu_bytes` 名 |
| `body[BIU_INTERFACE_DESC_FIELD]`（1） | `biu_tuple` 描述表（长度 2n） |
| `body[BIU_INTERFACE_METHOD_SIGS_FIELD]`（2，成员名 `__sigs`） | `biu_tuple` 方法参数签名表（长度 n） |

描述表每组成员：

| 槽 | 值 |
|---|---|
| `value[2i]` | `biu_bytes` 成员名 |
| `value[2i + 1]` | `biu_field(ptr = 类型约束, tag = 可读写性)` |

方法成员在描述表中的约束槽仍是**返回约束**。方法参数签名按成员索引对齐存放在
`body[2]`：

| 槽 | 值 |
|---|---|
| `sigs->value[i]` | 属性成员 = `NULL`；方法成员 = 参数描述表（`n × BIU_PARAM_STRIDE`：参数名 / 类型约束 / 恒 `NULL` 的默认值槽） |

这与 `builtin.c` 的 `mkInterface` / `mkIfaceDesc` / `mkIfaceNoArgMethodSigs` 逐字段一致
（见 [type_sys.md](../type_sys.md) §12）。`biu_obj_interface_check` 用签名表判定实例
方法，`biu_fill_composite` 同时复制并消去描述表与方法签名表中的占位符（保留描述表
tag）。构造期的 pin/unpin 纪律同 `biu_enum_new`：接口对象先建并 pin，描述表 / 签名表
在构造期间必须存活，写完 `body[1]`、`body[2]` 后逆序 unpin（返回后由调用方写入变量槽 /
帧 / closure 保活）。

**方法成员既有返回约束也有完整参数签名**：`iFunc` 的返回约束进入描述表，参数名、类型
约束（按源码顺序）和“无默认值”进入 `body[2]`；`constMask` 对方法恒给 1。内建
`Iterable` / `Iterator` 的零参数方法同样带空参数表（[iter.md](iter.md) §1）。

### 5.3 实例 duck-typing 判定

`biu_obj_interface_check`（`type_sys.c`，§16.1 步骤 5）：

1. `desc == NULL`（空接口）→ **真**；
2. 实例 `type == NULL` → **真**（`NULL` 是所有类型的扩展）；
3. 否则经实例所属 class 的成员索引表（`BIU_CLASS_MEMBER_INDEX_FIELD`）**逐名**定位成员；
   成员缺失 / 索引越界 → **假**；
4. 若 `body[2]` 的对应签名项非 `NULL`（方法成员）：成员值必须是函数对象，否则 **假**；
   随后按完整签名比较——参数数量、按序参数名、双方无默认值、参数约束逆变、返回约束
   协变；`Self` 以被判定实例的类型解析后比较；
5. 否则（属性成员）：约束槽为 `NULL`（= `builtin.None`）时仅当实例成员值同为 `NULL`
   时满足；否则 `biu_obj_is_type(成员值, 约束)`。

`biu_slot_ptr` 会掩掉 tag，故**可读写性 tag 不参与** duck-typing 判定；它用于语言层接口
视图的成员写入检查（§5.5）。

**class/type 侧的接口判定保持既有路径**：`biu_type_interface_check` 仍按类成员索引表的
约束与接口描述表逐名比较，不把方法成员改成完整签名比较。完整方法签名判定覆盖实例值及
值类型约束；内建 `Iterable` / `Iterator` 的类成员索引仍带正确的返回约束，原协议可用。

`interface` 对象与 `builtin.Interface` 的关系是**实例 ↔ 元类型**（同 `enum` 与
`builtin.Enum`）：`biu_type_is_type(I, builtin.Interface)` 命中步骤 5b 恒为真。

### 5.4 内省

接口名可经 `body[0]` 读到；描述表是 `biu_tuple`，逐成员按 `value[2i]` 名字与
`value[2i + 1]` 的 constraint 内省；方法参数签名表可经 `body[2]`（成员名
`__sigs`）读取。

### 5.5 接口约束视图与成员写入

接口类型约束在运行期不只是“类型检查通过”：值在约束点会保留接口上下文，才能让后续
源级成员写入按住该接口的 `let` / `const` 标记检查。

- **附加视图**：值绑定到接口类型约束的变量 / 常量、参数、字段或返回值时，类型检查通过
  后附加一个透明的 `biu_iface` 视图（`data` = 底层实例，`interfaceType` = 接口类型对象，
  `vTable` = 经 `biu_vtable_get` 缓存的接口成员序数到实例槽位映射）。同一接口视图幂等。
- **移除视图**：绑定到非接口类型（含 `Any`、具体 class）时移除已有接口上下文，保留底层
  数据；从非接口约束位置读取的值不带接口上下文。
- **透明操作**：类型检查 / `is`、成员读取、方法调用、函数调用、运算符、`for` 迭代协议和
  相关运行期入口在需要实际对象时按 `data` 解释视图；`interfaceType` 由 GC 遍历保活，
  `vTable` 经缓存引用计数生命周期回收。
- **写入规则**：目标为接口视图时，`biu_set` / `biu_set_fast` 先按接口描述表查成员标记：
  `const` 在接触底层数据前拒绝；`let` 继续走具体实例的类型约束、只读标记和 module /
  类型对象规则。接口未声明的成员按具体类型路径。直接以具体类型访问对象仍完全使用具体
  类型规则。
- **权限组合**：接口 `const` + 具体可写 → 拒绝；接口 `let` + 具体 `const` → 具体规则
  拒绝；接口 `let` + 具体 `let` → 写入成功。方法成员的接口 tag 恒为只读，通过接口视图
  写方法成员同样拒绝。

---

## 6. 非目标

> 注：`interface` **可以被装饰器装饰**（`@dec` + `interface …`），装饰结果仍以接口名绑为
> const 变量、对象形状不变（`extendType` 仍是 `BIU_INTERFACE_EXTEND_TYPE`）。
> 详见 [decorator.md](decorator.md)。

* **接口继承 / 接口之间的 `is` 关系**：沿用既有 `biu_type_is_type` / `biu_obj_is_type`
  规则，不新增判定通路。
* **class/type 对象的完整方法签名判定**：实例值与值类型约束使用完整方法签名；对 class /
  type 对象仍沿用既有 `biu_type_interface_check` 的类成员索引约束比较。
* **源码层空 interface 体**（§1.3）。
* 接口的默认实现 / 方法体（`iFunc` 无子块）、参数默认值（§3.6 **文法层**拒绝）、
  接口到具体 class 的实例化（`biu_new`）。
* `publics` 导出规则（与 `def` / `enum` 一致，interface 名**不**导出）。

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
| `Interface.MlirStructure` | `biu_interface_new` 1 次；`biu_tuple_set` 覆盖描述表、签名表和参数表；模块级走 `biu_scope_var_def`；嵌套走 `biu_var_def` |
| `Interface.ConstWriteRejected` | 模块级 / `def` 体内对接口变量赋值 → 生成期 `不能给 const 变量赋值` |
| `Interface.JitObjectShape` | 对象形状（`type` / `extendType` / `size` / `body[0]` / `body[1]` / `body[2]`）、成员名、三者的可读写性 tag、约束槽、方法签名与参数约束、`builtin.Interface` 的实例关系、变量为 `const` 且类型约束为 `Any` |
| `Interface.JitModuleLevel` | 模块级接口在 `init` 返回后仍可读；多接口互不干扰 |
| `Interface.RuntimeDuckTyping` | 属性齐全且匹配 → 真；缺成员 → 假；属性类型不符 → 假；空接口 → 真；`Any` 约束 → 真；`constMask` 位映射到 tag |
| `Interface.RuntimeRejectsBadDesc` | 奇数长度描述表 / 空成员名 / 空接口名 / 非元组 → `NULL` + 置错；0 成员合法 |
| `Interface.RuntimeRejectsBadSigs` | 签名表非元组 / 项数不齐 / 方法项非元组 / 参数表形状非法 / 参数名非法 / 参数约束非类型 / 参数带默认值 → `NULL` + 置错；合法空参数表通过 |
| `Interface.JitNestedInDef` | `def` 体内的 `interface` 落栈帧，函数返回该接口对象（无槽越界） |
| `Interface.JitMethodReturnCovariance` / `JitMethodParameterContravariance` | 实例方法返回协变、参数逆变的匹配与反向拒绝 |
| `Interface.JitMethodParameterNamesAndDefaults` | 参数名 / 参数数量 / 默认值 / 非函数对象成员的方法判定 |
| `Interface.JitMethodSelfAndTypeSpec` / `JitMethodSelfResolution` | `Self` 与类型特化参数的签名匹配及不匹配 |
| `Interface.JitPropertyStillDuckTyped` | 属性接口判定保持既有语义 |
| `Interface.JitBuiltinIterableSignatures` | 内建 `List` / `Str` 实例通过 `Iterable`，迭代器通过 `Iterator` |

接口视图相关测试：`Ops.InterfaceViewWriteChecks`（视图附加/移除、by-name / by-index
const 拒绝、接口 let 与具体 const、运算符透明）、`TypeSys.InterfaceViewTypeChecks`
（`is` / 类型检查按底层数据）、`GC.InterfaceViewTypeTraversal`（`interfaceType` 两轮 GC
存活）、`JitRun.InterfaceViews`（变量 / 参数 / 字段 / 返回值与接口方法调用）。

相关标签：`[BlockCategory]` 的 `BlockCategory.InterfaceOwnGroup`（分组行为）、
`[Compile]` 的 `transforms` 计数（27）与 `interfaceStmt` 三阶段回调分类、
`[ExpLowering]` 的示例结构断言。
