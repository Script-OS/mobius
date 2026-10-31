# Mobius 一般表达式语法（commonExp）文法参考

## 1. 定位与设计意图

`commonExp` 是语言的一般表达式语法：**语句层面的表达式**（`builtin/expression-stmt` 语句的根节点，见 [parser.md](parser.md) §8），与宏文法内的 `<macro_exp>`（[macro.md](macro.md) §2.6，仅用于宏语句）相对——后者是宏专用表达式，前者覆盖语言常规运算（算术 / 位 / 移位 / 比较 / 逻辑 / 访问 / 调用 / 类型特化 / 函数类型描述 / 范围等）。

本轮（轮次 I）只定义**文法层**：`commonExp` 装配为完整 14 层优先级表（优先级 0–13）+ 操作数原子，`builtin/expression-stmt` 由「不可用」转为可用。**语义层留空**（见 §6）：await 异步协议、`is` / `:` 的求值、赋值语句、`builtin.Str` / `builtin.Range` 类型定义（`builtin.Int` 的表示与构造已定义，见 [runtime/bigint.md](../runtime/bigint.md)，算术仍留空）；**运算符重载的 runtime 侧数据模型与分派链路已实现**（`__op_table` + `biu_call_op`，见 §5.2.2 与 §6.1），**比较协议求值已实现**（六个比较符 → `Compare` → True/False，见 §5.2），剩余为 `__op_table` 生成（前端 / 代码生成阶段）与前端侧求值 lowering。

设计要点：

1. **部分运算符允许用户定义实现**（运算符重载）：文法层把这些运算符标为「可用户定义」并登记进 `builtin.Operator` 枚举（§5）；可重载运算符的最终实现会在语言内转换为**一次类方法调用**——runtime 侧的数据模型与分派链路已实现（`__op_table` + `biu_call_op`，见 §5.2.2），剩余留空项见 §6.1。
2. **比较运算符统一经比较协议重载**：`<`/`<=`/`>`/`>=`/`==`/`!=` 六个比较运算符本身不逐一重载，而是重载符号 `Compare` 同时实现全部比较（§5.2）。
3. **文法可配置**：`commonExp` 由 `src/biuc/exp.hpp` 的 `initCommonExp` 装配（wordMap + 词形关键字 + 14 层 opTable），与 `builtin/macro_exp`（`macro.hpp`）共享 [parser.md](parser.md) 所述的解析引擎，**优先级表与折叠算法不改动**。唯一的引擎扩展是原子词表的键：由 `{类型, 子类型}` 泛化为 `{类型, 子类型, 词形}`（空词形 = 通配），以支持「词形相同即同一原子」的关键字原子 `Self`（§4）——关键字共用同一 subtype，只按 subtype 登记无法把 `Self` 与 `not` 等词形运算符区分开。

## 2. 文法记号

规格中的终结符记号含义（词法层，见 [tokenizer.md](tokenizer.md)）：

- `Symbol('…')`：一个符号 token，data 恰为括号内的词形（`(`、`)`、`{`、`}`、`[`、`]`、`.`、`,`、`=`、`->`、`-`、`~`、`*`、`/`、`%`、`+`、`<<`、`>>`、`&`、`^`、`|`、`<`、`<=`、`>`、`>=`、`==`、`!=`、`:`…）。
- `Keyword('…')`：一个关键字 token（词法 Word subtype = 关键字），词形为 `not` / `is` / `and` / `xor` / `or` / `await` / `Self`。
- `Identifier()`：标识符 token（词法 Word subtype = 标识符）。关键字入保留词表后**不可再作标识符**。
- `Int()` / `Str()`：整数 / 字符串字面量 token。
- `(x)*`：x 重复 0 次或多次；`x?`：x 出现 0 或 1 次；`x / y`：x 与 y 二选一（交替）；`+`（中缀）：顺序连接。
- 文法记号中的 `commonExp` 递归引用自身。

