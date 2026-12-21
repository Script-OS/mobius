# 内建类型与操作

Mobius 0.1.0 的 `builtin` 模块随每个程序提供一组默认可见的类型、值和操作；这些名称不需要 `import builtin` 即可使用。本章说明这些名称的用户可见行为、转换、比较/运算符协议、迭代协议和当前限制，不展开实现细节，也不试图替代完整的方法目录。

0.1.0 没有标准输出接口，所以本章的完整示例通过条件判断自检，不打印结果。

| 名称 | 类别 | 说明 |
|---|---|---|
| `None` | 底类型和唯一值 | 空值；满足任意类型约束，不提供成员或算术操作 |
| `Any` | 顶类型 | 任意值都满足的类型约束；不能实例化 |
| `Bool` | 枚举类型 | 只有成员符号 `False` 和 `True` |
| `False`、`True` | `Bool` 的成员符号 | 默认可见的布尔值 |
| `Int` | 类 | 任意精度整数 |
| `Float` | 类 | IEEE 754 binary64 浮点数 |
| `Str` | 类 | 不可变 UTF-8 字符串 |
| `List` | 泛型类 | `List{Elem}`，可变有序序列 |
| `Dict` | 泛型类 | `Dict{Key, Value}`，保序键值映射 |
| `Set` | 泛型类 | `Set{Elem}`，保序唯一元素集合 |
| `Exception` | 类 | 带 `message` 与 `trace` 成员的异常对象 |

`builtin` 还提供类型种类、接口和辅助名称：`Class`、`Func`、`Interface`、`Enum`、`Symbol`、`TypeSpec`、`TypeVar`、`TypeExp`、`Module`、`Operator`、`Iterable`、`Iterator`、`convert`、`op`、`classmethod`。`op` 和 `classmethod` 用于类成员上的装饰器，`convert` 见“显式转换”，`Operator` 见“比较、运算符与哈希协议”。

## 共同规则

- 变量定义与赋值、函数实参、返回值和成员写入的类型约束都在运行期检查；不满足约束会产生运行期异常。`None` 是唯一的例外性底值：它满足任意类型约束，而类型约束 `None` 只接受 `None`。
- 没有隐式类型转换。数值与字符串之间、`Bool` 与数值之间都不会自动转换；`Int` 和 `Float` 混用时必须显式调用 `convert`。`convert` 也不是通用的类型转换语法，规则见下文。
- `if`、`elif`、`while` 的条件以及 `and`、`or`、`xor` 的操作数必须是 `Bool`；语言没有把整数、字符串或 `None` 当真值的规则。操作数不是 `Bool` 时产生运行期异常。
- `is` 是类型判断，不是相等比较或对象身份比较：`x is T` 判断值 `x` 是否满足类型 `T`，结果总是 `Bool`。`is` 不能重载。
- 类名、接口名、枚举名、类型特化、函数类型等都是类型表达式；它们也可以作为值保存、传递给函数或用于 `is` 的右操作数。
- `<`、`<=`、`>`、`>=` 依赖可匹配的 `Compare` 实现；`==`、`!=` 在任一操作数为 `None` 或没有可匹配 `Compare` 时按对象身份回退（不按内容相等），有匹配 `Compare` 时优先使用并传播其错误。`is` 不属于比较协议。

## 类型种类

类型值本身可以用于类型标注、类型实参、`convert` 的目标和 `is` 的右操作数。常见种类如下：

| 种类 | 写入形式 | 类型关系示例 | 说明 |
|---|---|---|---|
| 类 | `class C`、`Int`、`List` | `C is Class`、`Derived() is Base` | 类是具体实现类型；通过 `mixin(...)` 建立类之间的扩展关系 |
| 函数类型 | `{Int -> Int}` | `{Int -> Int} is Func` | 只描述签名，不含实现，不能直接调用 |
| 接口 | `interface I`、`Iterable` | `I is Interface`、`x is I` | 接口按成员结构判断实现关系 |
| 枚举 | `Bool`、`enum Color` | `Bool is Enum`、`Color is Enum` | 枚举成员是符号值 |
| 符号 | `True`、`False`、枚举成员 | `True is Symbol`、`True is Bool` | 符号属于其枚举；符号不是枚举类型本身 |
| 类型特化 | `List{Int}` | `List{Int} is TypeSpec`、`List{Int} is List` | 带类型实参的类型值；对原始类型是扩展关系 |

