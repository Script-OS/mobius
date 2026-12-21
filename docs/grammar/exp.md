# Mobius 一般表达式语法（commonExp）文法参考

## 1. 定位与设计意图

`commonExp` 是语言的一般表达式语法：**语句层面的表达式**（`builtin/expression-stmt` 语句的根节点，见 [parser.md](parser.md) §8），与宏文法内的 `<macro_exp>`（[macro.md](macro.md) §2.6，仅用于宏语句）相对——后者是宏专用表达式，前者覆盖语言常规运算（算术 / 位 / 移位 / 比较 / 逻辑 / 访问 / 调用 / 类型特化 / 函数类型描述 / 范围等）。

本轮（轮次 I）只定义**文法层**：`commonExp` 装配为完整 14 层优先级表（优先级 0–13）+ 操作数原子，`builtin/expression-stmt` 由「不可用」转为可用。**求值 lowering 已实现子集**（§9：表达式语句 → `$IR/exp` → 栈式 runtime 调用）；仍留空的是 await 异步协议、`Range` 类型定义与 `FuncCall` / `TypeSpec` 的实参元组装配；`builtin.Str` 已实现（见 [runtime/string.md](../runtime/string.md)）；`builtin.Int` 的表示、构造与全部数值运算符已实现（见 [runtime/bigint.md](../runtime/bigint.md)）；`builtin.Float` 的 binary64 算术 / 比较 / 双向 Convert 已实现（见 [runtime/float.md](../runtime/float.md)）；`builtin.List` 的泛型容器、Index ref 与迭代器已实现（见 [runtime/list.md](../runtime/list.md)）；**运算符重载的 runtime 侧数据模型与分派链路已实现**（`__op_table` + `biu_call_op`，见 §5.2.2 与 §6.1），**比较协议求值已实现**（六个比较符 → `Compare` → True/False，见 §5.2）；用户类的 `__op_table` 由 `@op` 生成，`builtin.Int` 的 14 个原生项 + Convert→Float 由 builtin init 直接装配；Float 字面量由 `irLowerFloat` 构造；前端侧求值 lowering 的覆盖矩阵见 §9.3。

设计要点：

1. **部分运算符允许用户定义实现**（运算符重载）：文法层把这些运算符标为「可用户定义」并登记进 `builtin.Operator` 枚举（§5）；可重载运算符的最终实现会在语言内转换为**一次类方法调用**——runtime 侧的数据模型与分派链路已实现（`__op_table` + `biu_call_op`，见 §5.2.2），剩余留空项见 §6.1。
2. **比较运算符统一经比较协议重载**：`<`/`<=`/`>`/`>=`/`==`/`!=` 六个比较运算符本身不逐一重载，而是重载符号 `Compare` 同时实现全部比较（§5.2）。
3. **文法可配置**：`commonExp` 由 `src/biuc/exp.hpp` 的 `initCommonExp` 装配（wordMap + 词形关键字 + 14 层 opTable），与 `builtin/macro_exp`（`macro.hpp`）共享 [parser.md](parser.md) 所述的解析引擎，**优先级表与折叠算法不改动**。唯一的引擎扩展是原子词表的键：由 `{类型, 子类型}` 泛化为 `{类型, 子类型, 词形}`（空词形 = 通配），以支持「词形相同即同一原子」的关键字原子 `Self` / `self`（§4）——关键字共用同一 subtype，只按 subtype 登记无法把 `Self`、`self` 与 `not` 等词形运算符区分开。

## 2. 文法记号

规格中的终结符记号含义（词法层，见 [tokenizer.md](tokenizer.md)）：

- `Symbol('…')`：一个符号 token，data 恰为括号内的词形（`(`、`)`、`{`、`}`、`[`、`]`、`.`、`,`、`=`、`->`、`-`、`~`、`*`、`/`、`%`、`+`、`<<`、`>>`、`&`、`^`、`|`、`<`、`<=`、`>`、`>=`、`==`、`!=`、`:`…）。
- `Keyword('…')`：一个关键字 token（词法 Word subtype = 关键字），词形为 `not` / `is` / `and` / `xor` / `or` / `await` / `Self` / `self`。
- `Identifier()`：标识符 token（词法 Word subtype = 标识符）。关键字入保留词表后**不可再作标识符**。
- `Int()` / `Float()` / `Str()`：整数 / 浮点 / 字符串字面量 token。
- `(x)*`：x 重复 0 次或多次；`x?`：x 出现 0 或 1 次；`x / y`：x 与 y 二选一（交替）；`+`（中缀）：顺序连接。
- 文法记号中的 `commonExp` 递归引用自身。

**词法依赖**：`->`、`<<`、`>>`、`<=`、`>=`、`==`、`!=` 均由 tokenizer 的符号正则保证为**单个符号 token**（data 唯一匹配，无多字符歧义）；`~` 是单字符符号 token。词形运算符 `not` / `is` / `and` / `xor` / `or` / `await` 必须入 keywordSet（词法分类为关键字 subtype），否则会被 `commonExp` 的标识符原子规则当作变量名吞掉、永不进入运算符扫描——这 6 个词因此是语言保留字。关键字原子 `Self` 与小写 `self`（§4）同样必须入 keywordSet：入表后它们才以关键字 subtype 出现，从而只能命中 `wordMap` 中按词形精确登记的原子的对应项，而不是标识符原子；二者因此也是保留字（不可作标识符 / 成员名 / 具名实参名）。

## 3. 运算符总表（优先级 0–13）

「优先级」直接映射为解析引擎 `opTable` 的下标（下标 0 = 最高优先级）。类别映射引擎 `OpType`：`VarLike`（无左操作数时尝试）/ `PostUnary`（后缀，需左操作数）/ `PreUnary`（前缀）/ `Binary`（中缀，同层左结合）。AST `subId` 为 `CommonExpId`（`src/biuc/exp.hpp`）同名枚举值。

「运算规则实现可用户定义」列的枚举值名与重载函数参数数（不含 self）在 §5 登记；比较运算符标「经 Compare 协议」（§5.2）。

### 层 0（VarLike）

| 规则名 | 类别 | 子规则 | 优先级 | 用途 | 运算规则实现可用户定义 |
|---|---|---|---|---|---|
| 子表达式 `SubExp` | VarLike | `Symbol('(') + commonExp + Symbol(')')` | 0 | 一般的括号表达式 | 否 |
| List 字面量 `ListLiteral` | VarLike | `Symbol('[') + (commonExp + (Symbol(',') + commonExp)* + Symbol(',')?)? + Symbol(']')` | 0 | 构造 `List{Any}` | 否 |
| Dict 字面量 `DictLiteral` | VarLike | `Symbol('{') + dictItem + (Symbol(',') + dictItem)* + Symbol(',')? + Symbol('}')`，`dictItem = condExp + Symbol(':') + condExp` | 0 | 构造 `Dict{Any, Any}`；空/重复 key 非法 | 否 |
| Set 字面量 `SetLiteral` | VarLike | `Symbol('{') + condExp + (Symbol(',') + condExp)* + Symbol(',')? + Symbol('}')` | 0 | 非空，构造 `Set{Any}`；重复元素非法 | 否 |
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
| 整数 | `Int()` | 构造一个 `builtin.Int` 类型对象；`builtin.Int` 的**表示、构造与全部数值运算符**已实现（普通 class，唯一成员 `$impl`；载荷 = 带符号 limb 数 + 内联 `mp_limb_t` 数组；算术 / 比较 / 位运算 / 移位 / Hash 经 `__op_table` 14 个原生实现，见 [runtime/bigint.md](../runtime/bigint.md)），十进制**输出**仍留空（§6.3） |
| 浮点 | `Float()` | 构造一个 `builtin.Float` 实例：编译期按最近 binary64 舍入；溢出报错、下溢正常舍入；`_` 分隔符忽略（见 [tokenizer.md](tokenizer.md) §4） |
| 字符串 | `Str()` | 构造一个 `builtin.Str` 实例：编译期解码字面量、严格校验 UTF-8（见 [runtime/string.md](../runtime/string.md) §6） |
| 当前类型 | `Keyword('Self')` | 表示「当前类型」。用户 `def` 函数体内的表达式按当前函数对象的 Self 上下文解析为当前原始 class（`biu_self_type_value`，无上下文时回退占位符）；声明点、模块初始化、类预填充和默认值 thunk 仍构造无名 `TypeVar` 占位符（`biu_self_type_var`）。`Self` 约束的消解继续由调用协议承担（声明作用域用 `biu_resolve_param_constraint_envs`，旧单环境路径用 `biu_resolve_param_constraint_self` / `biu_fill_type_var`），见 §9.5 第 4 条 |
| 当前接收者 | `Keyword('self')` | 读取当前用户 `def` 函数对象自己的 `body[0]` self 槽（subId = `SelfReceiver`；`biu_callee_self`）。实例方法与 `__init__` 得到实例；类方法、`@op` 实现、普通函数和嵌套函数得到 `None`。它不读取 `self_type`，也不加入参数表 / 接口签名；模块初始化、类预填充和默认值 thunk 等无用户 `def` 函数体的上下文在生成期拒绝 |