**词法依赖**：`->`、`<<`、`>>`、`<=`、`>=`、`==`、`!=` 均由 tokenizer 的符号正则保证为**单个符号 token**（data 唯一匹配，无多字符歧义）；`~` 是单字符符号 token。词形运算符 `not` / `is` / `and` / `xor` / `or` / `await` 必须入 keywordSet（词法分类为关键字 subtype），否则会被 `commonExp` 的标识符原子规则当作变量名吞掉、永不进入运算符扫描——这 6 个词因此是语言保留字。关键字原子 `Self`（§4）同样必须入 keywordSet：入表后它才以关键字 subtype 出现，从而只能命中 `wordMap` 中按词形精确登记的那一条原子，而不是标识符原子；它因此也是保留字（不可作标识符 / 成员名 / 具名实参名）。

## 3. 运算符总表（优先级 0–13）

「优先级」直接映射为解析引擎 `opTable` 的下标（下标 0 = 最高优先级）。类别映射引擎 `OpType`：`VarLike`（无左操作数时尝试）/ `PostUnary`（后缀，需左操作数）/ `PreUnary`（前缀）/ `Binary`（中缀，同层左结合）。AST `subId` 为 `CommonExpId`（`src/biuc/exp.hpp`）同名枚举值。

「运算规则实现可用户定义」列的枚举值名与重载函数参数数（不含 self）在 §5 登记；比较运算符标「经 Compare 协议」（§5.2）。

### 层 0（VarLike）

| 规则名 | 类别 | 子规则 | 优先级 | 用途 | 运算规则实现可用户定义 |
|---|---|---|---|---|---|
| 子表达式 `SubExp` | VarLike | `Symbol('(') + commonExp + Symbol(')')` | 0 | 一般的括号表达式 | 否 |
| 函数类型表达式 `FuncType` | VarLike | `Symbol('{') + (commonExp + (Symbol(',') + commonExp)* + Symbol(',')?)? + Symbol('->') + commonExp + Symbol('}')` | 0 | 创建一个不含实现、函数参数无名称的函数描述对象 | 否 |

### 层 1（PostUnary）

辅助规则（`namedValue`）：`namedValue := (Identifier() + Symbol('=') + commonExp) / commonExp`——具名实参 / 普通表达式二选一，**named 分支先试**（否则 `a = 1` 会被 `commonExp` 在 `=` 处截断）。

| 规则名 | 类别 | 运算符子规则 | 优先级 | 用途 | 运算规则实现可用户定义 | 枚举值名 | 重载参数数 |
|---|---|---|---|---|---|---|---|
| 成员访问 `Member` | PostUnary | `Symbol('.') + Identifier()` | 1 | 访问对象的成员，用于读或写 | 否 | — | — |
| 函数调用 `FuncCall` | PostUnary | `Symbol('(') + (namedValue + (Symbol(',') + namedValue)* + Symbol(',')?)? + Symbol(')')` | 1 | 调用函数 | 否 | — | — |
| 下标访问 `Index` | PostUnary | `Symbol('[') + commonExp + (Symbol(',') + commonExp)* + Symbol(',')? + Symbol(']')`（下标列表**至少 1 项，不允许为空**——`a[]` 非法） | 1 | 执行下标访问协议 | 是 | `Index` | 1 |
| 类型特化 `TypeSpec` | PostUnary | `Symbol('{') + (namedValue + (Symbol(',') + namedValue)* + Symbol(',')?)? + Symbol('}')` | 1 | 执行类型特化操作 | 否 | — | — |

### 层 2（PreUnary）

| 规则名 | 类别 | 运算符子规则 | 优先级 | 用途 | 运算规则实现可用户定义 | 枚举值名 | 重载参数数 |
|---|---|---|---|---|---|---|---|
| 一元负号 `Neg` | PreUnary | `Symbol('-')` | 2 | 取相反数 | 是 | `Neg` | 0 |
| 逻辑非 `LogicNot` | PreUnary | `Keyword('not')` | 2 | 逻辑非 | 是 | `LogicNot` | 0 |
| 位运算非 `Not` | PreUnary | `Symbol('~')` | 2 | 按位取反 | 是 | `BitNot` | 0 |

> 规则名 `Not`（本表标题名）的**运算符语言内枚举值名为 `BitNot`**（规避 C++ 保留记号 also 对齐规格）。

### 层 3–8（Binary：算术 / 移位 / 位）