`Int is Class`、`True is Bool` 这类判断为真；`True is Enum` 为假。用户枚举的成员访问与定义规则见《接口与枚举》。

类型值可以保存在变量中。例如 `let T: Any = List{Int}` 保存一个特化类型值，之后可以用它作为类型约束或构造器。两个分别求值的相同特化在类型关系中按结构等价；因此 `List{Int}() is List{Int}` 为真，`let l: List{Int} = List{Int}()` 也会通过约束检查。不同实参或不同原始类的特化仍不相等。类型特化不会被驻留成同一个对象，保存变量不是必需，但可避免重复求值：

```biu
# 片段：分别求值的相同特化按结构等价匹配
let l: List{Int} = List{Int}()
l is List{Int}
```

### 当前类型种类限制

- **函数类型兼容规则。** 函数类型表达式的参数没有名字，函数定义的参数可以有名字；当期望函数类型（`is` 右侧或约束类型）没有参数名时，兼容判定不比较参数名，按位置对应参数，期望侧具名时仍按名匹配。零参数函数与 `{ -> T}` 是等价的零参数签名。`f is {Int -> Int}` 对 `def f(x: Int) -> Int` 为真，`g is { -> Int}` 对 `def g() -> Int` 为真；参数或返回不兼容、或存在参数默认值时仍不兼容。函数类型对象本身仍不能直接调用。

- **接口方法在实例侧按完整签名判定。** 普通实例判定 `x is I` 要求同名实例成员是函数对象，并比较参数个数/按序参数名、双方无默认值、参数逆变、返回协变和按实例类型解析的 `Self`；不再把返回约束直接拿来和函数对象值比较。内建 `Iterable` / `Iterator` 与普通接口按同一规则判定。class/type 对象侧的接口判定仍沿用类成员约束路径，不提供完整方法签名检查。接口声明与判定细节见《接口与枚举》。

- **`TypeExp` 不构成可书写的联合/交叉类型。** 0.1.0 没有提供联合类型或交叉类型的语法；不要依赖 `TypeExp` 作为类型标注使用。

## 比较、运算符与哈希协议

- 各内建类型支持的算术、位运算、下标和集合运算符分别列在对应小节。用户类可以使用 `@op(Operator.<名>)` 声明可重载运算符的实现；哪些运算符可重载、签名和 `Self` 约束见《类》与《表达式》。`and`、`or`、`xor`、`is` 不参与用户运算符重载。
- 六种比较运算符都通过一次 `Compare` 协议实现：实现的返回类型必须是 `Int`，负值、零、正值分别表示左操作数小于、等于、大于右操作数。`Int`、`Float`、`Str` 提供 `Compare`；`Bool`、`List`、`Dict`、`Set`、`Exception` 以及 `None` 没有提供。对于 `==`/`!=`，任一操作数为 `None` 或没有可匹配 `Compare` 时按对象身份回退：`True == True`、`None == None` 为真，分别构造的 `[1]` 与 `[1]` 为假；`<` 等排序比较仍要求匹配的 `Compare`，没有实现或操作数为 `None` 时失败。用户类可以用 `@op(Operator.Compare)` 提供比较；匹配到的实现出错时错误会传播，不会回退为身份比较。
- `not` 使用可重载的 `LogicNot` 协议。`Bool` 的 `True`/`False` 由运行期特判直接互反，因此 `not True` 为 `False`、`not False` 为 `True`；`not 1` 仍因 `Int` 没有 `LogicNot` 实现而失败；用户类可以用 `@op(Operator.LogicNot)` 提供实现。
- `Hash` 是 `Dict`/`Set` 键使用的协议，没有运算符语法。哈希结果必须是 `[0, 2^32)` 的非负 `Int`。`Int` 和 `Str` 满足该协议；`Float`、`Bool`、`List`、`Dict`、`Set` 和 `Exception` 没有提供 `Hash`，不能作为键。用户类可以通过 `@op(Operator.Hash)` 提供哈希，并通过 `@op(Operator.Compare)` 提供相等性。
- 容器内部的键和值相等性优先使用 `Compare` 的相等结果；比较不可用或失败时按对象身份判断。`List.find`、`Dict.find` 和 `Set.find` 的查找也采用这一相等性规则。这套容器内部规则独立于语言 `==`/`!=`：后者只在无匹配 `Compare` 或操作数为 `None` 时按身份回退，匹配到的 `Compare` 出错会传播。
- `Operator` 是可重载运算符的枚举；`Operator.Compare`、`Operator.Add` 等成员可通过枚举项访问读取。`Operator.Compare` 用于六种比较运算符，`Operator.Hash` 和 `Operator.Convert` 只作为重载协议使用，没有对应的普通运算符写法；`Operator` 的其他成员与其语法运算符对应。

