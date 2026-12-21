# enum 定义语句

> 状态：**已实现**（文法 / 语义检查 / `$IR` / 代码生成 / 运行期原语 / JIT 全链路）。
> 实现：`src/biuc/enum.hpp`（文法与三阶段回调）、`src/biuc/mlir_gen.hpp`（`irGenerateEnum`）、
> `src/biu_rt/ops.c` §14（`biu_enum_new`）；测试：`test/enum_test.cpp`（`[enum]`）。

`enum` 在**当前词法上下文中定义一个枚举类型**：运行期创建一个类型对象，并把它绑定成一个
**`const`** 变量。它同时引入一个**专用 block 类别** —— 正文块里**只能**写枚举项。

---

## 1. 文法与专用 block

### 1.1 产生式

三条内置**块 / 语句**条目（与 [macro.md](macro.md) §2 的 macro 表示法同形，`RuleKey`
第二段 == 产生式名）：

```
macro block enumBlock
macro stmt enumItem None Identifier()
macro block enumBlock + enumItem

macro stmt enumStmt enumBlock Keyword("enum") + Identifier()
```

`enumStmt` 的根节点是 `Keyword("enum") + Identifier()` 的**序列组合**
（`+` 即 `MacroExpId::Seq`，见 [macro.md](macro.md) §2）→ 解析成 `SeqNode` 的两个元素：
关键字 token `enum` 与标识符 token。第三栏 `enumBlock` 是**缩进子块**，故语句形态为

```
enum E:
    A
    B
```

（`:` + 行尾 EOL + 缩进块；与 `def` / `if` / `while` 的子块语法一致，见
`StmtRule::parse`。）

### 1.2 `enumBlock`：第二个内置 block

`commonBlock` 是文件级 / 函数体级的通用块；`enumBlock` 是本项目**第二个**内置 block
（`CompileContext` 构造时随 `initEnumStmt` 的返回值注册进 `blocks`）。差别只在语句集：

| block | 语句集 |
|---|---|
| `builtin/commonBlock` | `expression-stmt`（`commonExp`）+ 全部语句规则 |
| `builtin/enumBlock` | **只有** `builtin/enumItem` |

`enumBlock` **不配置**默认的 expression 规则 —— 这是「enum 的 block 中仅能定义枚举项」
的**全部实现**：`BlockRule::parse` 逐句按 `subRules` **逆序**尝试，非 `enumItem` 一律
`block parse failed.`，因此下面这些都**解析失败**（不需要任何额外的校验代码）：

```
enum E:
    let x: Any = 1     # ✗
enum E:
    1 + 2              # ✗
enum E:
    if True:           # ✗
        pass
enum E:
    def f() -> Any:    # ✗
        pass
```

由此得到一个直接后果：**源码层写不出「空 enum」** —— `:` 之后必须至少有一个枚举项
（缩进块里至少要有一条语句，而唯一可用的语句是 `enumItem`）。运行期原语本身容忍 0 项
符号表（见 §5），但语言层不提供该写法。

### 1.3 分组属性

```cpp
enumStmt->attr = StmtAttr{ /*category=*/1, /*head=*/true, /*next=*/true,
                           /*tail=*/true, /*tailable=*/true };
```

* `category = 1` —— 与 `defStmt` **同组号**（[def.md](def.md) §1 的 `defStmt` 也是 1）；
* `tail = true` —— 命中它的分组**立即收尾**，故 `category 1` 的分组恒为**单条**语句：
  两条 `enum` 各自成组，`enum` 与相邻 `def` 也**不会**被并进同一组；
* 分组出口因此按**唯一子节点的规则**分派（`compile.hpp` 的 `builtin/commonBlock`
  `SyntaxConvert`）：`$IR/def` → `irMakeDefFromGroup`、`$IR/enum` →
  `irMakeEnumFromGroup`（见 §2.3）。

`enumItem` 自身 `category = 0`（不参与分组），且**无子块**（第二栏 `None`：行尾即结束）。

### 1.4 关键字

`enum` 在装配时被插入保留关键字表 → 不再可能是标识符：

```
let enum: Any = 1   # ✗ 解析失败（`enum` 是关键字）
let enums: Any = 1  # ✓（前缀相同的标识符不受影响）
```

**装配顺序**：`initEnumStmt` 在 `CompileContext` 构造中于 `initDefStmt` /
`initReturnStmt` **之后**调用 —— `BlockRule::parse` 逆序匹配，故 `enum` 语句最先被尝试；
首 token 是关键字，与既有语句规则零重叠。`test/grammar_test_util.hpp` 的
`makeStandardBlock` 同步调用（**装配双点纪律**）。

---

## 2. AST 与 `$IR`

### 2.1 语句 AST