### 4.1 浮点字面量

### 4.2 List / Dict / Set 字面量

- `[a, b]` / `[a, b,]` / `[]`：List 字面量，元素为完整 `commonExp`；类型固定 `List{Any}`。
- `{a: b, c: d}` / `{a: b,}`：**非空** Dict 字面量；每项 `condExp ':' condExp`（去掉 Range 层，裸 `:` 只作分隔符），类型固定 `Dict{Any, Any}`；重复 key 在构造时置错，不再后值覆盖。空 `{}` 不再合法。
- `{a, b}` / `{a}`：**非空** Set 字面量，文法为 `'{' condExp (',' condExp)* (','?) '}'`；元素使用 `condExp`，顶层 `:` 不得作为元素，类型固定 `Set{Any}`；重复元素置错，空 `{}` 不合法。`Set{}()` / `Set{T}()` 仍是空集合构造器，不是字面量。
- 花括号字面量消歧（表达式首部）：

| 输入 | 结果 |
|---|---|
| `{}` | 解析失败 |
| `{a}` | SetLiteral（单元素） |
| `{a,b}` | SetLiteral |
| `{a:b}` | DictLiteral |
| `{a -> b}` | FuncType |
| `{ -> b}` | FuncType（空参数） |
| `C{...}` | TypeSpec（有左值的后缀） |

  判别顺序：顶层 `->` → FuncType；否则顶层 `:` → 非空 DictLiteral；否则非空 SetLiteral。`{a:b,c}` 因 Set 元素不允许顶层冒号而失败；`{a}` 从旧的解析错误变为合法的单元素 Set。
- `[` 在表达式首部为 ListLiteral，左值后仍是 Index；`{...}` 无左值时按上表消歧，有左值时仍是 TypeSpec。`Set{}()` / `Dict{}()` 仍是构造器。
- Set 字面量逐项从左到右求值并调用 Set insert；`Set` 的运行期类型、方法和运算符见 [runtime/set.md](../runtime/set.md)。

`Float()` 使用固定十进制正则（见 [tokenizer.md](tokenizer.md) §4 `FloatRE`）：`1.5`、`1.`、`.5`、`1e3`、`1E-3`、`1_000.5`、`1e1_0` 合法；前导 `+`、`e+3`、十六进制、类型后缀不合法。Float token 本身没有符号，`-1.5` 解析为 `Neg(Float 1.5)`。字面量到 `builtin.Float` 的转换在编译期完成：去掉 `_`、按最近 binary64 舍入；溢出（如 `1e999`）编译错误，下溢（如 `1e-400`）正常舍入到 0/subnormal。

原子词表 `Expression::wordMap` 的键为 `{token 类型, 子类型, 词形}`：词形留空 = 通配（变量 / 整数 / 浮点 / 字符串），给出词形 = 精确匹配（关键字原子 `Self` 与 `self`）。之所以需要词形这一维：全部关键字共享同一 subtype（`KeywordTokenId`），只按 `{类型, 子类型}` 登记会把 `not` / `is` / `and` / `xor` / `or` / `await` / `macro` / `pass` / `import` 一并当作关键字原子，并吞掉它们本应进入的运算符扫描。查表时**精确词形优先、其次通配**（见 [parser.md](parser.md) §7）。

> 关键词（`not` / `is` / `and` / `xor` / `or` / `await` / `Self` / `self`）词法分类为关键字，不匹配标识符原子，也不可作成员名（`.` 后要求标识符）或具名实参名（`namedValue` 的 named 分支要求标识符）。

## 5. builtin.Operator 枚举（runtime 实体）

`builtin.Operator` 是 runtime 中的**枚举类型对象**（builtin module 的第 15 个 closure 变量；对象形态与 `builtin.Bool` 同构：type → `builtin.Enum`、extendType = `BIU_ENUM_EXTEND_TYPE`、body[0] = 完整类型名、body[1] = 符号表，见 [builtin.md](../builtin.md) §3）。符号表 23 项，表达**全部可重载运算符**。成员符号仅经枚举符号表访问（`builtin.Operator.<名>`，type → `builtin.Symbol`、body[1] = Operator），**不进 closure 变量**——与 `Bool` 的 `False`/`True`（可作字面量引用的值、进 closure）不同，Operator 成员是运算符名。

> **`Hash` 与 `Convert` 是没有语法形式的成员**：它们只用于运算符重载，`commonExp` 中没有对应词形、没有优先级层、没有 AST 节点——**不属于 `commonExp`、不参与运算优先级排序**（§6.1）。`Hash` 由 `biu_call_op` 显式分派；`Convert` 需要目标类型，只能经 `biu_call_convert` / `builtin.convert` 求值（§5.3）。表格中它们的「对应运算符」一栏因此标注为无语法形式。

### 5.1 23 个成员（表序即枚举符号表序）

| # | 枚举值名 | 对应运算符 | 重载函数参数数量（不含 self，= 操作数个数） | 重载索引槽位（`__op_table` 下标） | 操作数个数（`arity`） | 位置 / 索引枚举 |
|---|---|---|---|---|---|---|
| 1 | `Index` | `a[...]` 下标访问 | 2 | 0 | 2 | `BIU_OP_POS_INDEX` / `BIU_OP_IDX_INDEX` |
| 2 | `Neg` | `-a` 一元负号 | 1 | 1 | 1 | `BIU_OP_POS_NEG` / `BIU_OP_IDX_NEG` |
| 3 | `LogicNot` | `not a` 逻辑非 | 1 | 2 | 1 | `BIU_OP_POS_LOGIC_NOT` / `BIU_OP_IDX_LOGIC_NOT` |
| 4 | `BitNot` | `~a` 按位取反 | 1 | 3 | 1 | `BIU_OP_POS_BIT_NOT` / `BIU_OP_IDX_BIT_NOT` |
| 5 | `Mul` | `a * b` | 2 | 4 | 2 | `BIU_OP_POS_MUL` / `BIU_OP_IDX_MUL` |
| 6 | `Div` | `a / b` | 2 | 5 | 2 | `BIU_OP_POS_DIV` / `BIU_OP_IDX_DIV` |
| 7 | `Mod` | `a % b` | 2 | 6 | 2 | `BIU_OP_POS_MOD` / `BIU_OP_IDX_MOD` |
| 8 | `Add` | `a + b` | 2 | 7 | 2 | `BIU_OP_POS_ADD` / `BIU_OP_IDX_ADD` |
| 9 | `Sub` | `a - b` | 2 | 8 | 2 | `BIU_OP_POS_SUB` / `BIU_OP_IDX_SUB` |
| 10 | `ShiftLeft` | `a << b` | 2 | 9 | 2 | `BIU_OP_POS_SHIFT_LEFT` / `BIU_OP_IDX_SHIFT_LEFT` |
| 11 | `ShiftRight` | `a >> b` | 2 | 10 | 2 | `BIU_OP_POS_SHIFT_RIGHT` / `BIU_OP_IDX_SHIFT_RIGHT` |
| 12 | `BitAnd` | `a & b` | 2 | 11 | 2 | `BIU_OP_POS_BIT_AND` / `BIU_OP_IDX_BIT_AND` |
| 13 | `BitXor` | `a ^ b` | 2 | 12 | 2 | `BIU_OP_POS_BIT_XOR` / `BIU_OP_IDX_BIT_XOR` |
| 14 | `BitOr` | `a \| b` | 2 | 13 | 2 | `BIU_OP_POS_BIT_OR` / `BIU_OP_IDX_BIT_OR` |
| 15 | `LT` | `a < b` | 经 Compare 协议（§5.2） | — | — | `BIU_OP_POS_LT` / — |
| 16 | `LE` | `a <= b` | 经 Compare 协议（§5.2） | — | — | `BIU_OP_POS_LE` / — |
| 17 | `GT` | `a > b` | 经 Compare 协议（§5.2） | — | — | `BIU_OP_POS_GT` / — |
| 18 | `GE` | `a >= b` | 经 Compare 协议（§5.2） | — | — | `BIU_OP_POS_GE` / — |
| 19 | `EQ` | `a == b` | 经 Compare 协议（§5.2） | — | — | `BIU_OP_POS_EQ` / — |
| 20 | `NEQ` | `a != b` | 经 Compare 协议（§5.2） | — | — | `BIU_OP_POS_NEQ` / — |
| 21 | `Compare` | 比较协议符号（§5.2） | 2 | 14 | 2 | `BIU_OP_POS_COMPARE` / `BIU_OP_IDX_COMPARE` |
| 22 | `Hash` | （**无语法形式**；仅运算符重载） | 1 | 15 | 1 | `BIU_OP_POS_HASH` / `BIU_OP_IDX_HASH` |
| 23 | `Convert` | （**无语法形式**；仅运算符重载，按目标类型分派，§5.3） | 1 | 16 | 1 | `BIU_OP_POS_CONVERT` / `BIU_OP_IDX_CONVERT` |