## 显式转换

`convert(value, TargetType)` 是默认可见的函数，也是语言提供的唯一显式转换入口。

- 第二个实参必须是具体类型对象：不得是 `None`、普通实例或尚未解析的类型占位符；`TargetType` 为 `None` 或普通值时会失败。
- 转换只能来自源类型的显式 `Convert` 重载：用户类在源类型类体中用 `@op(Operator.Convert)` 声明，声明的返回类型就是目标类型。`convert` 不会因为源值已经满足目标类型而原样返回，也不会自动寻找多步转换链或按继承关系匹配；没有匹配的显式实现就是运行期错误。
- 结果必须满足目标类型；源对象不会被转换修改。
- 0.1.0 的内建类型中只有 `Int` 与 `Float` 之间提供显式转换。`Int` 转 `Float` 按最近的 binary64 舍入（平局取偶数），溢出报错；`Float` 转 `Int` 向零截断，`NaN` 或无穷大报错。`convert(1, Int)` 不会因为值已经是 `Int` 而成功。
- 数值计算不会自动调用 `convert`；`Int` 与 `Float` 不能直接混算。

## 迭代协议

迭代协议由两个内建接口描述：

- `Iterable` 要求零参数方法 `iter() -> Iterator`。
- `Iterator` 要求零参数方法 `next() -> Any` 和 `done() -> Bool`。

`for x in value` 的规则是：在进入循环前只调用一次 `iter()` 取得迭代器（如果值本身已经是迭代器则直接使用）；每轮先调用 `done()`，为 `True` 时结束，为 `False` 时调用 `next()` 取得元素。`done()` 必须返回 `Bool`；`next()` 可以返回 `None`。`iter()`、`next()` 或 `done()` 缺失、不可调用或返回类型不符时产生运行期错误。

内建类型的迭代结果：

| 对象 | 每次迭代得到 | 顺序 |
|---|---|---|
| `Str` | 单个 Unicode 标量组成的 `Str` | 字符串中的码点顺序 |
| `List` | 元素本身 | 下标顺序 |
| `Dict` | 键（不包含值） | 插入顺序 |
| `Set` | 元素本身 | 插入顺序 |

`Str.iter()` 每次返回新的独立迭代器，原字符串不变；多个迭代器互不影响。`Dict` 和 `Set` 的迭代顺序是插入顺序；在迭代期间修改 `Dict` 或 `Set` 的结果未定义，不得依赖。`List` 的迭代器按循环当时的大小读取元素。用户类也可以定义满足签名的 `next`/`done` 成员作为迭代器；实例方法可以通过小写 `self` 读取和保存实例状态，`self` 不增加接口方法签名或调用实参。