| 规则名 | 类别 | 运算符子规则 | 优先级 | 用途 | 运算规则实现可用户定义 | 枚举值名 | 重载参数数 |
|---|---|---|---|---|---|---|---|
| 算术乘 `Mul` | Binary | `Keyword('*')` | 3 | 算术乘 | 是 | `Mul` | 1 |
| 算术除 `Div` | Binary | `Keyword('/')` | 3 | 算术除 | 是 | `Div` | 1 |
| 算术求余 `Mod` | Binary | `Keyword('%')` | 3 | 算术求余 | 是 | `Mod` | 1 |
| 算术加 `Add` | Binary | `Keyword('+')` | 4 | 算术加 | 是 | `Add` | 1 |
| 算术减 `Sub` | Binary | `Keyword('-')` | 4 | 算术减 | 是 | `Sub` | 1 |
| 向左移位 `ShiftLeft` | Binary | `Keyword('<<')` | 5 | 位运算向左移位 | 是 | `ShiftLeft` | 1 |
| 向右移位 `ShiftRight` | Binary | `Keyword('>>')` | 5 | 位运算向右移位 | 是 | `ShiftRight` | 1 |
| 位运算与 `BitAnd` | Binary | `Keyword('&')` | 6 | 位运算与 | 是 | `BitAnd` | 1 |
| 位运算异或 `BitXor` | Binary | `Keyword('^')` | 7 | 位运算异或 | 是 | `BitXor` | 1 |
| 位运算或 `BitOr` | Binary | `Keyword('|')` | 8 | 位运算或 | 是 | `BitOr` | 1 |

### 层 9–11（Binary：比较 / 类型判断 / 逻辑）

| 规则名 | 类别 | 运算符子规则 | 优先级 | 用途 | 运算规则实现可用户定义 | 枚举值名 |
|---|---|---|---|---|---|---|
| 小于 `LT` | Binary | `Keyword('<')` | 9 | 比较大小 | 比较运算符统一经比较协议重载（§5.2） | `LT` |
| 小于等于 `LE` | Binary | `Keyword('<=')` | 9 | 比较大小 | 同上 | `LE` |
| 大于 `GT` | Binary | `Keyword('>')` | 9 | 比较大小 | 同上 | `GT` |
| 大于等于 `GE` | Binary | `Keyword('>=')` | 9 | 比较大小 | 同上 | `GE` |
| 等于 `EQ` | Binary | `Keyword('==')` | 10 | 比较大小 | 同上 | `EQ` |
| 不等于 `NEQ` | Binary | `Keyword('!=')` | 10 | 比较大小 | 同上 | `NEQ` |
| 类性实现判断 `IS` | Binary | `Keyword('is')` | 10 | 判断左操作数这个对象是否实现了右操作数这个类型 | 否 | — |
| 逻辑与 `and` | Binary | `Keyword('and')` | 11 | 逻辑与 | 否 | — |
| 逻辑异或 `xor` | Binary | `Keyword('xor')` | 11 | 逻辑异或 | 否 | — |
| 逻辑或 `or` | Binary | `Keyword('or')` | 11 | 逻辑或 | 否 | — |

### 层 12–13

| 规则名 | 类别 | 运算符子规则 | 优先级 | 用途 | 运算规则实现可用户定义 |
|---|---|---|---|---|---|
| 异步等待 `await` | PreUnary | `Keyword('await')` | 12 | 异步协议的一部分，实现 await 操作；**异步协议暂未定义**（§6.2） | 否 |
| 范围表达式 `Range` | Binary | `Keyword(':')` | 13 | 构造一个 `builtin.Range` 类型对象（类型定义留空，§6.3） | 否 |

## 4. 操作数原子（wordMap）

表达式中允许作为操作数的原子（按 token 类型 + subtype + 词形直接入栈，不再经运算符层）：

