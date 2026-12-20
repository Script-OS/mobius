# 类

类定义一种带有成员的具体类型。`class` 在当前词法作用域中声明类名，并把该名字绑定为只读名字；调用类名或类值可以构造实例。`mixin` 用来合并基类的实例成员。本章描述 Mobius 0.1.0 中已经实现的类语义及当前限制。

## 类的声明

类声明以 `class` 开头，后跟类名、可选的类型参数列表和缩进的类体：

```biu
class Point:
    let x: Int = 1
    let y: Int = 2
```

类体是专用的成员区域：可以出现 `let`、`const`、`def`、`mixin(...)`，以及嵌套的 `enum`、`interface`、`class`；成员定义前可以写装饰器。`pass`、表达式语句、`if` 等普通语句不得出现在类体中，类体也不得为空。

类名与当前作用域中的其他声明和变量共用命名空间，重名会在编译期报错。类名定义后是只读的。类体中的初始化表达式和装饰器表达式可以使用外层作用域中已经可见的名字。

类名后可以带 `{...}` 类型参数列表，例如 `class Box{T: Any}`；实例化这类类时应使用类型特化形式，例如 `Box{Int}()`。当前类体成员不能引用这些类型参数：在成员约束中写 `T` 会得到未定义标识符。因此，0.1.0 中带类型参数的类还不能用类型参数约束自己的成员。

## 成员种类与可见性

类的成员按名字区分，没有 `public`、`private` 之类的访问修饰符；前导下划线也不会隐藏成员。成员写法和访问方式如下：

| 成员 | 写法 | 访问位置 | 可写性 |
|---|---|---|---|
| 实例字段 | `let name: T = expr` 或省略初始化 | 实例 | 可写 |
| 只读实例字段 | `const name: T = expr` | 实例 | 只读 |
| 实例方法 | `def name(参数...) -> T:` | 实例 | 只读 |
| 类方法 | `@classmethod` 加 `def ...` | 类 | 只读 |
| 嵌套类型 | `enum`、`interface`、`class` | 类 | 只读 |
| 运算符实现 | `@op(Operator.名称)` 加 `def ...` | 类，并主要由运算符分派调用 | 只读 |

实例字段和实例方法只在实例上可访问；类方法、嵌套类型和运算符实现只在类对象上可访问。在类对象上访问实例成员，或在实例上访问类成员，都会在运行期失败。嵌套类型仍是类成员，例如类体中声明的 `Kind` 通过 `C.Kind` 访问，嵌套类还可以用 `C.Inner()` 实例化。

类成员名与实例成员名共用同一个类内命名空间；同类中任意两种成员重名都会在编译期报错。实例字段的初始化规则与 `let`/`const` 变量相同：`let` 可以省略初始化，`const` 必须初始化。给 `const` 实例成员、方法或类级成员赋值会在运行期被拒绝。

下面的完整示例演示可写的 `let` 字段、只读的 `const` 字段、显式接收者参数的实例方法，以及类方法：

```biu
class Box:
    let value: Int = 1
    const tag: Int = 2

    def read(box: Self) -> Int:
        return box.value

    @classmethod
    def make(box: Self) -> Self:
        return box

let box: Any = Box()
box.value = 3
let value: Int = box.read(box)
let tag: Int = box.tag
let same: Any = Box.make(box)
let ok: Any = same is Box
if value == 3 and tag == 2 and ok:
    pass
else:
    raise 1
```

`Self` 在实例方法中表示实例所属的类，在类方法中表示声明该方法的类。方法体没有隐式的 `self` 名字，实例方法必须把需要操作的实例作为显式参数传入，如上例的 `read(box: Self)`。调用 `box.read(box)` 时，方法体中的 `box` 来自显式实参，而不是调用者自动传入的接收者。

## 实例化与 `__init__`

调用类构造实例，例如 `Box()`；带类型参数的类使用类型特化调用，例如 `Box{Int}()`。如果类定义了 `__init__`，构造时会把调用实参传给它执行；如果类未定义 `__init__`，则没有用户编写构造代码，但实例字段仍按声明初始化。`__init__` 的返回值不替换实例，构造表达式的结果始终是新实例。

