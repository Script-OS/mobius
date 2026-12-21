# EBNF 文法摘要

本附录用 EBNF 汇总 Mobius 0.1.0 的词法、表达式、语句、声明、类/接口/枚举和模块语法。它只描述语法；类型检查、作用域、求值与限制见正文各章和[实现状态与未覆盖特性](feature-status.md)。编译器内部使用的文法描述格式不属于 Mobius 语言语法，本附录不使用它。

## 1. 记法

- `=` 定义规则，`|` 表示选择。
- `[ X ]` 表示 `X` 可选，`{ X }` 表示 `X` 出现零次或多次，`( X )` 表示分组。
- 双引号中的内容是终端符；反引号用于正文中的源码片段。
- 小写名字是上文定义的词法类别或非终结符。`identifier` 的定义见下节。
- `NEWLINE`、`INDENT`、`DEDENT` 是由行结构和缩进产生的布局记号，不是可输入的字符。
- 每条简单语句占一行；表达式不能跨行。没有分号、续行符或行内块语法。缩进块中的空行与纯注释行不产生语句。

块体用缩进表示。函数体、控制流体和 `try` 分支体使用通用语句块；类、接口和枚举使用各自的专用块：

```ebnf
suite          = ":" NEWLINE INDENT statement { statement } DEDENT ;
class-block    = ":" NEWLINE INDENT class-member { class-member } DEDENT ;
interface-block = ":" NEWLINE INDENT interface-member { interface-member } DEDENT ;
enum-block     = ":" NEWLINE INDENT enum-item { enum-item } DEDENT ;
```

上面的块体至少含一条语句或成员。函数体没有语句时使用 `pass`；类体可以用 `pass` 表示空类（`pass` 不是成员）；完全没有任何语句的类体、以及空接口体和空枚举体不是本参考规定的写法。

## 2. 词法

源码按 UTF-8 文本处理。缩进使用空白字符；首个带缩进的行确定一个缩进单位，后续缩进必须是该单位的整数倍，同一行最多深入一级。一个逻辑行不能跨行。`#` 开始行注释，可以独占一行，也可以跟在代码之后；不存在块注释。`//` 不是注释。

```ebnf
identifier        = { "_" } letter { letter | digit | "_" } ;
integer-literal   = "0" | nonzero-digit { [ "_" ] digit } ;
fraction-part     = digit { [ "_" ] digit } ;
exponent          = ( "e" | "E" ) [ "-" ] integer-literal ;
float-literal     = integer-literal "." [ fraction-part ] [ exponent ]
                  | "." fraction-part [ exponent ]
                  | integer-literal exponent ;
string-literal    = "'" { string-character | escape-sequence } "'"
                  | '"' { string-character | escape-sequence } '"' ;
comment           = "#" { comment-character } ;
```

- `letter` 是 Unicode 字母，`digit` 是十进制数字，`nonzero-digit` 是 `1` 到 `9`。标识符以零个或多个 `_` 开头，随后必须是一个 Unicode 字母，再跟任意字母、数字或 `_`。`$` 不能出现在标识符中，纯数字也不能作为标识符的开头。
- 整数只允许十进制；`0` 以外不允许前导零，`_` 只能放在数字之间。负整数写作前缀 `-` 加整数字面量。
- 浮点数只允许下表中的十进制形式：`1.5`、`1.`、`.5`、`1e3`、`1E-3`、`1_000.5`、`1e1_0` 合法。前导 `+`、指数中的 `+`、十六进制、类型后缀都不是字面量语法的一部分；负浮点数写作前缀 `-`。
- 字符串只能用单引号或双引号，不能跨行。转义序列为 `\\`、`\'`、`\"`、`\a`、`\b`、`\t`、`\n`、`\v`、`\f`、`\e`、`\r`、`\0`，以及 `\xHH`、`\uHHHH`、`\UHHHHHHHH`（`H` 为十六进制数字）。解码结果必须是合法 UTF-8。
- 以 `#biu:` 开头的文件头编译器注释由编译器另行处理；其相关能力在 0.1.0 尚未完成，不属于本参考的稳定语法（见实现状态附录）。