## None

`None` 是空值，也是底类型。

- 类型约束写 `None` 时只接受 `None`；任何其它类型的约束都接受 `None`。因此 `let x: Int = None` 合法，函数返回没有给出值时得到 `None`，`let y: Any` 没有初始化时也得到 `None`。
- `None` 只有 `None` 这一个值，不能实例化，`None()` 是运行期错误；它没有成员或方法，访问成员、参与算术或调用都会失败。`None` 没有 `Compare`，`x == None` 按对象身份回退（`None == None` 为真，其它值为假）；判断空值仍推荐 `x is None`，它直接表达类型/空值语义。
- `None is None` 为真；`None is T` 对任意类型 `T` 也为真，因为 `None` 满足所有约束；其它值 `x is None` 为假。

## Any

`Any` 是顶类型：所有值，包括 `None`，都满足 `Any`。`x is Any` 对任意有效值都为真。

- `Any` 只放宽类型约束，不赋予操作能力。把 `Int` 或 `Str` 放进 `Any` 变量后，仍然只能执行其实际类型支持的操作；不在实际类型上的操作会产生运行期异常。
- `Any` 不能实例化，`Any()` 是运行期错误。它不是联合类型，也不把值转换成某种通用对象。
- 省略类型约束时，源码仍必须写出类型；需要“不约束”时应当显式写 `Any`（`let`/`const` 语句要求类型标注）。

## Bool

`Bool` 是枚举类型，只有 `False` 和 `True` 两个成员符号；两者默认可见，也可通过 `Bool.False`、`Bool.True` 作为枚举项访问，并可以用 `Bool` 作为类型约束。

- `if`/`elif`/`while` 的条件和 `and`/`or`/`xor` 的操作数必须实际是 `Bool`。`and` 和 `or` 短路；`xor` 不短路。结果仍是 `Bool`。
- `True is Bool` 为真；`Bool is Enum` 为真；`True is Symbol` 为真。`True is Enum` 为假，因为 `True` 是 `Bool` 的成员符号，不是枚举类型本身。
- `Bool` 没有实现 `Compare` 或 `Hash`：`==`/`!=` 按对象身份回退（`True == True` 为真、`True == False` 为假），排序比较仍不可用，且不能作为 `Dict`/`Set` 键；`Bool()` 也不是合法的构造形式。`not True` 为 `False`、`not False` 为 `True`（运行期对 Bool 符号的特判）；`and`、`or`、`xor` 是语言提供的布尔运算。
- 没有从 `Int`、`Str` 或其它类型到 `Bool` 的隐式转换。

## Int

`Int` 是任意精度有符号整数类。整数字面量产生 `Int`；`Int()` 产生零值。`Int` 值不可变，运算返回新值。

- 支持的运算：`+`、`-`、`*`、`/`、`%`、一元 `-`；按位 `~`、`&`、`^`、`|`；移位 `<<`、`>>`；以及六种比较。除法和取余向零截断，余数符号随被除数；除数为零报错。右移是算术右移，移位计数必须是非负 `Int`，左移超出可表示范围会报错。
- 比较结果都是 `Bool`。`Int` 提供 `Compare` 和 `Hash`，因此可以作为 `Dict`/`Set` 的键，也可以使用 `List.find` 等查找。
- `Int` 没有公开方法，不支持下标，也没有实现 `LogicNot`（`not 1` 是运行期错误）。
- 与 `Float` 之间只能用 `convert` 显式转换；没有内建的十进制字符串输出、字符串解析或 `to_i64` 操作。

## Float

`Float` 是 IEEE 754 binary64 浮点数类。浮点字面量产生 `Float`；`Float()` 产生 `+0.0`。值不可变，运算返回新值。