| 名称 | 规则 | 含义 |
|---|---|---|
| 变量 | `Identifier()` | 从当前上下文获取对应名称的变量（subId = `Var`） |
| 整数 | `Int()` | 构造一个 `builtin.Int` 类型对象；`builtin.Int` 的**表示与构造**已定义（普通 class，唯一成员 `$impl`；载荷 = 带符号 limb 数 + 内联 `mp_limb_t` 数组，见 [runtime/bigint.md](../runtime/bigint.md)），**算术 / 比较 / 十进制转换仍留空**（§6.3） |
| 字符串 | `Str()` | 构造一个 `builtin.Str` 类型对象；`builtin.Str` 具体类型定义暂时留空（§6.3） |
| 当前类型 | `Keyword('Self')` | 构造一个**表示「当前类型」的无名 `TypeVar`**（即 [type_sys.md](../type_sys.md) §8.1 的 `Self`：`type` → `builtin.TypeVar`、名称槽为 NULL）；对象构造与消解属语义层，本轮仅文法占位（§6.5） |

原子词表 `Expression::wordMap` 的键为 `{token 类型, 子类型, 词形}`：词形留空 = 通配（变量 / 整数 / 字符串），给出词形 = 精确匹配（关键字原子 `Self`）。之所以需要词形这一维：全部关键字共享同一 subtype（`KeywordTokenId`），只按 `{类型, 子类型}` 登记会把 `not` / `is` / `and` / `xor` / `or` / `await` / `macro` / `pass` / `import` 一并当作 `Self` 原子，并吞掉它们本应进入的运算符扫描。查表时**精确词形优先、其次通配**（见 [parser.md](parser.md) §7）。

> 关键词（`not` / `is` / `and` / `xor` / `or` / `await` / `Self`）词法分类为关键字，不匹配标识符原子，也不可作成员名（`.` 后要求标识符）或具名实参名（`namedValue` 的 named 分支要求标识符）。

## 5. builtin.Operator 枚举（runtime 实体）

`builtin.Operator` 是 runtime 中的**枚举类型对象**（builtin module 的第 15 个 closure 变量；对象形态与 `builtin.Bool` 同构：type → `builtin.Enum`、extendType = `BIU_ENUM_EXTEND_TYPE`、body[0] = 完整类型名、body[1] = 符号表，见 [builtin.md](../builtin.md) §3）。符号表 22 项，表达**全部可重载运算符**。成员符号仅经枚举符号表访问（`builtin.Operator.<名>`，type → `builtin.Symbol`、body[1] = Operator），**不进 closure 变量**——与 `Bool` 的 `False`/`True`（可作字面量引用的值、进 closure）不同，Operator 成员是运算符名。

> **`Hash` 是唯一没有语法形式的成员**：它只用于运算符重载（由运行期 / 标准库显式发起 `biu_call_op` 分派），`commonExp` 中没有对应词形、没有优先级层、没有 AST 节点——**不属于 `commonExp`、不参与运算优先级排序**（§6.1）。表格中它的「对应运算符」一栏因此标注为无语法形式。

### 5.1 22 个成员（表序即枚举符号表序）

| # | 枚举值名 | 对应运算符 | 重载函数参数数量（不含 self，= 操作数个数） | 重载索引槽位（`__op_table` 下标） | 操作数个数（`arity`） |
|---|---|---|---|---|---|
| 1 | `Index` | `a[...]` 下标访问 | 2 | 0 | 2 |
| 2 | `Neg` | `-a` 一元负号 | 1 | 1 | 1 |
| 3 | `LogicNot` | `not a` 逻辑非 | 1 | 2 | 1 |
| 4 | `BitNot` | `~a` 按位取反 | 1 | 3 | 1 |
| 5 | `Mul` | `a * b` | 2 | 4 | 2 |
| 6 | `Div` | `a / b` | 2 | 5 | 2 |
| 7 | `Mod` | `a % b` | 2 | 6 | 2 |
| 8 | `Add` | `a + b` | 2 | 7 | 2 |
| 9 | `Sub` | `a - b` | 2 | 8 | 2 |
| 10 | `ShiftLeft` | `a << b` | 2 | 9 | 2 |
| 11 | `ShiftRight` | `a >> b` | 2 | 10 | 2 |
| 12 | `BitAnd` | `a & b` | 2 | 11 | 2 |
| 13 | `BitXor` | `a ^ b` | 2 | 12 | 2 |
| 14 | `BitOr` | `a \| b` | 2 | 13 | 2 |
| 15 | `LT` | `a < b` | 经 Compare 协议（§5.2） | — | — |
| 16 | `LE` | `a <= b` | 经 Compare 协议（§5.2） | — | — |
| 17 | `GT` | `a > b` | 经 Compare 协议（§5.2） | — | — |
| 18 | `GE` | `a >= b` | 经 Compare 协议（§5.2） | — | — |
| 19 | `EQ` | `a == b` | 经 Compare 协议（§5.2） | — | — |
| 20 | `NEQ` | `a != b` | 经 Compare 协议（§5.2） | — | — |
| 21 | `Compare` | 比较协议符号（§5.2） | 2 | 14 | 2 |
| 22 | `Hash` | （**无语法形式**；仅运算符重载） | 1 | 15 | 1 |