关键字与保留字的完整列表、运算符和标点见[关键字与运算符](keywords-and-operators.md)。关键字不是 `identifier` 的一种。

## 3. 表达式

以下产生式按优先级从高到低排列；同一行的二元运算符共享同一优先级并左结合。`cond-expression` 是不含顶层 `:` 范围运算符的表达式（括号内仍是完整表达式），用于语句块头部、类型参数约束和集合字面量项等位置。

```ebnf
expression       = range-expression ;
cond-expression  = await-expression ;

range-expression = await-expression { ":" await-expression } ;
await-expression = "await" logical-expression | logical-expression ;
logical-expression = equality-expression { ( "and" | "xor" | "or" ) equality-expression } ;
equality-expression = relational-expression { ( "==" | "!=" | "is" ) relational-expression } ;
relational-expression = bit-or-expression { ( "<" | "<=" | ">" | ">=" ) bit-or-expression } ;
bit-or-expression = bit-xor-expression { "|" bit-xor-expression } ;
bit-xor-expression = bit-and-expression { "^" bit-and-expression } ;
bit-and-expression = shift-expression { "&" shift-expression } ;
shift-expression = additive-expression { ( "<<" | ">>" ) additive-expression } ;
additive-expression = multiplicative-expression { ( "+" | "-" ) multiplicative-expression } ;
multiplicative-expression = prefix-expression { ( "*" | "/" | "%" ) prefix-expression } ;
prefix-expression = ( "-" | "not" | "~" ) postfix-expression
                  | postfix-expression ;
postfix-expression = primary-expression { postfix-operator } ;
postfix-operator = "." identifier
                 | "(" [ named-argument-list ] ")"
                 | "[" expression-list "]"
                 | "{" [ named-argument-list ] "}" ;
```

- 原子、括号和字面量优先于所有运算符。前缀运算符不能不带括号连续嵌套：`- -a`、`not not a`、`~~a` 不能解析，应写成 `-(-a)`、`not (not a)` 等。
- 所有二元运算符左结合，包括比较运算符和逻辑运算符。因此 `a or b and c` 解析为 `(a or b) and c`，`a == b == c` 解析为 `(a == b) == c`。
- `not` 的优先级高于算术和比较运算符，`not a == b` 解析为 `(not a) == b`。
- `await` 的优先级低于算术和比较运算符：`await a + b` 解析为 `await (a + b)`，`a + await b` 解析为 `a + (await b)`（右操作数位置的定向扩展，不改变首部 `await` 的低优先级，因此 `a + await b + c` 解析为 `a + (await (b + c))`）。`await` 当前只是语法占位，求值尚未实现。
- `:` 范围运算符优先级最低。条件和字典/集合字面量中不使用顶层 `:` 作为范围；需要范围时要加括号。`:` 当前没有求值实现，`builtin.Range` 类型也未定义。
- 后缀运算符从左到右依次适用；`a.b(c)[d]{T}` 是合法的语法链，具体操作是否可用由运行期和实现状态决定。

### 3.1 操作数与字面量

```ebnf
primary-expression = identifier
                   | integer-literal
                   | float-literal
                   | string-literal
                   | "Self"
                   | "self"
                   | "(" expression ")"
                   | "[" [ expression-list ] "]"
                   | function-type-expression
                   | dict-literal
                   | set-literal ;
expression-list = expression { "," expression } [ "," ] ;
named-argument-list = named-argument { "," named-argument } [ "," ] ;
named-argument = identifier "=" expression | expression ;

function-type-expression = "{" [ expression-list ] "->" expression "}" ;
dict-literal = "{" dict-item { "," dict-item } [ "," ] "}" ;
dict-item = cond-expression ":" cond-expression ;
set-literal = "{" cond-expression { "," cond-expression } [ "," ] "}" ;
```