```
builtin/enumStmt
├─ [0] SeqNode                      ← Keyword("enum") + Identifier()
│   ├─ token(Word, Keyword, "enum")
│   └─ token(Word, Identifier, "E")
└─ [1] builtin/enumBlock            ← 正文子块
    ├─ builtin/enumItem { token "A" }
    └─ builtin/enumItem { token "B" }
```

`enumItem` 的根节点是**裸 token**（`Identifier()`），故 `enumItem` 节点的
`subNodes[0]` 就是该项名字 token —— 没有额外包裹层。

### 2.2 `$IR`

`SyntaxConvert` 就地转换（**不保留** `enumBlock` 包裹节点，与 `$IR/def` 丢掉分组 block
同理）：

```
$IR/enum
├─ $IR/enum_name { token "E" }      ← 名字（与 $IR/def_name 同款：裸 token）
├─ $IR/enum_item { token "A" }      ← 每项一个，**源码顺序**
└─ $IR/enum_item { token "B" }
```

| `$IR` 规则 | 语义 | 约束 |
|---|---|---|
| `$IR/enum` | 一条 enum 定义 | `irGenTable` 里是**生成项**（`irGenerateEnum`） |
| `$IR/enum_name` | 枚举名（裸 token） | 载荷，no-op，由 `irGenerateEnum` 读取 |
| `$IR/enum_item` | 单个枚举项名（裸 token） | 载荷，no-op，同上 |

### 2.3 分组出口

`irMakeEnumFromGroup`（`enum.hpp`）与 `irMakeDefFromGroup`（`def.hpp`）同构：校验分组
里**唯一**的 AST 子节点是 `$IR/enum`、展平并清空 `parent`。分组内出现别的规则（例如
`$IR/def` 之外的未知规则）→ 抛错。

---

## 3. 语义检查与名字登记

### 3.1 结构校验

根 `SeqNode` 恰 2 个裸 token（关键字 `enum` + 标识符），且 `subNodes[1]` 必须是
`builtin/enumBlock`，块内每个子节点必须是 `builtin/enumItem` 且恰好含一个名字 token。
不符 → `"enum 语句结构非法"`。

### 3.2 枚举项唯一性

同一个 enum 内枚举项**不得重名**（符号表靠名字区分，与 `builtin.Bool` /
`builtin.Operator` 的唯一名一致）→ `"枚举项重复：<名>"`。

### 3.3 名字唯一性（在 **SemanticCheck** 阶段）

enum 名与同块**先前**语句声明的名字冲突 → `"变量名在当前词法作用域中已定义：<名>"`，
比对范围：`defStmt` / `enumStmt` / `letStmt` / `constStmt`。

必须放在本阶段的理由与 `def` 相同：`BlockCategory` 分组发生在 `VarRegister` **之前**，
分组之后每条 `def` / `enum` 各自成组，兄弟扫描已看不到相邻语句 —— 若延后到自己者的
`varRegister` 里查重，检查会静默失效。

### 3.4 `const` 登记（VarRegister）

enum 名是一个 **`const` 变量**（与 `def` 的函数名同款）：

* **只**在模块根（承载 block 是 `builtin/commonBlock` 且其父是 `builtin/moduleRoot`）时
  写入 `ImportState::rootScope`（`isConst = true`），使**后续**语句（`let` / `const` /
  `import` / `def` / `enum`）能看到它；
* 嵌套 block 只落栈帧，与模块 closure 不同域。

赋值的拒写在既有通路里（[assign.md](assign.md) §3.1）：`E = 1` → 生成期
`"const 变量只读"`。

### 3.5 运行期三种落点

与 `let` / `const` / `def` **完全一致**（[var.md](var.md) §2、[def.md](def.md) §3）：

| 位置 | 落点 | 生成的原语 |
|---|---|---|
| 模块根（`$IR/func` `subId = 0` 的顶层） | 模块 closure | `biu_scope_var_def(...)`，`isConst = true` |
| 被内层函数捕获 | 本函数 closure | `biu_closure_var_def(...)`，`isConst = true` |
| 其它（如 `if` 分支体、`def` 体内） | 本函数栈帧 | `biu_var_def(...)`，`isConst = true` |

---

## 4. 代码生成

### 4.1 `irGenerateEnum`

定义点装配只用 **3 个固定求值栈槽**（`irEnumPeak` = 3）：

```
槽 0  枚举名     biu_bytes_new("Color")
槽 1  符号名表   biu_tuple_new(N)
槽 2  枚举项名   biu_bytes_new("Color.Red") → 立即 biu_tuple_set 进槽 1
                 （biu_frame_push 是**无条件覆写**，故同一槽反复使用是安全的）
枚举对象         biu_enum_new(ctx, 槽0, 槽1)
const 绑定       三落点之一（§3.5），isConst = true
弹栈             irPopRange(state, 0, 3)
```