即：**14 个直接可重载运算符**（Index/Neg/LogicNot/BitNot/Mul/Div/Mod/Add/Sub/ShiftLeft/ShiftRight/BitAnd/BitXor/BitOr）+ **六个比较运算符符号**（LT/LE/GT/GE/EQ/NEQ，语言内统一经 Compare 协议重载，见下）+ **Compare** + **`Hash`**（仅重载、无 `commonExp` 语法），共 22。

**重载索引槽位**：runtime 的 `biu_op_index_table`（`src/biu_rt/type_sys.c`，[type_sys.md](../type_sys.md) §5.2.1）把上表 **16 项**（14 个直接可重载运算符 + `Compare` + `Hash`）映射到连续索引 `0..15`，该索引即 class `__op_table`（`body[6]`）的下标（因此 `BIU_OP_COUNT = 16`）；六个比较符号**不占槽位**（`biu_op_index_of_symbol` 返回 `-1`），因为它们的重载统一表达为 `Compare`。`arity` = 操作数个数：`1` 表示单操作数运算符（`Neg`/`LogicNot`/`BitNot`/`Hash`，其 `op_impl_list` 中右操作数类型必须为 `None`），`2` 为双操作数。**索引槽位与「是否参与优先级排序」无关**：`Hash` 有槽位但不属于 `commonExp`（§6.1），优先级表与 `CommonExpId` 均不含它。

> **签名即操作数表**：重载实现的参数表就是操作数表——二元运算符 2 个参数（左、右操作数），一元 1 个参数（被操作对象），与 `arity` 相同，**不额外占一个 self 参数**。runtime 侧的 `biu_call_op` 即按此形态装配实参，并把实现当作**类方法**调用（self 就是承载实现的类本身，不指向操作数实例、分派也不改写 self 槽），见 [type_sys.md](../type_sys.md) §5.2.2。参数描述 / 类型特化实参中的「当前类型」约束以关键字原子 `Self` 书写（§4）：runtime 侧即不带名字的 `type_var`，由 `biu_call` 从被调条目的 self 槽消解。

### 5.2 比较协议 Compare

- 定义运算符号 `Compare`，通过重载这个运算符**同时实现所有比较运算**（`<`/`<=`/`>`/`>=`/`==`/`!=` 六者均不单独重载）。
- 重载函数参数数量（不含 self）：**2**（即签名形如 `Compare(left, right)`，其中 `left` 为承载侧、`right` 为另一操作数；按类方法调用，self 就是承载实现的类本身，见 §6.1）。
- **返回值要求必须是 `builtin.Int` 类型**：负值表示左操作数小于右操作数；正值表示左操作数大于右操作数；0 表示相等。
- **求值语义已实现**：六个比较运算符的 runtime 入口是 ops 组件的 `biu_compare(ctx, op, left, right)`（详见 [type_sys.md](../type_sys.md) §5.2 与 [runtime.md](../runtime/runtime.md) §2）——识别 `op`（六个比较符号之一）→ 经 `ctx->builtins` 解析 `builtin.Operator.Compare` → `biu_call_op` 分派（§6.1 的类方法调用形态）→ 结果须为 `builtin.Int`，判定量取其载荷 `size` 的**符号**（**无需大整数算术**，见 [runtime/bigint.md](../runtime/bigint.md) §3）→ 映射为 `builtin.Bool.True` / `False` 并返回（`LT:<0`、`LE:≤0`、`GT:>0`、`GE:≥0`、`EQ:==0`、`NEQ:!=0`）。`Compare` 自身与其余运算符符号不受理（六个比较符号不占索引，`biu_call_op` 对它们直接报错）。