- `[]` 是空列表字面量；`[a, b,]` 合法。列表字面量的元素类型为 `Any`，即固定得到 `List{Any}`。
- 字典字面量不能为空，字典项的键和值都使用 `cond-expression`；重复键在构造时报运行期错误。集合字面量也不能为空，重复元素同样报运行期错误。
- `{...}` 在表达式开头由最上层的 `->` 判定为函数类型，否则有顶层 `:` 时判定为字典字面量，否则判定为非空集合字面量。`{}` 不是合法表达式。左侧已有操作数时，`{...}` 是类型特化而不是上述字面量。
- 函数类型表达式 `{A, B -> C}` 描述“参数为 `A`、`B`，返回 `C`”的类型对象；它不是可调用的函数实现。
- 函数调用、类型特化和 `Index` 的下标列表允许尾逗号；`Index` 至少需要一个下标。当前求值只支持单个下标，`a[i, j]` 虽可解析却会报错。类型特化的具名形式 `T{K = V}` 可解析，但当前也会报错。
- 列表、字典、集合字面量以及 `(...)` 的表达式内部不能嵌套 `ref(...)`；`ref(...)` 只出现在下文的初始化槽和 `return` 值位置。

### 3.2 `ref` 表达式

```ebnf
initializer  = ref-expression | expression ;
ref-expression = "ref" "(" expression [ "," expression ] ")" ;
```

`ref` 是保留字。单参数形式对一般表达式保持引用结构，对成员目标 `ref(a.b)` 构造成员引用；双参数形式构造带 getter 和 setter 的引用对象；错误处理和受限的内层形态见[实现状态与未覆盖特性](feature-status.md)。

## 4. 语句与声明

```ebnf
statement = simple-statement
          | compound-statement
          | declaration
          | decorated-declaration ;

simple-statement = "pass"
                 | expression
                 | expression "=" expression
                 | "break" [ identifier ]
                 | "continue" [ identifier ]
                 | "return" [ initializer ]
                 | "raise" expression ;

compound-statement = if-statement | try-statement | region-statement ;

declaration = let-statement
            | const-statement
            | import-declaration
            | function-declaration
            | class-declaration
            | interface-declaration
            | enum-declaration ;

definition = function-declaration
           | class-declaration
           | interface-declaration
           | enum-declaration ;

decorated-declaration = decorator { decorator } definition ;
decorator = "@" expression ;

let-statement = "let" identifier ":" expression [ "=" initializer ] ;
const-statement = "const" identifier ":" expression "=" initializer ;
```

- `let`/`const` 的类型约束必须写；`let` 可以省略初始化，`const` 必须初始化。
- 赋值目标在语法上是任意表达式；实际是否可写由变量种类、成员和 `ref` 决定。
- `return` 只允许出现在函数体内；只写 `return` 表示返回 `None`。
- `raise` 必须有表达式；`raise` 后接 `None` 是空操作。没有无表达式的裸 `raise`。
- 输出/输入、打印等 I/O 语法不属于本附录；本附录只描述语言结构。
- 表达式语句、赋值和 `pass` 只能在普通语句块中出现；类体额外允许 `pass` 作为无操作占位，接口体和枚举体的专用块仍只接受各自的成员或项。
- 装饰器独占一行，写在其修饰的定义之前，可以叠加多层；单独出现或放在不是定义的位置都不合法。被装饰的可以是函数、类、接口或枚举。

### 4.1 条件与循环

```ebnf
region-statement = [ label ] ( while-statement | for-statement | block-statement ) ;
label = "~>" identifier ;

if-statement = "if" cond-expression suite
             { "elif" cond-expression suite }
             [ "else" suite ] ;
while-statement = "while" cond-expression suite ;
for-statement = "for" identifier "in" cond-expression suite ;
block-statement = "block" suite ;
```