位置与索引两套编号都由 `src/biu_rt/op_enum.h` 的 `biu_op_pos` / `biu_op_index` 定义（零依赖头，运行时与前端代码生成共用，见 §9.4），表中「位置 / 索引枚举」列即写代码时该用的名字。

`builtin.Set` 在上述 14 个可重载二元槽中额外占用 `BitAnd` / `BitOr` / `BitXor` / `Sub`，分别实现交集 / 并集 / 对称差 / 差集；不新增文法或运算符槽。语言层仍按左操作数类分派，非 Set 的 `-` / `&` / `|` / `^` 走各自既有实现。

**builtin.Bool 的 `not` 特判**：`builtin.Bool` 是枚举，没有类成员表或 `__op_table`；`biu_call_op_at` 在查表前对 `LogicNot` 的左操作数做身份判定，恰为 `True` 锚点返回 `False`、恰为 `False` 锚点返回 `True`。该特判不改变其它值的分派：`builtin.Int` 的 `LogicNot` 仍未实现（`not 1` 失败），用户类的 `@op(Operator.LogicNot)` 仍按 `__op_table` 匹配。`Bool` 的 `Compare` 与 `Hash` 仍留空；`True == True` / `True != False` 因无匹配 Compare 而按对象身份回退成功，把 `Bool` 用作容器键仍失败。

即：**14 个直接可重载运算符**（Index/Neg/LogicNot/BitNot/Mul/Div/Mod/Add/Sub/ShiftLeft/ShiftRight/BitAnd/BitXor/BitOr）+ **六个比较运算符符号**（LT/LE/GT/GE/EQ/NEQ，语言内统一经 Compare 协议重载，见下）+ **Compare** + **`Hash`** + **`Convert`**（后两者仅重载、无 `commonExp` 语法；Convert 按目标类型分派），共 23。

**重载索引槽位**：runtime 的 `biu_op_index_table`（`src/biu_rt/type_sys.c`，[type_sys.md](../type_sys.md) §5.2.1）把上表 **17 项**（14 个直接可重载运算符 + `Compare` + `Hash` + `Convert`）映射到连续索引 `0..16`，该索引即 class `__op_table`（`body[6]`）的下标（因此 `BIU_OP_COUNT`（`biu_op_index` 的上界成员）= 17）；六个比较符号**不占槽位**（`biu_op_index_of_symbol` 返回 `-1`），因为它们的重载统一表达为 `Compare`。`arity` = 操作数个数：`1` 表示单操作数运算符（`Neg`/`LogicNot`/`BitNot`/`Hash`/`Convert`，其 `op_impl_list` 中右操作数类型必须为 `None`；`Convert` 的左槽是目标类型，见 §5.3），`2` 为双操作数。**索引槽位与「是否参与优先级排序」无关**：`Hash` 有槽位但不属于 `commonExp`（§6.1），优先级表与 `CommonExpId` 均不含它。

> **签名即操作数表**：重载实现的参数表就是操作数表——二元运算符 2 个参数（左、右操作数），一元 1 个参数（被操作对象），与 `arity` 相同，**不额外占一个 self 参数**。runtime 侧的 `biu_call_op` 即按此形态装配实参，并把实现当作**类方法**调用（Self 上下文 = 承载实现的类，不指向操作数实例、分派也不改写 self / Self 上下文槽），见 [type_sys.md](../type_sys.md) §5.2.2。参数描述 / 类型特化实参中的「当前类型」约束以关键字原子 `Self` 书写（§4）：runtime 侧即不带名字的 `type_var`，由 `biu_call` 从被调条目的 Self 上下文槽（无则 self 槽）消解。

### 5.2 比较协议 Compare

- 定义运算符号 `Compare`，通过重载这个运算符**同时实现所有比较运算**（`<`/`<=`/`>`/`>=`/`==`/`!=` 六者均不单独重载）。
- 重载函数参数数量（不含 self）：**2**（即签名形如 `Compare(left, right)`，其中 `left` 为承载侧、`right` 为另一操作数；按类方法调用，Self 上下文 = 承载实现的类，见 §6.1）。
- **返回值要求必须是 `builtin.Int` 类型**：负值表示左操作数小于右操作数；正值表示左操作数大于右操作数；0 表示相等。
- **求值语义已实现**：六个比较运算符的 runtime 入口是 ops 组件的 `biu_compare(ctx, op, left, right)`（详见 [type_sys.md](../type_sys.md) §5.2 与 [runtime.md](../runtime/runtime.md) §2）——识别 `op`（六个比较符号之一）→ 经 `ctx->builtins` 解析 `builtin.Operator.Compare` → `biu_call_op` 分派（§6.1 的类方法调用形态）→ 结果须为 `builtin.Int`，判定量取其载荷 `size` 的**符号**（**无需大整数算术**，见 [runtime/bigint.md](../runtime/bigint.md) §3）→ 映射为 `builtin.Bool.True` / `False` 并返回（`LT:<0`、`LE:≤0`、`GT:>0`、`GE:≥0`、`EQ:==0`、`NEQ:!=0`）。`Compare` 自身与其余运算符符号不受理（六个比较符号不占索引，`biu_call_op` 对它们直接报错）。
- **`==`/`!=` 的身份回退**：`biu_compare` 对 `EQ`/`NEQ` 先用 `biu_op_has_impl` 只查询 Compare 是否可匹配（不调用实现）。任一操作数为 `None`，或两侧都无可匹配 Compare 实现时，按解包接口视图后的对象身份判定（同一对象相等、不同对象不等，不按内容比较）；匹配到 Compare 后调用实现并传播其结果 / 错误，匹配后失败不回退。`LT`/`LE`/`GT`/`GE` 仍要求可匹配的 Compare，无匹配或操作数为 `None` 时置错。

### 5.3 转换协议 Convert

- `Convert` 只存在于 `builtin.Operator`（位置 22、`__op_table` 索引 16、arity 1），`commonExp` 中没有词形 / 优先级 / AST 节点。
- 重载声明：`@op(Operator.Convert)` 只能用于**源类型**类体中的 `def`，恰好 1 个参数且约束为 `Self`（被转换对象）；**声明的返回类型即目标类型**。例如：

  ```
  class A:
      @op(Operator.Convert)
      def to_b(x: Self) -> B:
          ...
  ```

- 注册布局：`A.__op_table[Convert]` 的每组为 `(目标类型, None, 实现)`（左槽是目标类型，不是左操作数；右槽保持 `None`）。
- 求值入口：`biu_call_convert(ctx, obj, target)` 或内建函数 `convert(obj, type)`（默认可见）。只有一个位置操作数 `obj`；目标类型是分派键，不是操作数。
- 匹配：在 `obj` 所属类的 Convert 表中按**目标类型精确相等**匹配（同一类型对象或互相扩展；其中结构相同的 `type_spec` 按 [type_sys.md](../type_sys.md) §7.2 的结构等价规则判定，class 仍按身份；基类 / 子类关系不匹配），同目标多实现时逆序优先（后登记者优先）。
- **无隐式恒等回退**：即使 `obj` 已满足目标类型，也必须存在显式 Convert 重载；没有匹配 → 运行期错误。`biu_call_op_at` / `biu_call_op` 不携带目标类型，对 `Convert` 一律置错（唯一入口是上述转换入口）。
- 实现按类方法调用（Self 上下文 = 源类，`obj` 作为唯一位置实参）；结果必须满足目标类型，否则运行期错误。

