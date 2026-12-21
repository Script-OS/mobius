# 语句

Mobius 程序由模块和函数中的语句组成。语句按源码顺序执行；每条语句独占一行，不使用分号分隔。以 `:` 结尾并换行的语句会引入一个缩进的语句块。语句中可以声明变量、赋值、求值表达式、选择分支或重复执行；也可以提前跳出区域或从函数返回。

本页描述语句的语法和执行规则。异常如何抛出、传播和捕获见[错误处理](error-handling.md)，函数定义见[函数](functions.md)。

## 块与词法作用域

需要语句体的构造（`if`、`while`、`for`、`block`、`def`、`class`、`try` 等）在头部行末写 `:`，语句体写在后续的缩进行中。单行写法（例如 `if cond: pass`）不合法。

缩进单位由文件中第一个带缩进的非空行确定；其后每行的缩进必须是该单位的整数倍，并且一次只能增加一级。项目约定使用 4 个空格。缩进不一致或一次跳过多级会产生词法错误。

语句块可以嵌套。块中的声明只在当前块及其嵌套块中可见；离开块后，该名字不可见。内层块可以声明与外层同名的变量，此时内层声明遮蔽外层声明。同一块中不得重复声明同名变量。

```biu
# 片段
let x: Any = 1
if True:
    let x: Any = "inner"    # 遮蔽外层 x
    pass
# 这里再次使用的是外层的 x
```

模块根的语句是模块级绑定，在模块初始化期间执行；函数体中的语句只在函数被调用时执行。函数可以是嵌套的，嵌套函数可以访问外层函数的局部变量，其规则见[函数](functions.md)。

块只提供名字的可见性范围，不引入析构或自动清理。离开块后绑定不再可见，但语言没有因离开块而执行的清理动作。

## `let` 与 `const` 声明

两种变量声明都必须写出类型约束：

```biu
# 片段
let name: Type
let name: Type = expression
const name: Type = expression
```

- `let` 声明的初始化可以省略；省略时值为 `None`。
- `const` 必须在声明时初始化。
- `:` 后的类型表达式**必须**书写。不想施加约束时要显式写 `Any`，不得省略类型约束。
- 同一词法作用域中，先前的声明、同块的定义以及文件根处的 `import` 绑定都参与查重；不得重复。
- 模块根处的 `let`/`const` 是模块级绑定，与 `import` 绑定、顶层 `def`/`class`/`enum`/`interface` 共享模块作用域。

类型约束不是编译期类型标注，而是在初始化和赋值时检查的运行期约束。初始化值或之后的赋值必须满足该约束；不满足时产生异常，原值保持不变。`None` 可以满足任意类型约束；反过来，类型约束为 `None` 时只接受 `None`。

```biu
# 片段
let n: Int = 1          # 合法
let m: Int              # 合法，初值为 None
const k: Any = 42       # 合法
# let x = 1             # 非法：缺少类型约束
# const y: Int          # 非法：const 缺少初始化
```

声明引入的名字从声明之后的源码位置开始可见。声明的初始化表达式仍使用声明之前可见的绑定，因此 `let x: Int = x` 右侧的 `x` 不会解析到正在声明的这个 `x`。

## 赋值

赋值语句的形式是 `target = value`。赋值不是表达式，`=` 不是表达式运算符；因此它不能出现在条件、实参或其它表达式中。赋值目标分为三种情况。

**变量目标。** 直接写变量名时，赋值覆盖该变量：

- 变量必须可见且可写。`const` 声明、`import` 绑定、`def`/`class`/`enum`/`interface` 定义名、内建导出变量都是只读的；给它们赋值是编译期错误。
- 右侧值必须满足变量声明时的类型约束，否则产生运行期异常且变量不被修改。
- 如果变量保存的是一个引用（ref），对变量名赋值仍然覆盖变量本身，不会调用该 ref 的 setter。