- `~>` 标签必须写在紧邻的 `while`、`for` 或 `block` 的上一行，且只能放一个标签；标签之后不能单独结束语句组。
- `for` 的迭代变量是普通标识符，不支持下划线以外的解构模式。
- `continue` 不能指向 `block` 区域；`break` 可以指向本函数内可见的 `while`、`for` 或 `block`。带名字时由内向外寻找同名区域。
- `while`、`if` 的条件和 `for` 的迭代对象使用 `cond-expression`。

### 4.2 异常处理

```ebnf
try-statement = "try" suite try-handlers ;
try-handlers = except-clause { except-clause } [ finally-clause ]
             | finally-clause ;
except-clause = "except" [ cond-expression [ "as" identifier ] ] suite ;
finally-clause = "finally" suite ;
```

`try` 之后至少有一个 `except` 或一个 `finally`。`except` 省略表达式时匹配任意异常，`as` 后面的名字是该分支内的异常变量绑定。

### 4.3 函数

```ebnf
function-declaration = "def" identifier [ type-parameter-list ]
                       "(" [ parameter-list ] ")" "->" cond-expression suite ;
type-parameter-list = "{" [ parameter { "," parameter } ] "}" ;
parameter-list = parameter { "," parameter } ;
parameter = identifier ":" cond-expression [ "=" cond-expression ] ;
```

- 值参数和类型参数都必须写类型约束，默认值可选；`def f{}` 和 `def f()` 合法。
- 参数表与类型参数表的项之间用逗号分隔，**不接受尾逗号**；调用实参、`Index` 下标、类型特化和函数类型的参数列表则允许尾逗号。
- 返回值约束必须写在 `->` 之后。函数参数或返回值约束中的 `:` 范围运算符需要括号，否则会与函数体引导符冲突。
- 类型参数名在声明体内可用（值参数约束、返回约束、类成员约束、函数 / 类体和嵌套函数），类型参数名只读；同一函数 / 类的类型参数默认表达式和类型参数自身的约束仍不能引用该声明自己的类型参数。类型参数列表只用于声明和特化，调用写成 `f{Int}(...)`，详见实现状态附录。

### 4.4 类

```ebnf
class-declaration = "class" identifier [ type-parameter-list ] class-block ;
class-member = "mixin" "(" [ mixin-argument-list ] ")"
             | let-statement
             | const-statement
             | definition
             | decorated-declaration
             | "pass" ;
mixin-argument-list = named-argument { "," named-argument } ;
```

- 类体只接受上表中的成员或 `pass`，不接受表达式语句或控制流语句。`pass` 是无操作占位、不是成员，只有 `pass` 的类等价于空类；`mixin` 至多出现一次且必须位于类体第一条（其前的 `pass` 被忽略）；其参数列表不接受尾逗号。参数按语法可以是具名形式，但当前语义只接受位置实参。
- 实例字段使用 `let`/`const`，方法使用 `def`，嵌套类型使用 `class`/`interface`/`enum`。`@classmethod` 修饰的方法属于类成员；`@op(Operator.<名>)` 声明运算符实现。
- 类名后可以有类型参数列表；类实例化时，带非空类型参数列表的类必须写成 `C{...}`，不能只写 `C()`。

### 4.5 接口与枚举

```ebnf
interface-declaration = "interface" identifier interface-block ;
interface-member = interface-property | interface-method ;
interface-property = ( "let" | "const" ) identifier ":" expression ;
interface-method = "def" identifier "(" [ interface-parameter-list ] ")" "->" expression ;
interface-parameter-list = interface-parameter { "," interface-parameter } ;
interface-parameter = identifier ":" cond-expression ;

enum-declaration = "enum" identifier enum-block ;
enum-item = identifier ;
```

- 接口成员只有属性和无函数体的方法。接口方法没有类型参数、没有默认值、不接受函数体，参数约束必写，参数列表不接受尾逗号。
- 接口方法保存返回约束与完整参数签名（按序参数名、类型约束、无默认值）；实例侧按完整方法签名判定，参数约束逆变、返回约束协变。
- 枚举体只包含标识符形式的枚举项。枚举项可通过 `E.A` 成员访问读取；仍没有枚举项显式赋值或枚举方法。