## 6. 留空项（待后续轮次）

1. **运算符重载原理**：可重载运算符（§5.1 前 14 个 + Compare + Hash + Convert）由用户定义实现。runtime 侧的**数据模型**（class `__op_table`（`body[6]`，17 槽）+ 每槽的 `op_impl_list`，规则见 [type_sys.md](../type_sys.md) §5.2.1）与**分派/求值链路**（`biu_call_op`：查表 → 逆序匹配 → 一次类方法调用，操作数作位置实参，见 [type_sys.md](../type_sys.md) §5.2.2）均已实现；六个比较符的求值入口 `biu_compare` 亦已实现（§5.2）。**重载声明**由内置装饰器 `@op(Operator.<名>)` 书写（[class.md](class.md) §6.3），生成端经 `biu_op_impl_add` 写入 `__op_table`——因此 `op_impl_list` 的生成已落地。`builtin.Int` 自身已由 builtin init 装配 14 个原生运算符实现（算术 6 + 位运算 6 + `Compare` + `Hash`）+ Convert→Float（[runtime/bigint.md](../runtime/bigint.md) §2.1）。
2. **await 异步协议**：`await` 是异步协议的一部分；协议本身暂未定义，本轮仅文法占位。
3. **builtin.Int / builtin.Str / builtin.Range**：操作数原子与 `Range` 运算符指向的类型对象。`builtin.Int` 的**表示、构造与全部数值运算符已实现**（普通 class + `$impl` 载荷 + 构造原语 + `__op_table` 14 个原生实现，见 [runtime/bigint.md](../runtime/bigint.md)）；`builtin.Str` 的 UTF-8 载荷、方法、Add/Compare/Hash 与只读迭代器已实现（见 [runtime/string.md](../runtime/string.md)）；`builtin.Float` 的 binary64 算术 / 比较 / Int↔Float 转换已实现（见 [runtime/float.md](../runtime/float.md)）；`builtin.List` 的泛型容器 / Index ref / 迭代器已实现（见 [runtime/list.md](../runtime/list.md)）；仍留空的是 Int 十进制**输出**、Int 的 `Index` / `LogicNot` 重载与 `builtin.Range` 的类型定义。
4. **语义求值**：运算符求值与比较协议推导已由 runtime 侧承接（`biu_call_op` / `biu_compare`），**前端 / 代码生成侧的求值 lowering 已实现 39/41 个节点**（其中 `Ref` 是 ref 表达式组件节点，见 [ref.md](ref.md)）（§9：全部原子与后缀、三个一元、10 个二元、六个比较符、`Self` / `SelfReceiver` / `FuncType` / `FuncCall` / `TypeSpec` / `is` / `and` / `xor` / `or` → 栈式 runtime 调用）；仍未实现：`await`（异步协议未定义）、`:`（Range，`builtin.Range` 未定义）；另有语法允许但语义留空的形态（多下标访问、`TypeSpec` 具名类型实参）；`and`/`or` **已短路**（§9.5）。赋值语句已落地（`=` 非 commonExp 运算符，属语句层，见 [assign.md](assign.md)）。覆盖矩阵与生成序列见 §9。
5. **`Self` 原子的语义化**：**已实现**——文法层可书写 `Self`（§4，AST `subId = CommonExpId::Self`）。用户 `def` 函数体内的表达式求值按当前函数对象的 Self 上下文解析为当前原始 class（`biu_self_type_value`，无上下文时回退无名 `TypeVar`）；声明点约束、模块 init、类预填充和默认值 thunk 仍构造无名占位符（`biu_self_type_var`）。`Self` 的约束消解继续由 `biu_call` / `biu_resolve_param_constraint_envs` / 旧单环境 `biu_resolve_param_constraint_self` / `biu_fill_type_var` 承担。`Self` 作为**类型实参**（如 `G{Self}`）在方法体内会取当前原始 class，在外围类型特化中按占位符 / 约束规则消解；作为**参数约束**已随重载声明（`@op`）闭环（[class.md](class.md) §6.3）。
6. **`Hash` 运算符的重载闭环**：枚举值（位置 21）、`__op_table` 槽位（索引 15）、`arity = 1` 与 `biu_call_op` 分派链路均已就绪，重载声明可用 `@op(Operator.Hash)`（[class.md](class.md) §6.3）。**返回值协议已定义**：Hash 返回 `[0, 2^32)` 的非负 `builtin.Int`（MurmurHash3 x86_32，输入为「符号码 + 小端 limb 字节」规范编码，固定 seed 0；数学值相等 ⇒ 哈希相等，与容量 / 实例身份 / GC 周期无关；无跨架构契约）。`builtin.Int` 的实现已由 builtin init 装配。留空：**消费方接线**（`hash_map` 键哈希取低 32 位、对象哈希缓存等）。它**不属于 `commonExp`**，因此没有、也不会有词形 / 优先级 / AST 节点。

7. **`Convert` 运算符与 `builtin.convert`**：枚举值（位置 22、索引 16）、`@op(Operator.Convert)` 与 `biu_call_convert` / `convert(obj, type)` 已形成完整协议（§5.3）。已实现：`builtin.Int` ↔ `builtin.Float` 双向 Convert（[runtime/float.md](../runtime/float.md)）。留空：其它具体内置类型的 Convert 实现、隐式转换 / 转换链 / 转换缓存、子类对基类 Convert 表的 MRO 合并。

## 7. 已知解析限制（引擎忠实后果）

以下为解析引擎（[parser.md](parser.md) §8/§9 描述的 `Expression::parse` 单遍确定性匹配）的已知解析限制。除 `await` 作为二元右操作数的定向扩展（下列第 1 条）外，**不改引擎、不改优先级表**；需要时可加括号变通：

1. **`await`（层 12）保持低优先级，并可作为二元运算符的右操作数**：`await a + b` = `Await(Add(a, b))`；`a + await b` = `Add(a, Await(b))`；`a + await b + c` = `Add(a, Await(Add(b, c)))`（右操作数中的 await 继续包含其右侧的更高优先级运算）；`a : await b` = `Range(a, Await(b))`；`await not a` = `Await(LogicNot(a))`。解析器只对带有定向标记的前缀（当前仅 `await`）开放右操作数位置，`not` / `-` / `~` 的优先级与连续前缀限制不变。`await` 的求值仍未实现（§9.4）。
2. **连续 PreUnary 无操作数介入则失败**：`not not a`、`- -a`、`~~a` 均整体解析失败（第二个前缀到来时折叠需 ≥2 元素而失败），需写 `not (not a)` 等括号形式。
3. **and / xor / or 同层 11 → 同优先级左结合**：`a or b and c` = `And(Or(a, b), c)`（三者优先级相等，用户表原样）。比较符与 `is` 同理（层 9/10 左结合，`a == b == c` = `EQ(EQ(a, b), c)`）。
4. **`{` 的双重身份由上下文消歧**：无左操作数（表达式首部）→ 层 0 `FuncType`（`{… -> …}`）；有左操作数 → 层 1 `TypeSpec` 后缀。`x{1 -> 2}` 整体失败（FuncType 不能作后缀，`{…}` 内出现 `->` 时 TypeSpec 解析失败并整体复位）。
5. **namedValue 的 named 分支先试**：`a = 1` 类写法只有在 named 槽位（FuncCall / TypeSpec 的列表项）合法；`=` 不是 `commonExp` 运算符，普通表达式在 `=` 处截断失败——如 `a[x = 1]`（Index 列表是纯普通表达式）、`f((x) = 1)` 整体失败。赋值语句是**语句层**规则（[assign.md](assign.md) §1.1），不改变这一结论。
6. **列表分隔符必需与尾逗号**：`(x (',' x)* ','?)?` 形式的列表（FuncType / FuncCall / TypeSpec；**Index 取同一非空体 `x (',' x)* ','?`**，见 §5）中，**项间分隔逗号是必需的**、只有列表末尾允许一个可选尾逗号——装配为「首项 + `(',' 项)*` 重复 + 可选 `','`」，分隔符挂在**后一**元素上（`(',' 项)` 重复单元的首 token 是逗号），而非前一项的可选后缀。因此缺分隔符输入（`f(a b)`、`f(a, b c)`、`a[1 2]`、`x{a b}`、`{a b -> c}`、`f(a,, b)`）整体解析失败，不再被静默接受为多元素列表；尾逗号合法示例 `f(a, b,)`、`{a, -> b}`、`a[1, 2,]`。**空列表仅 FuncType / FuncCall / TypeSpec 允许**（`f()`、`x{}`、`{ -> c}` 经 SelectNode 空分支命中）；**Index 下标列表至少 1 项、不允许为空**——`a[]` / `a[ ]` 无首项，非空核心失败、外层 `]` 落空 → 整体解析失败。项 AST 为纯值，分隔逗号与尾逗号 token 均保留在 AST 中（分别位于 `(',' 项)*` 重复与末尾可选 `','` 节点），不丢失。
7. **关键字保留**：`not`/`is`/`and`/`xor`/`or`/`await` 六个词形运算符与关键字原子 `Self` / `self` 入保留词表后不可作标识符 / 成员名 / 具名实参名（`Self` / `self` 只能作为独立原子出现；`a.Self`、`a.self`、`f(Self = 1)`、`f(self = 1)` 整体解析失败）。