派生类未定义 `__init__` 时，合并后的实例成员中仍保留基类的 `__init__`，构造时使用基类的实现；派生类自己定义 `__init__` 时使用派生类的实现。构造时不能通过隐式名字读取正在构造的实例，也不能在 `__init__` 中直接给实例字段赋值；需要操作实例时，应通过方法与显式参数把实例传进来。`__init__` 可以使用外层作用域的名字，也可以调用 `super` 调用某个类的 `__init__`。

## `super`

`super(Target, 参数...)` 是语言内置的特殊调用形式，它使用当前实例作为接收者调用 `Target` 类自己的 `__init__`，并返回该 `__init__` 的返回值。`super` 不是关键字，也不是普通的函数值；如果当前作用域中定义了名为 `super` 的变量，`super(...)` 会按普通调用解析。

`super` 只能写在实例方法（包括 `__init__`）中，第一个实参是目标类，其余实参按位置顺序传给目标类的 `__init__`。它不进行继承链搜索，只查找目标类自身定义的 `__init__`；目标类必须已经定义 `__init__`。当前不支持零个实参的 `super()`，也不接受具名实参；在类方法、模块顶层或嵌套函数中调用 `super` 没有实例接收者，会失败。

下面的完整示例定义基类与派生类，派生类的 `__init__` 通过 `super` 调用基类自己的 `__init__`：

```biu
let ran: Bool = False

class Base:
    def __init__(seed: Any) -> Any:
        ran = True
        return seed

class Derived:
    mixin(Base)
    def __init__(seed: Any) -> Any:
        return super(Base, seed)

let d: Any = Derived(7)
if ran:
    pass
else:
    raise 1
```

## 类方法与装饰器

`@classmethod` 把类体中的 `def` 声明为类方法。类方法通过类对象调用，不绑定实例；它的参数和返回类型约束中的 `Self` 解析为所属的类。类方法只在类上可见，实例上访问不到它。`@classmethod` 只能用于 `def`，不能修饰 `enum`、`interface`、`class` 或 `__init__`。当前 0.1.0 中，给类方法再叠加普通装饰器的写法会在运行期失败；`@classmethod` 应当单独使用。

定义前的装饰器遵循与函数章节相同的规则：装饰器表达式按源码顺序（外到内）求值，随后按相反顺序（内到外）应用；最终值仍绑定为只读名字。类体中的 `def` 成员可以写普通装饰器，例如下面的完整示例：

```biu
def identity(value: Any) -> Any:
    return value

class Maker:
    @identity
    def value() -> Int:
        return 1

let maker: Any = Maker()
let v: Int = maker.value()
```

类定义本身也可以写装饰器语法，但在 0.1.0 中给类定义应用运行期装饰器会在类定义处产生运行时错误，当前不应依赖 `@dec class` 形式。

## 运算符重载

类体中的 `def` 可以用 `@op(Operator.<名称>)` 声明运算符实现。`@op` 是专用装饰器，编译器在定义时按实参中的运算符名称把它登记为所属类的运算符实现。`@op` 只能用于类体中的 `def`，不能用于 `__init__`；同一个 `def` 上至多写一次；实参必须是单个位置实参，形式为 `Operator.<名称>`。运算符实现的参数个数必须与运算的元数一致，并且至少有一个参数的约束必须是 `Self`。实现作为类方法调用，操作数按位置顺序作为显式实参，没有隐式接收者。

| 类别 | 可写的 `Operator` 成员 |
|---|---|
| 二元运算符 | `Index`、`Mul`、`Div`、`Mod`、`Add`、`Sub`、`ShiftLeft`、`ShiftRight`、`BitAnd`、`BitXor`、`BitOr` |
| 一元运算符 | `Neg`、`LogicNot`、`BitNot`、`Hash` |
| 比较协议 | `Compare` |
| 类型转换 | `Convert` |