- 支持 `+`、`-`、`*`、`/`、一元 `-` 和六种比较；不支持 `%`、位运算或 `not`。
- 除零按 IEEE 754 产生无穷大或 `NaN`，不产生运行期错误。`-0.0 == 0.0` 为真；任一操作数为 `NaN` 时比较会产生运行期错误。
- `Float` 没有提供 `Hash`，不能作为 `Dict`/`Set` 键；也没有公开方法或下标操作。
- `Int` 与 `Float` 不隐式混算，必须用 `convert`。转换规则见“显式转换”。没有内建的字符串格式化、字符串解析或哈希操作。

## Str

`Str` 是不可变 UTF-8 字符串类。字符串字面量产生 `Str`；`Str()` 产生空串。字符串保存 Unicode 标量序列，字面量与构造都校验 UTF-8；字符串中可以包含 `\0`。

实例方法：

| 调用 | 结果 |
|---|---|
| `.length()` | Unicode 标量数量（不是字节数，也不是 grapheme cluster 数量） |
| `.size()` | UTF-8 字节数，不进行解码 |
| `.dup(count)` | 把字符串重复 `count` 次得到的 `Str`；`count` 为负数或结果溢出时报错 |
| `.iter()` | 新的迭代器，逐个产生单码点 `Str` |

类方法：

- `Str.char(code)`：把 `code`（`Int`）对应的 Unicode 标量编码为单字符 `Str`；非法码点报错。
- `Str.order(text)`：严格解码 `text` 并返回第一个码点的整数值；空串或非法 UTF-8 报错。

运算符与协议：`+` 进行字符串拼接；六种比较按 Unicode 码点字典序比较；`Str` 提供 `Compare` 和 `Hash`，可以作为 `Dict`/`Set` 键。`Str` 不提供下标、算术或 `not`。没有内建的查找子串、分割、数值解析或格式化方法。每次 `.iter()` 返回独立迭代器，迭代不会修改原字符串。

## List

`List{Elem}` 是可变的有序序列，元素必须满足 `Elem`。构造空列表使用 `List{Elem}()` 或 `List{}()`（`Elem` 为 `Any`）；直接调用裸泛型类 `List()` 是运行期错误。列表字面量 `[a, b]`（以及空字面量 `[]`）产生 `List{Any}`，不会自动推导更窄的元素类型。

方法：

| 调用 | 结果 |
|---|---|
| `.push(value)` | 在末尾追加；返回 `None` |
| `.pop()` | 删除并返回最后一个元素；空列表报错 |
| `.insert(index, value)` | 在下标 `index` 前插入；`index` 在 `[0, size]` 内；返回 `None` |
| `.remove(index)` | 删除并返回下标 `index` 的元素；`index` 在 `[0, size)` 内 |
| `.splice(index, count, other)` | 从 `index` 开始删除 `count` 个元素并插入 `other` 的元素，返回被删除元素组成的新 `List{Elem}`；`count` 为负或 `index` 越界报错，`count` 超出剩余长度时截断；`other` 的元素类型必须与当前列表一致，`other` 可以是自身 |
| `.find(value)` | 返回第一个与 `value` 相等的下标，没有则为 `-1` |
| `.size()` | 返回元素个数 |
| `.iter()` | 返回按顺序产生元素的迭代器 |

下标 `l[i]` 读取下标 `i` 的元素；`l[i] = value` 修改该位置。`i` 必须是非负 `Int` 且小于当前长度，元素值必须满足 `Elem`；越界、负数或类型不符都报错。下标写入不替换列表对象本身。

`List` 是可变对象，引用它的多个名字共享同一份序列。迭代按下标顺序返回元素；`find` 使用容器的相等性规则。`List` 没有 `Compare`；`==`/`!=` 按对象身份回退，不按内容比较，也没有排序、切片或深拷贝方法。

## Dict

`Dict{Key, Value}` 是保持插入顺序的键值映射。构造使用 `Dict{Key, Value}()` 或 `Dict{}()`（等价于 `Dict{Any, Any}()`）；直接调用裸泛型类 `Dict()` 是运行期错误。字典字面量 `{k: v, ...}` 非空，产生 `Dict{Any, Any}`；重复键在字面量构造时报错，空字典必须用 `Dict{}()` 构造，不能写成 `{}`。