## 8. 实现与测试基准

| 项 | 参考 |
|---|---|
| 文法装配 `initCommonExp`（`CommonExpId` 枚举 + 6 个词形运算符关键字 + 关键字原子 `Self` / `self` + wordMap（键含词形，`wordKey`）+ 14 层 opTable） | `src/biuc/exp.hpp` |
| 原子词表键 `{类型, 子类型, 词形}`（空词形 = 通配、精确优先）与 `Expression::parseWord` 查表 | `src/biuc/parser.hpp`（`wordKey` / `Expression`） |
| 装配入口：`CompileContext` ctor（`commonExp->rule` = `builtin/expression-stmt` 赋值后调用） | `src/biuc/compile.hpp` |
| 装配复刻（测试夹具，与 compile.hpp 同步纪律；宏/CommonExp 两测试文件共用） | `test/grammar_test_util.hpp` `makeStandardBlock` |
| 文法测试组（原子 / SubExp / 优先级与结合性 / Member / FuncCall / Index / TypeSpec / FuncType / PreUnary / await（含右操作数）与 Range / 比较与 is / 链式后缀 / 失败锁定 / 关键字词法 / self） | `test/common_exp_test.cpp` `TEST_CASE("CommonExp.*", "[CommonExp]")`（15 个用例，自 macro_test.cpp 拆分迁出） |
| 表达式语句可用性（`foo` / `123` / 字符串 → `builtin/expression-stmt`；失败句收窄） | `test/macro_test.cpp` `Macro_Block.ExpressionStmt` / `Macro_Block.BlockParseFailed` |
| `builtin.Operator` 枚举：closure 变量 15 项、符号表 **23 项**按序（…`Compare`、`Hash`、`Convert`）、索引表 **17 项**、成员符号 type/backref、成员不进 closure | `src/biu_rt/builtin.c` init 入口；`test/builtin_test.cpp` `Builtin.OperatorSymbols` / `Builtin.ClosureVariables`；`test/type_sys_test.cpp` `TypeSys.CallOpHash` |
| 求值 lowering：`$IR/exp` 转换规则（`initExpStmtTransforms`，含 VarLike 节点规整 `normalizeCommonExpVarLike`） | `src/biuc/exp.hpp`；装配入口 `src/biuc/compile.hpp`（`builtin/pass` 之后注册） |
| 求值 lowering：峰值 `irExpPeak` / 栈式降级 `irLowerExp` / `irExpTable` / `$IR/exp` handler | `src/biuc/mlir_exp.hpp`；语句调用点 `src/biuc/mlir_gen.hpp`（`irGenerateFunc` 的帧生命周期 + `irGenerateExp`） |
| 帧原语与运算符符号按位置直取（`biu_frame_current/enter/leave/push/read/pop`、`biu_op_symbol_at`） | `src/biu_rt/ops.h` §8 / `ops.c` |
| 求值支撑原语（`biu_tuple_new/set`、`biu_self_type_var`、`biu_self_type_value`、`biu_func_type_new`、`biu_invoke`、`biu_bool_is_type/and/or/xor`、短路的 `biu_bool_test/normalize`） | `src/biu_rt/ops.h` §9 / `ops.c`（`biu_type_spec` 复用 type_sys） |
| 求值 lowering 测试组（原语 / MLIR 结构 / 编译期错误 / JIT 执行） | `test/exp_lowering_test.cpp` `TEST_CASE("ExpLowering.*", "[ExpLowering]")`（52 个用例，其中 7 个带 `[ref]`） |
| `$IR/exp` 转换（仅语句层；表达式子树不拆 $IR） | `test/compile_test.cpp` `Compile.ExpressionStmtToIrExp` |
| 示例程序 | `grammar_test/exp/`（`demo_int` / `demo_nested` / `demo_group` / `demo_compare` / `demo_var_member` / `demo_stmts` / `demo_self` / `demo_func_type` / `demo_func_call` / `demo_type_spec` / `demo_is` / `demo_logic` / `demo_bigint` / `demo_builtin_default` / `demo_let` / `demo_const`） |

## 9. 求值 lowering（栈式）

表达式语句的求值走**栈式**降级：`commonExp` 表达式树 → `$IR/exp` → 一串 runtime 调用，**每个中间结果都 push 进当前函数栈帧的临时槽、消费后 pop**。这就是栈帧的原始含义——函数调用期间的临时对象存储（[runtime/layout.md](../runtime/layout.md) §2.5）。

### 9.1 为什么必须落进帧

MLIR / LLVM 的 SSA 值**不是 GC 根**。求值过程中会新建 GC 对象（`builtin.Int` 实例、成员读取结果、运算符结果），若它们只被 SSA 寄存器持有，一次显式 `GCCollect` 就能把它们回收。写进帧槽后，它们随「pin 的底部帧 → 帧链」（[layout.md](../runtime/layout.md) §2.4）可达，与模块变量享受同一条可达性保证。**帧容量仍按规范在编译期规划**（`layout.md` §2.2「变量数量 + 临时对象峰值 + 3 个固定头槽位」），故槽号是编译期常量（生成代码里是 i64 立即量），运行期只做边界校验、不扩容。

### 9.2 IR 形状与帧生命周期

`builtin/expression-stmt` 的 `SyntaxConvert` 规则（`exp.hpp` `initExpStmtTransforms`）把**语句层**节点（直接挂在 `builtin/commonBlock` 下者）就地替换为 `$IR/exp`：`subNodes[0]` = 原表达式根（**不做表达式层的 `$IR` 拆分**——表达式节点的 `subId` 已是 `CommonExpId`，运算符身份在文法层即确定）。表达式内部节点与语句节点共用同一 `RuleKey`，靠父节点区分；转换时顺带**规整 VarLike 节点**（§9.5）。

`irGenerateFunc`（`mlir_gen.hpp`）为每个 `$IR/func` 生成：

```
%prev  = llvm.call @biu_frame_current(%ctx)          ; 存下调用方帧
%frame = llvm.call @biu_frame_enter(%ctx, <peak>)    ; 建帧 + 挂链 + 切 ctx->callerFrame
...    (语句降级)
        llvm.call @biu_frame_leave(%ctx, %prev)      ; 断链 + 还原 ctx->callerFrame
        func.return %callee
```

`<peak>` = 该承载 block 内**各表达式语句峰值的最大值**（`irExpPeakOfBlock`，`import` / `pass` 贡献 0）。这是 `layout.md` §2.1 的「入口建帧 / 出口断链」协议首次由代码生成真正执行。

### 9.3 槽位纪律与覆盖矩阵

**单一不变量**：`irLowerExp(node)` 进入时 `stack.depth == d`，返回时结果位于槽 `d`、`stack.depth == d+1`；槽号 = `d`（帧内偏移，运行期加 `BIU_FRAME_VAR_BASE`）。峰值按同一规则推导，二者在 `mlir_exp.hpp` 中同步维护：