**成员目标。** `base.member = value` 写入成员的 `member`。是否可写以及值是否满足成员约束在运行期判定；不存在成员、成员为只读、值不满足成员约束时都会产生异常，且成员保持原值。类型对象等内部只读目标的成员也不能写入。

```biu
# 完整示例
class Point:
    let x: Int = 0

let p: Any = Point()
p.x = 5
# 执行后 p.x 为 5
```

**求值为 ref 的目标。** 如果赋值目标本身求值得到一个 ref（例如 `List` 的下标表达式，或返回 ref 的函数调用），赋值会调用该 ref 的 setter，并以右侧值作为参数。目标不是 ref，或 ref 没有可用的 setter，会产生运行期异常。`ref(...)` 表达式本身不是一般表达式，不能直接作为赋值目标。

```biu
# 片段
let values: Any = List{Int}()
let r: Any = values.push(1)
values[0] = 2       # 通过 List 下标的 setter 写入
```

赋值语句不支持复合赋值（`+=`、`-=` 等）、链式赋值（`a = b = c`）或赋值表达式（`if (a = 1)` 这类写法）。这些写法在 0.1.0 中不是语言语法。

## 表达式语句

单独一行写一个表达式就是表达式语句，其求值结果被丢弃。最常见的用途是调用有副作用的函数或方法。

```biu
# 片段
compute()
values.push(3)
a == b
```

表达式求值在可能失败的运行期操作返回后立即检查异常，失败点之后的子表达式和语句不再执行；具体规则见[错误处理](error-handling.md)。赋值和 `let`/`const` 声明不属于表达式语句。

## `pass`

`pass` 是不执行任何动作的语句，并且是保留关键字。它可以出现在任何允许语句的位置。需要在语法上保留一个语句体的位置而不执行动作时，可以写 `pass`。

```biu
# 片段
if True:
    pass
```

## `if` / `elif` / `else`

条件语句的每个分支都以 `:` 和缩进块给出：

```biu
# 片段
if condition:
    statements
elif other_condition:
    statements
else:
    statements
```

条件表达式必须求值为 `Bool` 的 `True` 或 `False`。只有 `True` 进入分支；`False` 跳过。其它类型的值不会按“真/假”转换，而是产生运行期异常，并且不进入任何分支。

条件从上到下依次检查，只有前面的条件为 `False` 时才求值下一个 `elif` 条件；某个分支执行后，不再检查该链中其余条件。`elif` 和 `else` 必须与对应的 `if` 对齐。`elif`/`else` 不得脱离前面的 `if` 单独出现；`else` 必须是链中最后一个分支，`else` 之后不得再出现 `elif` 或 `else`。

块中可以不执行任何动作；显式占位时写 `pass`。`if` 不是表达式，不能写在表达式位置。

## `while`

```biu
# 片段
while condition:
    statements
```

每次迭代开始前求值条件；条件必须为 `Bool`，为 `True` 时执行语句体并再次检查，为 `False` 时退出。条件不是 `Bool` 时产生运行期异常且不执行语句体。

## `for`

```biu
# 片段
for name in iterable_expression:
    statements
```

`for` 使用迭代协议遍历对象：迭代对象表达式在进入循环前求值一次；如果对象是迭代器就直接使用，如果是可迭代对象则调用一次 `iter()` 取得迭代器。每轮先检查 `done()`，未结束则调用 `next()`，把得到的值赋给 `name`，再执行语句体。

- 迭代对象可以是 `Str`、`List`、`Dict`、`Set` 等提供迭代器的内建对象，也可以是满足迭代协议的用户对象。
- 迭代变量只写名字，不能写类型约束；它被视为约束为 `Any` 的局部变量，在每次迭代开始时取得当前元素，在循环体内可以重新赋值，下一轮会被覆盖。
- 迭代变量只在循环体内可见，循环结束后不可访问；离开循环后不能再引用。
- 循环体直接包含的语句不得再以同一名字声明 `let`、`const` 或 `for` 迭代变量。
- 不支持多变量解构（例如 `for k, v in dict`），不支持 `for … else`。
- 迭代对象不满足迭代协议时产生运行期异常，循环体不执行。