- 键必须先满足 `Key` 类型实参，再满足 `Hash` 协议（Hashable）；所有接受 key 的操作（`insert`、`remove`、`has`、Index 读取与写入）都执行这两项检查。`Key` 为 `Any` 时不限制 key 类型。值必须满足 `Value`，写入时检查。
- 方法：

  | 调用 | 结果 |
  |---|---|
  | `.insert(key, value)` | 仅在键不存在时插入；键已存在时报错且不改写；成功返回 `None` |
  | `.remove(key)` | 删除并返回对应值；键不存在时返回 `None`，不报错 |
  | `.size()` | 返回键值对数量 |
  | `.has(key)` | 键是否存在，返回 `Bool` |
  | `.find(value)` | 按插入顺序查找第一个值相等的键；不存在时返回 `None` |
  | `.iter()` | 按键的插入顺序产生迭代器 |

- 下标 `d[key]` 在键不存在时返回 `None`，不报错；`d[key] = value` 在键不存在时插入、键存在时覆盖，写入会检查 Key 类型实参、Hashable 与 `Value`。Index 构造时 Key 类型不符或不满足 Hashable 都会报错。
- 迭代只产生键，不直接遍历值；`Dict` 在迭代期间被修改时结果未定义。没有排序方法，也没有 `Compare`；`==`/`!=` 按对象身份回退，不按内容比较。

## Set

`Set{Elem}` 是保持插入顺序的唯一元素集合，元素必须满足 `Elem` 和 `Hash` 协议。构造使用 `Set{Elem}()` 或 `Set{}()`（`Elem` 为 `Any`）；直接调用裸泛型类 `Set()` 是运行期错误。集合字面量 `{a, b}` 非空并产生 `Set{Any}`，重复元素在字面量构造时报错；空集合只能通过 `Set{}()` 构造。

- 方法：

  | 调用 | 结果 |
  |---|---|
  | `.insert(elem)` | 元素不存在时插入，返回 `None`；元素已存在时报错且不改写 |
  | `.remove(elem)` | 元素存在时删除并返回它；不存在时返回 `None`，不报错 |
  | `.size()` | 返回元素个数 |
  | `.has(elem)` | 元素是否存在，返回 `Bool` |
  | `.find(value)` | 按插入顺序返回与 `value` 相等的已存元素；不存在时返回 `None`；查询值不要求 Hashable |
  | `.iter()` | 按插入顺序产生元素 |

- `Set` 不提供下标，元素只能通过方法和迭代访问。
- 支持四种集合运算：`&`（交集）、`|`（并集）、`^`（对称差）、`-`（差集）。两个操作数的元素类型必须相同，结果总是新 `Set`，输入集合不变；结果允许为空。交集和差集按左操作数顺序，并集先左后右独有部分，对称差先左独有、再右独有。
- `Set` 没有 `Compare`；`==`/`!=` 按对象身份回退，不按集合内容比较；没有子集判断、排序或集合代数之外的运算。

## Exception

`Exception` 是内置异常类，实例成员为 `message: Str`（默认空串）与 `trace: Any`（默认 `None`）。`Exception()` 不带参数，初始 `message` 为空，`message` 可写。

- 可以 `raise` 任意非 `None` 对象；`raise None` 是空操作。`except` 按类型匹配，`Exception` 实例可被 `except Exception` 捕获；用户类可以 `mixin(Exception)` 继承这些成员并参与异常类型匹配。
- `Exception` 及其子类实例在抛出时会把抛出位置和帧深度写入 `trace`；`trace` 的具体结构不是语言契约，0.1.0 不提供完整的符号化调用栈。非 `Exception` 对象被抛出时没有 `message` 成员，入口只显示其类型名。
- `Exception` 没有公开方法，不提供 `Compare`、`Hash` 或下标。普通运行期错误使用 `builtin.Exception` 类型的异常载体，`except Any` 或 `except Exception` 可以捕获；这类错误的 `message` 通常为 `runtime error`。异常的抛出、捕获、重抛和 `finally` 规则见 [错误处理](error-handling.md)，未捕获异常在入口的报告方式见 [程序执行与运行时](execution-and-runtime.md)。