| 节点 | 峰值 | 生成序列 |
|---|---|---|
| `Var`（标识符） | 1 | **编译期词法作用域解析**（§9.8）→ 按位置直取：帧变量 `biu_frame_read(frame, frameVarBase+i)` / 作用域变量 `biu_callee_closure` (+ `biu_closure_parent` × depth) + `biu_closure_var_at(i)` / `builtin` 变量 `biu_builtin_var_at(i)` → push `d`。**不生成名字常量、不调用 `biu_get`** |
| `Int`（十进制字面量） | 1 | `_` 分隔符忽略 → 装得进 i64 走 `biu_int_from_i64(ctx, <i64>)`，否则走 `biu_int_from_decimal(ctx, <数字串>, len)`（任意精度）；→ push `d` |
| `SubExp`（`(expr)`） | `peak(inner)` | 透传：结果仍落 `d`，不占额外槽 |
| `Member`（`.名`） | `peak(base)` | base@`d` → `biu_get(base, <名 bytes>)` → 覆写 `d` |
| `Neg` / `LogicNot` / `BitNot` | `peak(operand)` | operand@`d` → `biu_call_op_at(ctx, BIU_OP_IDX_<OP>, slot d, NULL)` → 覆写 `d` |
| `Index`（`a[i]`） | `max(peak(a), 1 + peak(i))` | 对象@`d`、下标@`d+1` → `biu_call_op_at(ctx, BIU_OP_IDX_INDEX, slot d, slot d+1)` → 覆写 `d`、pop `d+1` |
| 二元 `Mul` `Div` `Mod` `Add` `Sub` `ShiftLeft` `ShiftRight` `BitAnd` `BitXor` `BitOr` | `max(peak(l), 1 + peak(r))` | 左@`d`、右@`d+1` → `biu_call_op_at(ctx, <opIndex>, slot d, slot d+1)` → 覆写 `d`、pop `d+1`（opIndex 是编译期常量，见 §9.4） |
| 六个比较符 `LT` `LE` `GT` `GE` `EQ` `NEQ` | 同二元 | 同二元，但**入口是 `biu_compare`**（比较协议，§5.2）：先 `biu_op_symbol_at(ctx, BIU_OP_POS_LT..NEQ)` 取符号量，再分派 |
| `Is`（`is`） | 同二元 | 左@`d`、右@`d+1` → `biu_bool_is_type(ctx, slot d, slot d+1)` → 覆写 `d`、pop `d+1` |
| `Xor` | 同二元 | 左@`d`、右@`d+1` → `biu_bool_xor` → 覆写 `d`、pop `d+1` |
| `And` / `Or` | 同二元 | **短路**（§9.5）：左@`d` → `biu_bool_test` 取 i1 条件 → **显式 CFG 分支**只在需要时求值右操作数并 `biu_bool_normalize` → 结果覆写 `d`、pop `d+1` |
| `Self` | 1 | 用户函数体内按 Self 上下文调用 `biu_self_type_value(ctx, calleeArg)`（无上下文回退占位符）；其它生成上下文调用 `biu_self_type_var(ctx)`；结果 push `d` |
| `self` | 1 | `biu_callee_self(ctx, calleeArg)` → push `d`（当前函数对象自身的 self 槽；NULL = None） |
| `FuncType`（`{ 参数… -> 返回 }`） | `Σ peak(参数) + 1 + peak(返回)` | 参数逐个求值累积 → `biu_tuple_new(n)` 装参数类型元组（占一槽、**立即入帧**）→ `biu_tuple_set` 逐项装填 → 返回类型求值（再占栈顶）→ `biu_func_type_new(ctx, 元组槽, 返回槽)` → 覆写 `d`、其余出栈 |
| `FuncCall`（`callee(实参…)`） | `peak(callee) + Σ peak(实参) + 1 (+1 具名)` | callee@`d` → 实参**按源码顺序**逐个求值累积（记录各自槽号）→ `biu_tuple_new(p)` 装位置实参元组（占一槽、立即入帧）→ 有具名实参时再 `biu_tuple_new(2k)` 装 (名字, 值) 对（再占一槽）→ `biu_invoke(ctx, callee, args, kwargs)` → 覆写 `d`、其余出栈 |
| `TypeSpec`（`callee{类型实参…}`） | 同 `FuncCall`（无具名实参） | 同上，但入口是 `biu_type_spec(ctx, callee, args)`（无 kwargs 槽） |
| `super(type, 实参…)`（**特殊形式**） | `peak(type) + Σ peak(实参) + 1` | callee 是**未定义**的裸标识符 `super` → **不求值 callee**、不构造函数对象：目标类型 → 槽 `d`、其余实参装位置元组 → `biu_super(ctx, calleeArg, type, args)`（`calleeArg` = 本函数对象）→ 覆写 `d`。具名实参 / 零实参 → 编译期错误（[class.md](class.md) §7.1） |
| 语句收尾（`$IR/exp`） | — | `biu_frame_pop(ctx, %frame, 0)`：丢弃语句值、释放槽（槽可被后续语句复用） |

例：`1 + 2 * 3`（峰值 3）→ push 0(1)、push 1(2)、push 2(3)、read 1/2 + `Mul` → push 1、pop 2、read 0/1 + `Add` → push 0、pop 1、pop 0。

**本轮覆盖矩阵**（未覆盖者在**编译期**抛 `表达式求值尚未实现：commonExp 节点 <名>（docs/grammar/exp.md §9 覆盖矩阵）`）：

- ✔ 已实现（**39 / 41**）：`Var`、`Int`、`Float`、`Str`、`ListLiteral`、`DictLiteral`、`SetLiteral`、`SubExp`、`Member`、`Index`（单下标）、`Self`、`SelfReceiver`、`FuncType`、`FuncCall`、`TypeSpec`、`Neg`/`LogicNot`/`BitNot`、`Mul`/`Div`/`Mod`/`Add`/`Sub`/`ShiftLeft`/`ShiftRight`/`BitAnd`/`BitXor`/`BitOr`、`LT`/`LE`/`GT`/`GE`/`EQ`/`NEQ`、`Is`、`And`/`Xor`/`Or`，以及 **`Ref`**（ref 表达式组件节点，[ref.md](ref.md)——它**不在** `commonExp` 的文法里，由 `ref.hpp` 的 `makeRefExp` 装配、`normalizeRefExp` 打上 `subId`）。
- 留空（附理由）：`Await`（异步协议未定义）、`Range`（`builtin.Range` 未定义）。
- 语法允许但语义留空（报错而非静默）：多下标访问、`TypeSpec` 的**具名类型实参**（`biu_type_spec` 无 kwargs 入口）——见 §9.7。

逐节点实现统一走 `irExpTable`（`CommonExpId` → handler）；新增 / 启用一个节点 = 表加一行 + 峰值公式加一个 case。

### 9.4 运算符符号量与错误

运算符在生成代码里**不再以名字表达**：`builtin.Operator` 的成员顺序是固定约定，生成的代码直接把**枚举位置**当编译期常量传给 runtime——

| 位置 | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 | 18 | 19 | 20 | 21 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 符号 | Index | Neg | LogicNot | BitNot | Mul | Div | Mod | Add | Sub | ShiftLeft | ShiftRight | BitAnd | BitXor | BitOr | LT | LE | GT | GE | EQ | NEQ | Compare | Hash |
| **位置枚举** `biu_op_pos` | INDEX | NEG | LOGIC_NOT | BIT_NOT | MUL | DIV | MOD | ADD | SUB | SHIFT_LEFT | SHIFT_RIGHT | BIT_AND | BIT_XOR | BIT_OR | LT | LE | GT | GE | EQ | NEQ | COMPARE | HASH |
| `__op_table` 索引 | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | — | — | — | — | — | — | 14 | 15 |
| **索引枚举** `biu_op_index` | IDX_INDEX | IDX_NEG | IDX_LOGIC_NOT | IDX_BIT_NOT | IDX_MUL | IDX_DIV | IDX_MOD | IDX_ADD | IDX_SUB | IDX_SHIFT_LEFT | IDX_SHIFT_RIGHT | IDX_BIT_AND | IDX_BIT_XOR | IDX_BIT_OR | — | — | — | — | — | — | IDX_COMPARE | IDX_HASH |

**这两套编号只有一个定义**：`src/biu_rt/op_enum.h` 的 `biu_op_pos`（`BIU_OP_POS_*`，上界 `BIU_OP_POS_COUNT` = 23）与 `biu_op_index`（`BIU_OP_IDX_*`，上界 `BIU_OP_COUNT` = 17）。该头**零依赖**（不 include 任何东西、无函数 / 宏 / extern 数据），因此运行时（C）与前端代码生成（C++，`src/biuc/mlir_exp.hpp` 经 `biuc_core` 的 `${src}` include 目录包含 `biu_rt/op_enum.h`）共用同一份，调用点不再出现裸数字；顺序表被改错会先在 `op_enum.h` 的 `static_assert`（23 / 17）上编译失败。