## `block` 与标签

`block` 是一个只执行一次的语句区域：

```biu
# 片段
block:
    statements
```

执行完语句体后继续执行 `block` 之后的语句。`block` 不循环，因此 `continue` 不能以它为跳转目标；`break` 可以提前离开它。

标签以 `~>` 开头，单独占一行，写在紧邻的 `while`、`for` 或 `block` 之前：

```biu
# 片段
~> outer
while True:
    pass
```

标签必须与它修饰的区域处于同一缩进层级，并且只能修饰紧随其后的 `while`、`for` 或 `block`。标签不能修饰 `if`、`pass` 或普通语句，也不能单独作为语句体的最后一条语句出现。标签只是 `break`/`continue` 的名字，不是运行期值，也不能像变量一样传递。

## `break` 与 `continue`

`break` 提前离开区域；`continue` 跳到循环的下一次迭代。两者都可以带一个可选的标签名：

```biu
# 片段
break
break outer
continue
continue outer
```

- 不带标签时，`break` 结束最内层的 `while`、`for` 或 `block`；带标签时，结束由内向外第一个同名区域。
- 不带标签时，`continue` 跳到最内层循环的下一次迭代；带标签时，跳到由内向外第一个同名循环。
- `break` 不得在 `while`、`for`、`block` 之外使用。`continue` 不得在循环之外使用，也不能指向 `block` 区域。目标必须位于当前函数内，不能跨函数跳转。
- 这些限制在编译期检查；违反时产生编译错误。
- `break`、`continue` 之后的语句仍然合法，但不会执行。

分支和循环中的异常处理由 `try`/`except`/`finally` 负责；如果 `break` 或 `continue` 需要跨过 `finally`，`finally` 会先执行，见[错误处理](error-handling.md)。

## `return`

`return` 结束当前函数：

```biu
# 片段
return
return expression
```

- `return` 只能出现在 `def` 的函数体内，可以位于函数体中任意嵌套的 `if`、循环或 `block` 内。在模块顶层使用 `return` 是编译错误。
- 嵌套函数中的 `return` 返回最近一层 `def` 的函数，不会从外层函数返回。
- 不带表达式的 `return` 和函数体自然执行到末尾都返回 `None`。
- 带表达式的 `return` 先求值表达式，再结束函数。若函数声明了返回类型，返回值必须在调用时满足该约束；具体规则见[函数](functions.md)。
- `return` 之后、同一块中的后续语句不会执行。如果 `return` 跨过 `finally`，`finally` 会按[错误处理](error-handling.md)中的规则参与执行。

## 综合示例

```biu
# 完整示例
const limit: Int = 3
let total: Any = 0
let i: Any = 0

while i < limit:
    i = i + 1
    if i == 2:
        continue
    elif i == 3:
        total = total + i
    else:
        pass

for value in [1, 2]:
    total = total + value

~> region
block:
    if total == 6:
        break region
    total = 0

let values: Any = List{Int}()
values.push(7)
values[0] = 8
# 执行后 total 为 6，values[0] 为 8
```

## 当前限制

- 不支持单行语句体；语句体必须换行并缩进。空语句体应当使用 `pass` 占位。
- 条件必须是 `Bool`，没有隐式真值转换。
- 不支持复合赋值、链式赋值、赋值表达式。
- 不支持 `for … else`、多变量解构、带值的 `break`/`continue`，也不支持自由 `goto`；标签只能用于 `while`、`for`、`block`。
- 不支持 `switch`/`match` 等分支语句。
- 变量声明的类型约束必须显式书写，且约束在运行期检查，不做编译期静态类型推导。
- 块不提供析构或自动资源清理。