下面是一个完整示例，构造并捕获 `Exception`，检查 `message` 保留：

```biu
# 完整示例：Exception 对象
let handled: Any = 0
let e: Any = Exception()
e.message = 'missing'
try:
    raise e
except Exception as caught:
    if caught.message == 'missing':
        handled = 1
if handled == 1:
    pass
else:
    raise 1
```

## 综合示例

下面的完整示例覆盖基础值类型、`None`/`Any`、`Bool` 以及显式转换：

```biu
# 完整示例：基础内建类型与显式转换
let nothing: None = None
let anything: Any = 1
let anInt: Int = 7
let aFloat: Float = convert(anInt, Float)
let aStr: Str = 'ab' + 'cd'
let ok: Bool = True

if ok and (aStr.length() == 4):
    pass
else:
    raise 1

let back: Int = convert(aFloat, Int)
if (back == anInt) and (nothing is None) and (anInt is Int):
    pass
else:
    raise 1
```

下面的完整示例覆盖 `List`、`Dict`、`Set`，以及用 `for` 迭代容器：

```biu
# 完整示例：容器与迭代
let l: Any = List{Int}()
l.push(1)
l.push(2)
l[1] = 3
let sum: Any = 0
for x in l:
    sum = sum + x
if sum == 4:
    pass
else:
    raise 1

let d: Any = Dict{Int, Str}()
d.insert(1, 'one')
d[2] = 'two'
if d.has(1) and (d[1] == 'one') and (d.size() == 2):
    pass
else:
    raise 1

let s: Any = {1, 2}
let u: Any = s | {2, 3}
if u.has(3) and (s.size() == 2):
    pass
else:
    raise 1

let total: Any = sum
for k in d:
    total = total + k
for e in s:
    total = total + e
if total == 10:
    pass
else:
    raise 1
```

下面的完整示例覆盖类、接口、枚举与类型种类判断：

```biu
# 完整示例：类、接口、枚举与类型种类
class Base:
    let x: Int = 1

class Derived:
    mixin(Base)
    let y: Int = 2

interface HasX:
    let x: Int

enum Color:
    Red

let obj: Any = Derived()
if (obj is Base) and (obj is HasX) and (Int is Class) and (Bool is Enum) and (Color is Enum):
    pass
else:
    raise 1
```

## 当前限制

- `Bool` 没有 `Compare` 或 `Hash`：`==`/`!=` 按对象身份回退，排序比较不能使用，且仍不能作为容器键（`not True`/`not False` 可用）。这是当前实现缺口，不应当把 `Bool` 当作可用的容器键类型。
- `Int` 没有十进制输出或字符串解析；`Float` 没有字符串格式化、解析、`Hash` 或 `%`；`Str` 没有下标、查找子串、分割或数值解析。
- `Float` 的 `NaN` 比较会报错而不是返回 `False`；`Int` 与 `Float` 不隐式混算。
- `List` 没有排序、切片或深拷贝；`Dict` 没有排序和值迭代；`Set` 没有相等比较、子集判断或排序；`List`/`Dict`/`Set` 都不提供 `Compare`，`==`/`!=` 按对象身份回退，不按内容比较。
- 函数类型字面量不含实现，不能直接调用；具体函数值满足函数类型的规则见上文“类型种类”与《类型》。
- 0.1.0 没有联合类型或交叉类型的可书写语法。
- `Exception` 的 `trace` 不提供完整调用栈；普通运行期错误的 `message` 不包含具体诊断细节。
- 当前 `builtin` 之外的库接口尚未提供；语言没有标准输出/输入、文件、网络或并发内建操作。