- `biu_op_symbol_at(ctx, biu_op_pos)` —— **一次索引 + 边界校验**，符号表由 `ctx->operatorSymbols` 缓存（builtin init 填充），没有任何名字遍历；六个比较符经它取到符号量后交 `biu_compare`（`BIU_OP_POS_LT`…`BIU_OP_POS_NEQ`）。
- `biu_call_op_at(ctx, biu_op_index, left, right)` —— 14 个可直接重载的运算符连符号量都不需要，按 `__op_table` 索引直接分派（`biu_call_op(ctx, op, …)` 是「先按符号求索引再委托」的兼容包装）。
- 非运算符的表达式节点在 `irExpTable` 里用哨兵 `BIU_OP_POS_COUNT` / `BIU_OP_COUNT`（越界值 = 「本节点没有运算符」）。
- 收益：模块里不再出现运算符名字的字符串常量与 `biu_bytes_new` 调用；每次运算符求值的 22 次全名比较 + 16 次闭包名比较 → 0。

`biu_call_op` / `biu_compare` 等运行期操作会置 `ctx->exception`；表达式 lowering 在每个可能失败的运行期操作后生成 `biu_exception_pending` 检查并立即转交当前异常目标，失败点之后的子表达式和实参不再执行。语句级运行期操作（如变量绑定 / 赋值写入）仍由各自的检查点或后续表达式 guard 传播，`try` 体在语句边界另保留兜底检查。典型例子：`1 + 2` 生成正确的分派调用；`builtin.Int` 的 `__op_table` 已由 builtin init 装配，分派可成功。

### 9.4.1 每个生成节点都带源码位置

求值 lowering 产出的每个 `llvm.call`（frame 原语、运算符分派、调用 / 特化 / 布尔原语 / 字面量构造）都带 `FileLineColLoc`，取自当前表达式的 AST 节点（`IrGenState::loc` 在 `irLowerExp` 入口按节点收窄）；`and` / `or` 的短路分支块与所在表达式同位置。函数本身的 Location 另带 `!DISubprogram`，因此 MLIR 能翻译出带行号的 DWARF——机制、补齐规则与验证方式见 [compile.md](../compile.md) §11。位置缺失的节点（手构 AST）退化为 `UnknownLoc`，不会产生 `:0:0`。

### 9.5 调用与类型构造的语义（`biu_invoke` / 真值化）

新节点的求值依赖 ops 组件的四组原语（`src/biu_rt/ops.h` §9），语义约定如下：

1. **`FuncCall` 的分派判据**：`biu_invoke(ctx, callee, args, kwargs)` —— `biu_class_of(callee) != NULL`（即 callee 是 class，或 raw 为 class 的类型特化对象）→ **`biu_new`（实例化）**；否则 → **`biu_call`（函数调用）**。这条判据与 `biu_new` / `biu_call` 各自的前置校验一致；将来若出现其它可调用种类（interface / type_exp）需在此扩展。`builtin.Int()` 因此是「实例化一个零值 Int」（`$impl` 由类预填充函数置零，[runtime/bigint.md](../runtime/bigint.md)）。
2. **实参元组的装配**：位置实参与具名实参都先求值到帧槽，再按记录的槽号装填（不要求源码顺序连续）；位置实参元组总是创建（`f()` → 长度 0 的元组），具名实参元组只在其非空时创建、否则传 NULL。**元组创建后立即 `biu_frame_push` 进帧槽**——之后创建的名字 `biu_bytes`、嵌套调用的中间对象即使分配，元组仍经帧可达（§9.1 的同一论点）。
3. **`FuncType` 产出的是「函数类型」而非「函数」**：`biu_func_type_new(ctx, 参数类型元组, 返回类型)` 建**无实现**的函数描述对象（`body[3]` 函数指针 NULL、`body[2]` 泛型特化描述 NULL、参数描述的名字槽 NULL＝参数无名）。因此函数类型表达式**不可直接调用**（`biu_call` 会报「函数指针缺失」）——函数类型 ≠ 函数实现。
4. **`Self` 的值与占位符**：用户 `def` 函数体内的 `Self` 由 `biu_self_type_value(ctx, calleeArg)` 按当前函数对象的 Self 上下文解析为当前原始 class；普通函数或无自身 Self 上下文的嵌套函数没有上下文，回退为新建的无名 `type_var`。声明点约束、模块 init、类预填充和默认值 thunk 仍由 `biu_self_type_var(ctx)` 每次新建不带名字的 `type_var`（[type_sys.md](../type_sys.md) §8.1 判定入口 `biu_is_self_type` 恒真）。占位符的**消解**仍由调用协议承担（`biu_resolve_param_constraint_envs` / 旧单环境 `biu_resolve_param_constraint_self` / `biu_fill_type_var`），表达式求值只负责交出当前 class 或占位符对象。
5. **`is` 与逻辑三符一律产出 `builtin.Bool` 符号量**：`biu_bool_is_type` / `biu_bool_and` / `biu_bool_or` / `biu_bool_xor`，返回 `builtin.Bool.True` / `False` **符号量对象**（不经 C `bool` 的返回 ABI）。
6. **逻辑三符严格真值化**：两个操作数必须恰好是 `builtin.Bool.True` / `False` 锚点（对象身份），其它值 → 运行期置错（`1 and 2` 是错误，不做隐式真值化）。
7. **`and` / `or` 短路**：左操作数求值后由 `biu_bool_test` 取真值条件（严格：只认 True/False 锚点，其它值置错并返回 false），再用 **显式 CFG 分支** 决定是否求值右操作数——
   - `and`：左为 True → 求值右并返回 `biu_bool_normalize(右)`；左为 False → 直接返回左（右**完全不求值**）；
   - `or`：左为 True → 直接返回左；左为 False → 求值右并返回归一化结果。
   `biu_bool_normalize` 保证「结果」仍是 `builtin.Bool`（`T and 1` 因此仍是错误）。两个分支共用同一帧，右操作数仍从槽 `d+1` 起算，故峰值公式不变。`xor` 无短路语义（保持急切求值）。
8. **小写 `self` 读取函数对象自身的 self 槽**：`biu_callee_self(ctx, calleeArg)` 只接受函数对象；实例方法与 `__init__` 的 `body[0]` 是实例，类方法 / `@op` / 普通函数 / 嵌套函数的该槽为 NULL（求值为 `None`）。它不读取 `body[1]` 的 `Self` 上下文，也不改变函数参数表。模块初始化、类预填充和默认值 thunk 的生成状态没有用户 `def` 函数体，生成期拒绝 `self`。

### 9.6 文法层遗留：VarLike 节点没有 `rule`/`subId`

解析引擎对层 0 的 VarLike 运算符（`SubExp` 括号、`FuncType` 函数类型）的处理是「把子规则的解析结果**直接入栈**」（[parser.md](parser.md) §8 的 `Expression::parse`），因此这两类节点在语法树上**没有 `rule` / `subId`**（`rule` 为空、`subId` 0），只有子规则结果的 token 树（`( expr )` / `{ 参数 -> 返回 }`）。求值 lowering 需要统一的节点身份，故转 `$IR` 时按**首 token** 规整（`normalizeCommonExpVarLike`：`(` → `SubExp`、`{` → `FuncType`）——忠于层 0 表格里两个子规则的首终结符。不改解析引擎（§7 的原则）。

### 9.7 已知限制

1. **多下标访问**：`a[i, j]` 的语义未定义（一次 `Index` 运算符只有 2 个操作数），本轮只支持单下标，多项 → 编译期报「多下标访问尚未实现」。
2. **`TypeSpec` 的具名类型实参**：`x{T = 2}` 可解析，但 `biu_type_spec` 没有 kwargs 入口 → 编译期报「具名类型实参尚未实现」（不静默丢名字）。
3. **大整数字面量已支持**：超出 i64 的字面量走 `biu_int_from_decimal`（任意精度）；仍留空的是十进制**输出**（`to_decimal` / `to_i64`，见 [runtime/bigint.md](../runtime/bigint.md)）。
4. **`builtin.Int` 的算术**：`__op_table` 已由 builtin init 装配（§6.3）→ `1 + 2` 可真实分派；分派链路另由 `test/exp_lowering_test.cpp` 的 mock 类（`__op_table[Add]`）验证。
5. **短路使用控制流**：`and` / `or` 生成显式 CFG 分支（`cf.cond_br` / `cf.br`）；右操作数内部的异常检查可直接跳到函数级异常目标，峰值与帧槽契约不变。
6. **语句级检查粒度**：表达式求值内的失败在失败点立即转交；变量绑定 / 赋值写入等语句级运行期操作仍由各自检查点或后续表达式 guard 传播，`try` 体在语句边界另保留兜底检查。
7. **运算符符号已按位置直取**（§9.4）：每次求值只剩一次 runtime 索引，无需缓存。
8. **变量定义与赋值语句均已落地**：`let` / `const` 在 §9.8 的槽位机制上实现
   （[var.md](var.md)）；`x = …` 是三条通路的语句（[assign.md](assign.md)），`const` 的
   写保护在编译期由 `LexicalScope` 的 `isConst` 拦截、运行期由值槽的 `FIELD_TAG_CONST` 兜底。