六个比较运算符（`<`、`<=`、`>`、`>=`、`==`、`!=`）统一通过 `Compare` 实现，不能写作 `@op(Operator.LT)` 等单独的比较成员。`Compare` 的实现必须返回 `Int`：正数、零、负数分别表示左操作数大于、等于、小于右操作数。二元运算会先在左操作数所属类中查找匹配实现；没有匹配时，再尝试右操作数所属类中的实现。

下面的完整示例为自定义类实现加法、取负和比较：

```biu
class Number:
    let value: Int = 0

    @op(Operator.Add)
    def add(left: Self, right: Self) -> Self:
        return left

    @op(Operator.Neg)
    def neg(value: Self) -> Self:
        return value

    @op(Operator.Compare)
    def compare(left: Self, right: Self) -> Int:
        return 0

let a: Any = Number()
let sum: Any = a + a
let negated: Any = -a
let less: Any = a < a
let lessOrEqual: Any = a <= a
```

`compare` 返回 `0` 时，`a < a` 为假，`a <= a` 为真。没有匹配实现的运算符在运行期失败。

类型转换使用 `@op(Operator.Convert)`：实现必须恰好有一个参数，且该参数的约束为 `Self`；实现声明的返回类型就是转换的目标类型。转换通过内建函数 `convert(value, Target)` 调用，只按目标类型精确查找源类上声明的转换实现，不会为已经满足目标类型的对象自动提供恒等转换。下面的完整示例声明一个转换到 `Target` 的实现：

```biu
class Target:
    let tag: Int = 1

class Source:
    let tag: Int = 0

    @op(Operator.Convert)
    def to_target(value: Self) -> Target:
        return Target()

let source: Any = Source()
let target: Any = convert(source, Target)
let ok: Any = target is Target
if ok:
    pass
else:
    raise 1
```

## mixin 与成员合并

`mixin(...)` 出现在类体开头，列出基类表达式。它至多出现一次，且必须是类体的第一条语句；实参只接受位置实参，不支持 `name = expr` 具名形式，也不支持在类体其他位置再次写 `mixin`。`mixin` 接受一个或多个基类，可以写 `mixin(Base)`，也可以写 `mixin(BaseA, BaseB)`。

类定义时会合并实例成员：基类列表中的成员按顺序在前，本类成员在后。同名的实例成员只保留一项；基类之间后列者覆盖前列者，本类成员覆盖基类成员。构造实例时，成员初始化按基类列表顺序和基类自身基类的顺序进行，最后初始化本类成员，所以同名成员的最终值来自最后初始化的类。菱形继承中共同基类的成员初始化只执行一次。

只有实例成员会随 `mixin` 合并。类方法、嵌套的 `enum`/`interface`/`class` 和运算符实现只属于声明它们的类，不会出现在派生类上。派生类未定义 `__init__` 时可以使用基类的 `__init__`；派生类定义了自己的 `__init__` 时覆盖基类的实现。`super` 不进行多继承或继承链搜索，只调用显式指定的目标类自己的 `__init__`。

## 当前限制

- 给类定义本身写运行期装饰器的语法可以通过编译，但在 0.1.0 中会在运行时失败；当前不应把类装饰器当作可用特性。
- `@classmethod` 与普通装饰器叠加时会在运行期失败；类方法应只使用 `@classmethod`。
- 方法体没有隐式 `self`，不能直接按名字访问当前实例或实例字段；实例需要作为显式参数传入。
- `super` 不支持零参形式、具名实参或继承链搜索，只能在实例方法中使用；目标类必须自己定义 `__init__`。
- 类方法、嵌套类型和运算符实现不随 `mixin` 合并，也不从基类继承；没有多继承的方法解析顺序。
- 没有 `public`/`private` 等访问修饰符，前导下划线不改变成员的可访问性，也不改变可写性。
- 类体不得为空；不支持抽象类，也不在编译期检查类是否实现某个接口。
- 带类型参数的类可以使用类型特化形式构造，但当前成员声明不能引用类型参数。
- 类声明本身不会进入所在模块的公开名集合；不能通过 `from ... import` 从一个模块引入它定义的类。