### 4.6 导入

```ebnf
import-declaration =
    "import" import-module [ "as" identifier ]
  | "from" import-module "import" identifier "as" identifier
  | "from" import-module "import" identifier { "," identifier } ;
import-module = identifier { "." identifier } ;
```

- 导入语句只能位于文件根块；四种形式分别是 `import a.b`、`import a.b as x`、`from a.b import v`/`from a.b import v1, v2`、`from a.b import v as x`。`from` 形式不能在多变量列表中使用别名，也不能通过 `*` 导入。
- 模块引用各段必须是标识符，因此关键字不能作为导入名的段。首段为 `ROOT` 或 `LIBS` 时表示当前包根或依赖库根；这两种引用至少还要跟随一个模块段，裸的 `ROOT`/`LIBS` 导入会被拒绝。
- 导入产生的绑定均为只读。普通模块中所有不以 `_` 开头的模块级声明与导入绑定都是公开名，详见实现状态附录。

## 5. 模块与包

Mobius 没有源码级的 `package` 或 `module` 声明。一个 `.biu` 文件是一个模块；目录也可以构成模块，目录内与目录同名的 `.biu` 文件是其实现，没有同名文件时该目录只作为子模块容器。包是包含 `package.yaml` 的目录，`package.yaml` 的 `name` 是包名；包根目录本身也是一个模块，其可选实现文件是 `<package name>.biu`。

```ebnf
module-file = { statement } ;
module-name = identifier { "." identifier } ;
```

- 模块文件的内容就是文件根块；模块级语句在模块初始化时执行。模块级 `let`/`const` 和导入绑定组成模块作用域，该作用域在模块初始化结束后仍然存在。
- 文件根块内可以写导入、变量、函数、类、接口、枚举和普通语句；宏扩展占位语法不属于稳定语法。`return` 在文件根块中不允许；`import` 只在文件根块中允许。
- 模块名由点分隔的标识符组成。`ROOT` 表示当前包根模块，`LIBS` 表示依赖库根；它们只在模块引用的首段有特殊含义，不是关键字。`builtin` 是运行时内置模块，特殊处理并默认提供一组内建名字。
- 源文件入口可以来自 `biu build`/`biu run` 传入的 `.biu` 文件或目录模块；入口解析、包根与 `LIBS` 的目录规则属于模块系统，本章只给出语言可见的名字与导入形式。

## 6. 未纳入稳定语法的构造

下表列出 0.1.0 中不属于稳定可用语法、或在语法中只是占位的构造。详细原因和使用限制见[实现状态与未覆盖特性](feature-status.md)。

| 构造 | 0.1.0 状态 | 本附录的处理 |
|---|---|---|
| `await` 表达式 | 仅解析占位；异步协议未实现，编译时报错 | 出现在表达式文法中，标注为占位 |
| `:` 范围表达式 | 仅解析占位；`builtin.Range` 未定义，编译时报错 | 出现在表达式文法中，标注为占位 |
| `a[i, j]` 多下标 | 可解析；求值只支持单个下标 | 文法保留下标列表，注明限制 |
| `C{T = Int}` 具名类型实参 | 可解析；类型特化不求值具名实参 | 文法保留具名形式，注明限制 |
| 以 `macro` 开头的宏声明语句 | 语法层可解析；宏规则注册与使用未完成 | 不给出产生式，也不把它当作稳定语法 |
| `#biu:` 文件头编译器注释 | 指令解析和依赖流程部分存在；外部宏注入未完成 | 不作为语言语法条目 |
| 可变参数、联合/交集类型、`import *`、模式匹配 | 没有可用语法 | 不纳入本摘要 |

本摘要不把路线图中未实现的能力当作规范；未在本文法或正文中出现的构造，不能仅凭路线图推断为可用。