枚举项数**不影响**栈峰值（槽 2 反复覆写），故 `irEnumPeak` 恒为 3。

### 4.2 模块作用域预扫描

`irBindModuleScope` 在生成前按源码顺序为模块 closure 规划槽号，`$IR/enum` 与 `$IR/def`
一样把名字以 `isConst = true` 登记进去。漏登记会在生成期报
`"模块级 enum 名「…」未在预扫描（irBindModuleScope）中登记"`。

嵌套 `enum` 的帧槽由 `irDirectVarDefCountOfBlock` 统计（未被捕获时占 1 个槽），
与 `$IR/def` 同款 —— 否则 `biu_var_def` 会因槽越界置错。

### 4.3 `irGenTable`

表项 **39**（原 36）：新增 `$IR/enum`（→ `irGenerateEnum`）、`$IR/enum_name`、
`$IR/enum_item`（后两者 no-op 载荷）。

---

## 5. 运行期语义

### 5.1 `biu_enum_new`（`ops.h` §14，唯一新增原语）

```c
biu_ptr biu_enum_new(runtime_ctx *ctx, biu_ptr name, biu_ptr symbol_names);
```

* `name`：非空 `biu_bytes`；
* `symbol_names`：`biu_tuple`，元素为**非空** `biu_bytes`（允许 `size == 0`，但语言层
  写不出该形态，见 §1.2）；
* 返回枚举对象；入参非法 / `builtin` 锚点缺失（`Enum` / `Symbol`）/ OOM → 置错 + `NULL`
  （错误纪律同 §8–§13：**只置不清**）。

### 5.2 对象形状：与 `builtin.Bool` 完全同构

| 对象 | 槽 | 值 |
|---|---|---|
| 枚举 | `type` | `builtin.Enum` |
| | `extendType` | `BIU_ENUM_EXTEND_TYPE`（5） |
| | `body[BIU_ENUM_NAME_FIELD]`（0） | `biu_bytes` 名 |
| | `body[BIU_ENUM_SYMBOLS_FIELD]`（1） | `biu_tuple` 符号表 |
| 符号 | `type` | `builtin.Symbol` |
| | `extendType` | `BIU_SYMBOL_EXTEND_TYPE`（6） |
| | `body[BIU_SYMBOL_NAME_FIELD]`（0） | `biu_bytes` 全名 `"<enum>.<item>"` |
| | `body[BIU_SYMBOL_ENUM_FIELD]`（1） | 所属枚举对象 |

这与 `builtin.c` 的 `boolObj` / `operatorObj` / `mkSymbol` **逐字段一致** —— 这是所有
类型判定都能复用既有规则的前提。构造期的 pin/unpin 纪律同 `biu_func_new`：枚举对象先建
并 pin（符号的 `body[1]` 引用它），符号写入符号表后立即 unpin，最后写完 `body[1]` 再
unpin 枚举对象（返回后由调用方写入变量槽 / 帧 / closure 保活）。

### 5.3 用户 enum 与 `builtin.Enum` 的关系：**实例 ↔ 元类型**

`builtin.Enum` 是一个 **class（元类型）**（`builtin.c`：`mkClass(state, "builtin.Enum",
enumMembers, 2)`，成员 `__name` / `__symbols`）；用户 `enum E` 是它的**实例** ——
与 `builtin.Bool`、`builtin.Operator` 三者**平级同构**。它**不是** `builtin.Enum` 的
子类（class 链不参与），**不是** `builtin.Enum` 的成员，彼此之间没有任何从属或等价关系。

判定责任落在**既有**规则上（`type_sys.c`，本轮**零改动**）：

* `biu_type_is_type` 步骤 **5b**（metatype 规则）：
  `tobj->extendType != 0 && tobj->type == base` → 「类型对象是其 metatype 的实例」；
* `biu_type_is_type` 第 **10** 条：base 为枚举 → 仅当 type 是其符号量
  （`body[BIU_SYMBOL_ENUM_FIELD] == base`）；
* `biu_obj_is_type` 第 6 / 7 步负责把实例与类型对象分别导向上面两条。

可判定推论（`test/enum_test.cpp` 的 `Enum.TypeRelations` 逐条断言）：

| 判定 | 结果 | 命中的规则 |
|---|---|---|
| `biu_type_is_type(E, builtin.Enum)` | **真** | 步骤 5b |
| `biu_obj_is_type(E, builtin.Enum)` | **真** | `biu_obj_is_type` 第 7 步 → 5b |
| `biu_obj_is_type(E.A, E)` | **真** | 第 6 步 → `biu_type_is_type` 第 10 条 |
| `biu_obj_is_type(E.A, builtin.Symbol)` | **真** | 步骤 5b |
| `biu_type_is_type(E.A, builtin.Bool)` | **假** | 第 10 条（`E.A.body[1] == E ≠ Bool`） |
| `biu_obj_is_type(E.A, 另一个 enum)` | **假** | 同上 |
| `biu_obj_is_type(E, Any)` | **真** | `biu_type_is_type` 第 4 步 |
| `biu_obj_is_type(NULL, E)` | **真** | 第 2 步（`NULL` 是所有类型的扩展） |