## 6. 留空项（待后续轮次）

1. **运算符重载原理**：可重载运算符（§5.1 前 14 个 + Compare + Hash）由用户定义实现。runtime 侧的**数据模型**（class `__op_table`（`body[6]`，16 槽）+ 每槽的 `op_impl_list`，规则见 [type_sys.md](../type_sys.md) §5.2.1）与**分派/求值链路**（`biu_call_op`：查表 → 逆序匹配 → 一次类方法调用，操作数作位置实参，见 [type_sys.md](../type_sys.md) §5.2.2）均已实现；六个比较符的求值入口 `biu_compare` 亦已实现（§5.2）。剩余留空：`__op_table` / `op_impl_list` 的**生成**（属代码生成阶段，`src/biuc` 尚未产出）、`builtin.Int` 自身的 `Compare` 实现与其算术（表示与构造已定义，算术待下一轮）。
2. **await 异步协议**：`await` 是异步协议的一部分；协议本身暂未定义，本轮仅文法占位。
3. **builtin.Int / builtin.Str / builtin.Range**：操作数原子与 `Range` 运算符指向的类型对象。`builtin.Int` 的**表示与构造已定义**（普通 class + `$impl` 载荷 + 构造原语，见 [runtime/bigint.md](../runtime/bigint.md)），比较协议求值已实现（`biu_compare`，§5.2），但**算术 / 十进制转换**、`builtin.Int` 自身的 `Compare` 实现与 `builtin.Str` / `builtin.Range` 的类型定义仍留空。
4. **语义求值**：运算符求值与比较协议推导已由 runtime 侧承接（`biu_call_op` / `biu_compare`），但**前端 / 代码生成侧**的求值 lowering（表达式 → 调用）与 `is`（类型实现判断）、`:`（Range 构造）、赋值语句（`=` 非 commonExp 运算符，属于语句层，未定义）仍未实现。
5. **`Self` 原子的语义化**：文法层已可书写 `Self`（§4，AST `subId = CommonExpId::Self`）。留空的是语义层——构造表示「当前类型」的 `builtin.TypeVar` 对象（name 槽 NULL）、在参数描述 / 类型特化实参中作为 `Self` 约束存放，以及在 `biu_call` / `biu_resolve_param_constraint_self` 侧的消解对接（[type_sys.md](../type_sys.md) §8）。
6. **`Hash` 运算符的重载闭环**：枚举值（位置 21）、`__op_table` 槽位（索引 15）、`arity = 1` 与 `biu_call_op` 分派链路均已就绪；留空的是**重载声明语法**（前端，与其它运算符共用同一留空项）、**返回值协议**（是否必须 `builtin.Int` / 位宽语义）、以及**消费方接线**（`hash_map` 键哈希、对象哈希缓存等）。它**不属于 `commonExp`**，因此没有、也不会有词形 / 优先级 / AST 节点。

## 7. 已知解析限制（引擎忠实后果）

以下为解析引擎（[parser.md](parser.md) §8/§9 描述的 `Expression::parse` 单遍确定性匹配）对上述文法的忠实后果，**不改引擎、不改优先级表**；需要时可加括号变通：