### 9.8 词法作用域与变量位置分配

`Var` 不是「运行期按名字查」，而是**编译期解析 + 运行期按槽号直取**。位置分配在编译期
完成，名字只活到编译期结束。

#### 9.8.1 查找顺序

1. **当前函数帧**的变量区（帧局部变量）——先按**控制流级词法作用域**由内向外（内层遮蔽
   外层；该层只在编译期存在，运行期无实体，见 [var.md](var.md) §4）；
2. **当前作用域的 closure**（`frame[BIU_FRAME_CLOSURE]`；本函数没有自己的 closure 时就是
   `callee.__closure`，即上层作用域）；
3. 沿 `closure[value[0]]` **逐层向上**的父 closure；
4. **builtin 导出变量**（全局兜底，**默认可见**，无需 `import builtin`）；
5. 都没有 → **编译错误**：`未定义的标识符「<名>」：当前帧 / closure 链 / builtin 导出变量均未找到`。

编译器保证函数级词法作用域内**不重名**：一个名字要么分配在栈帧里、要么分配在 closure 里，
同层重复绑定被拒绝（`LexicalScope::bindFrameVar` / `bindClosureVar` 返回 false）；不同层可以
同名，内层遮蔽外层（闭包链天然给出这个语义）。

#### 9.8.2 三个位置类别

编译期结果是一个三元组 `(place, index, depth)`（`src/biuc/scope.hpp` 的 `VarBinding`）：

| `place` | `index` | 运行期访问（`ops.h` §7/§8） |
|---|---|---|
| `Frame` | 帧变量区下标（**函数级**序数） | `biu_frame_var_value(ctx, frame, frameVarBase + index)`（帧变量槽内是 var_desc，原语内部解出值并归一化 tag）；`if` 等**嵌套 block**（`$IR/if_body`）内的 `let` / `const` 走这一类，块作用域在进入 / 退出分支体时 `pushBlockScope` / `popBlockScope`（[if.md](if.md) §4.1） |
| `Closure` | closure 变量槽 | 从本函数 closure（或 `callee.__closure`）走 `depth` 层 `biu_closure_parent`，再 `biu_closure_var_at(index)`。`depth 0` 覆盖**模块级 `let` / `const`** 与 import 绑定（[var.md](var.md) §2） |
| `Builtin` | `biu_builtin_var_index` | `biu_builtin_var_at(index)` |

三者都是**常数次指针解引用 + 一次边界校验**，没有名字比较、没有哈希。

#### 9.8.3 作用域表的构建（编译器侧）

`generateIR` 为每个 module 建一份 `LexicalScope`：模块作用域 = 唯一的一层 closure，按**生成
顺序**依次绑定

1. 宿主预置的 `ambientVars`（`generateIR` 的尾随参数；测试 / 嵌入宿主用，真实编译路径不传）；
2. `$IR` 树里每个 `$IR/import` 的 `import_bind` 绑定名与每个 `$IR/var_def` 的 `$IR/var_name`
   名字，**按源码顺序混合**（`irBindModuleScope` 预扫描）。

这个顺序与生成期 `biu_scope_define` / `biu_scope_var_def` 的写入顺序**逐项一致**（同一棵树、
同一遍历顺序、同一批取名字的 helper）；模块 init 入口还先以预扫描总数调用
`biu_scope_reserve` 预分配 closure，后续写入优先填第一个空槽（无空槽才追加替换）。所以
「编译期下标 == 运行期槽号」是构造上成立的，不是巧合。端到端由
`ExpLowering.JitModuleVarIndex`（两次 import 读第二个绑定）、`ExpLowering.MlirModuleReserve`
与 `Import.*` 的 JIT 用例兜住。

#### 9.8.4 closure 与「按需创建」

closure 是作用域链的一节（[runtime/layout.md](../runtime/layout.md) §3）：
`value[0] = 上层 closure`、`value[1..] = var_desc`。任意函数内，`callee` 的 `__closure` 成员
就是**定义处**作用域的 closure；函数**自己的** closure 在编译期判定「有变量被内层函数
捕获」时才于入口创建（`biu_frame_open_closure(frame, callee.__closure, slots)`）。

**层模型**（随嵌套函数 `def` 落地，详见 [def.md](def.md) §5）：closure 层**只为拥有被捕获
变量的函数压入**——模块层恒在链根，每多一层拥有 closure 的函数就多一节。因此：

* 编译期 `LexicalScope.closures` 栈与运行期链**逐层对齐**：`VarBinding.depth` 就是跳数，
  不做任何偏移修正。起点取法只有一条判据——
  **本函数拥有自己的 closure → `biu_frame_closure(frame)`；否则 → `biu_callee_closure(callee)`**
  （即跳过没有 closure 的函数层，与定义点构造函数对象时的取法同源）。
* **模块作用域不是可捕获层**：模块承载 block 里的 `let` / `const` / `def` 名活在模块 closure
  （链根），嵌套函数对它们的引用只是沿链访问，**不重复捕获**。判据仍是那一条：
  只有活在**栈帧**里的声明才需要搬进 closure。
* **模块环境稳定性**：module init 入口在所有顶层语句前以预扫描槽位总数调用
  `biu_scope_reserve`，后续 `let` / `const` / `import` / 定义绑定按同一顺序填第一个空槽。
  因此顶层函数/类在定义点保存的模块 closure 不是旧快照，后置绑定初始化后对其调用可见；
  空槽保持未填，初始化前读取仍报运行期错误。

**帧路径已随 `if` 分支体启用**（[if.md](if.md) §4.1）：分支体内的 `let` / `const` 落本函数栈帧
（块作用域在进入 / 退出分支体时压弹），帧容量由 `irExpPeakOfBlock` / `irFrameVarCountOfBlock`
**递归**规划——峰值取各分支的最大值、变量槽数按分支体求和（各分支的槽不共享）。
**被捕获的声明不占帧槽**（改占 closure 槽），故帧容量统计会把它们扣除。

#### 9.8.5 `Member` 不受影响

`a.b`（`Member`）仍是**成员访问**，按名走 `biu_get`——那是对象成员表查找，不是词法作用域。
本节只改 `Var`。

#### 9.8.6 测试基准

- `test/scope_test.cpp`（`[Scope]`，7 用例）：帧优先、closure 链层次与 depth、builtin 兜底与
  下标、遮蔽、未定义、`needsClosure`、同层不重名。
- `test/exp_lowering_test.cpp`：`ExpLowering.MlirVarDirect`（`biu_closure_var_at` 的槽号立即量、
  无 `biu_get`）、`.MlirBuiltinDefault`（`biu_builtin_var_at` 下标 = `BIU_BUILTIN_TRUE` / `FALSE`）、
  `.VarUndefined`（编译错误）、`.JitBuiltinDefault`（不 import 取到 builtin 符号量）、
  `.JitModuleVarIndex`（编译期下标 == 模块绑定写入顺序）、`.MlirModuleReserve`（模块 init 入口
  预分配调用先于顶层定义且槽位数等于预扫描总数）。
- `test/mlir_gen_test.cpp`：手构 `$IR` 路径的编号 / 直取 / 未定义抛错。
- `test/ops_test.cpp`：`Ops.ClosureParentLayout` / `.ScopeDefineFromNull` / `.CalleeClosure` /
  `.FrameOpenClosure`（运行期原语）。
- `test/builtin_test.cpp`：`Builtin.VarIndexContract`（16 个导出变量的下标契约）。

**夹具纪律**：`grammar_test/exp/` 的示例除 `demo_var_member`（演示「导入的模块按名绑定为模块
变量」+ 成员读取，import 即主题）之外**都不写 `import builtin`**，直接引用 `Int` / `True` /
`False`；JIT 夹具同理——凡是要用 builtin 类型/符号的地方就直接写 `Int` / `True` / `False`，
不再先把它们定义成 mock 模块变量。mock 模块变量（`generateIR` 的 `ambientVars`）只用于
**测试自己造的对象**（`cap` / `f` / `x` / `G` / `truthy` / `A` / `B`），因为这些才是必须由宿主
预置的模块作用域名字。