### 5.4 内省

`builtin.Enum` 的成员索引是 `__name` / `__symbols`（槽 0 / 1），故经 `biu_get` 可读
`E.__name` / `E.__symbols`；符号表是 `biu_tuple`，逐项按 `body[0]` 全名内省。

### 5.5 枚举项点访问

`E.A` 继续走 `biu_get` 的按名读取路径，不新增表达式节点或语法：先按 `builtin.Enum`
的成员索引查找 `__name` / `__symbols` 元字段（元字段优先）；未命中时，若目标是枚举
对象，则在 `body[1]` 符号表中按符号 `body[0]` 的完整名 `"<enum>.<item>"` 做精确匹配或
`.item` 后缀匹配，返回该符号对象。因此 `Color.Red`、`Bool.True`、`Operator.Add` 均可读，
且 `Color.Red is Color` 为真。未知项和 `E.A = ...` 写入仍置运行期异常（写按内部类型
对象只读拒绝）；`__symbols` 仍不可用 `[]` / `for` 迭代取得元素。

---

## 6. 非目标

> 注：`enum` **可以被装饰器装饰**（`@dec` + `enum …`），装饰结果仍以枚举名绑为 const
> 变量、对象形状不变。详见 [decorator.md](decorator.md)。

* 枚举项显式取值 / 序号（`A = 1`）、枚举上的方法 / 运算符重载、`enum` 的类型特化参数、
  `enum` 的继承或 mixin。
* `switch` / 模式匹配消费枚举；枚举到 `Int` 的转换；`publics` 导出规则（与 `def`
  一致，enum 名**不**导出）。
* **源码层空 enum 体**（§1.2：`enumBlock` 只有 `enumItem`，缩进块至少要一条语句）。
* 任何类型判定规则的增删改（含 `biu_obj_is_type` / `biu_type_is_type` 的步骤 5b、
  第 10 条等既有规则）。
* 编译期常量折叠、enum 的静态类型推导。

---

## 7. 测试索引

`test/enum_test.cpp`（标签 `[enum]`）：

| 用例 | 覆盖 |
|---|---|
| `Enum.ParseShapes` | 基本 / 单条目 / 多项 / 与其它语句混排 / 嵌套在 `def` 体内 / 缺子块失败 |
| `Enum.BlockRejectsNonItems` | `let` / `if` / 表达式 / `pass` / `def` 在 enumBlock 里一律 `block parse failed.` |
| `Enum.KeywordReserved` | `enum` 为保留关键字；`enums` / `my_enum` 不受影响 |
| `Enum.Attributes` | 四个分组属性 = `{1,true,true,true,true}`；`enumItem` `category = 0` 且无子块；`enumBlock` 只含 `enumItem` |
| `Enum.StmtInfo` | `enumInfoOf` 的名字 / 项序；根 `SeqNode` 是两个裸 token |
| `Enum.IrShapes` | `$IR/enum` + `enum_name` + N × `enum_item`；无 `enumBlock` 残留；载荷是裸 token |
| `Enum.Grouping` | 两条 enum 各自成组；enum 与 def 相邻互不合并（两种顺序） |
| `Enum.SemanticErrors` | 跨 `enum`/`let`/`const`/`def` 重名；枚举项重名 |
| `Enum.MlirStructure` | `biu_enum_new` 1 次、`biu_bytes_new` = 1+N、`biu_tuple_new`/`set`、`biu_scope_var_def`（`isConst` 为 `true`）、`verify()` 通过 |
| `Enum.JitModuleLevel` | 模块级 enum 的对象形状（`type` / `extendType` / `body[0]` / `body[1]` / 每符号字段） |
| `Enum.JitItemAccess` | `Color.Red` / `Bool.True` / `Operator.Add` 按名读取，`is` 类型关系与元字段保持可用 |
| `Enum.TypeRelations` | §5.3 推论表 8 条 + `builtin.Bool` 行为不变 |
| `Enum.RuntimeEmptySymbolTable` | `biu_enum_new` 容忍 0 符号 + 非法入参被拒 |
| `Enum.JitNestedInDef` | `def` 体内的 `enum` 落栈帧，函数可正常调用（无槽越界） |
| `Enum.ConstWriteRejected` | `E = 1` → 生成期 `const` 只读 |

相关标签：`[BlockCategory]` 的 `BlockCategory.EnumOwnGroup`（分组行为）、
`[Compile]` 的 `transforms` 计数（26）与 `enumStmt` 三阶段回调分类。