1. **`await`（层 12）只能出现在表达式首部或「无更低层（< 12）挂起二元」的位置**：`a + await b` 整体解析失败（层 4 的 `+` 折叠先于层 12 await 匹配而失败）；`await a + b` = `Await(Add(a, b))`；`a : await b` = `Range(a, Await(b))`；`await not a` = `Await(LogicNot(a))`。
2. **连续 PreUnary 无操作数介入则失败**：`not not a`、`- -a`、`~~a` 均整体解析失败（第二个前缀到来时折叠需 ≥2 元素而失败），需写 `not (not a)` 等括号形式。
3. **and / xor / or 同层 11 → 同优先级左结合**：`a or b and c` = `And(Or(a, b), c)`（三者优先级相等，用户表原样）。比较符与 `is` 同理（层 9/10 左结合，`a == b == c` = `EQ(EQ(a, b), c)`）。
4. **`{` 的双重身份由上下文消歧**：无左操作数（表达式首部）→ 层 0 `FuncType`（`{… -> …}`）；有左操作数 → 层 1 `TypeSpec` 后缀。`x{1 -> 2}` 整体失败（FuncType 不能作后缀，`{…}` 内出现 `->` 时 TypeSpec 解析失败并整体复位）。
5. **namedValue 的 named 分支先试**：`a = 1` 类写法只有在 named 槽位（FuncCall / TypeSpec 的列表项）合法；`=` 不是 `commonExp` 运算符，普通表达式在 `=` 处截断失败——如 `a[x = 1]`（Index 列表是纯普通表达式）、`f((x) = 1)` 整体失败。赋值语句属留空项（§6.4）。
6. **列表分隔符必需与尾逗号**：`(x (',' x)* ','?)?` 形式的列表（FuncType / FuncCall / TypeSpec；**Index 取同一非空体 `x (',' x)* ','?`**，见 §5）中，**项间分隔逗号是必需的**、只有列表末尾允许一个可选尾逗号——装配为「首项 + `(',' 项)*` 重复 + 可选 `','`」，分隔符挂在**后一**元素上（`(',' 项)` 重复单元的首 token 是逗号），而非前一项的可选后缀。因此缺分隔符输入（`f(a b)`、`f(a, b c)`、`a[1 2]`、`x{a b}`、`{a b -> c}`、`f(a,, b)`）整体解析失败，不再被静默接受为多元素列表；尾逗号合法示例 `f(a, b,)`、`{a, -> b}`、`a[1, 2,]`。**空列表仅 FuncType / FuncCall / TypeSpec 允许**（`f()`、`x{}`、`{ -> c}` 经 SelectNode 空分支命中）；**Index 下标列表至少 1 项、不允许为空**——`a[]` / `a[ ]` 无首项，非空核心失败、外层 `]` 落空 → 整体解析失败。项 AST 为纯值，分隔逗号与尾逗号 token 均保留在 AST 中（分别位于 `(',' 项)*` 重复与末尾可选 `','` 节点），不丢失。
7. **关键字保留**：`not`/`is`/`and`/`xor`/`or`/`await` 六个词形运算符与关键字原子 `Self` 入保留词表后不可作标识符 / 成员名 / 具名实参名（`Self` 只能作为独立原子出现；`a.Self`、`f(Self = 1)` 整体解析失败）。

## 8. 实现与测试基准

| 项 | 参考 |
|---|---|
| 文法装配 `initCommonExp`（`CommonExpId` 枚举 + 6 个词形运算符关键字 + 关键字原子 `Self` + wordMap（键含词形，`wordKey`）+ 14 层 opTable） | `src/biuc/exp.hpp` |
| 原子词表键 `{类型, 子类型, 词形}`（空词形 = 通配、精确优先）与 `Expression::parseWord` 查表 | `src/biuc/parser.hpp`（`wordKey` / `Expression`） |
| 装配入口：`CompileContext` ctor（`commonExp->rule` = `builtin/expression-stmt` 赋值后调用） | `src/biuc/compile.hpp` |
| 装配复刻（测试夹具，与 compile.hpp 同步纪律；宏/CommonExp 两测试文件共用） | `test/grammar_test_util.hpp` `makeStandardBlock` |
| 文法测试组（原子 / SubExp / 优先级与结合性 / Member / FuncCall / Index / TypeSpec / FuncType / PreUnary / await 与 Range / 比较与 is / 链式后缀 / 失败锁定 / 关键字词法） | `test/common_exp_test.cpp` `TEST_CASE("CommonExp.*", "[CommonExp]")`（14 个用例，自 macro_test.cpp 拆分迁出） |
| 表达式语句可用性（`foo` / `123` / 字符串 → `builtin/expression-stmt`；失败句收窄） | `test/macro_test.cpp` `Macro_Block.ExpressionStmt` / `Macro_Block.BlockParseFailed` |
| `builtin.Operator` 枚举：closure 变量 15 项、符号表 **22 项**按序（…`Compare`、`Hash`）、索引表 **16 项**、成员符号 type/backref、成员不进 closure | `src/biu_rt/builtin.c` init 入口；`test/builtin_test.cpp` `Builtin.OperatorSymbols` / `Builtin.ClosureVariables`；`test/type_sys_test.cpp` `TypeSys.CallOpHash` |
