# 错误处理

Mobius 使用异常对象统一表示显式抛出的异常和运行期错误。未被捕获的异常会沿着调用关系向外传播，直到被某个 `try` 处理，或者到达程序入口边界。

异常处理只影响控制流；它不是事务机制，也不是 C++ 风格的栈展开。

## `raise`

`raise` 抛出异常：

```biu
# 片段
raise expression
```

`raise` 后面**必须**有表达式，没有裸 `raise`。表达式只求值一次：

- 表达式本身求值失败时，保留该失败产生的异常，不再用新的值覆盖它。
- 表达式的值为 `None` 时是空操作：不设置异常，继续执行后续语句。
- 表达式的值为非 `None` 时，该对象成为当前待处理异常，控制流转到同一函数中最近的 `try`；没有 `try` 时离开当前函数并传播给调用方，最终可能到达程序入口。
- 任何非 `None` 对象都可以被抛出，不要求它是 `Exception` 的实例或子类。

同一时间只保留一个待处理异常。已经存在待处理异常时，后续的 `raise` 或新的运行时错误不会替换它；这一规则在 `finally` 中尤其重要，见下文。

## 异常对象与 `as`

`Exception` 是默认可见的类，可以像普通类一样实例化和继承。程序入口报告这个类型时显示的类型名是 `builtin.Exception`。它有两个实例成员：

| 成员 | 类型 | 默认值 | 含义 |
|---|---|---|---|
| `message` | `Str` | `""` | 供程序读取或由程序入口打印的消息 |
| `trace` | `Any` | `None` | 最近的抛出位置信息 |

用户类可以通过 `mixin(Exception)` 继承异常基类，规则见[类](classes.md)。

```biu
# 片段
let e: Any = Exception()
e.message = "boom"
raise e
```

抛出非 `Exception` 对象也是合法的。这类对象没有 `message` 与 `trace` 成员；程序入口会按它的类型名报告异常，没有消息文本。只有 `Exception` 及其子类的实例会把抛出位置信息同步写入 `trace` 成员。

`except` 分支可以用 `as` 给捕获到的异常对象起一个名字：

```biu
# 片段
try:
    raise e
except Exception as ex:
    message = ex.message
```

别名是只在该处理分支体内可见的局部变量，指向捕获到的对象。异常对象在进入处理分支前已经从待处理状态取出，因此别名可用，而在分支体内不再有“当前异常”；需要重新抛出时可以写 `raise ex`。

## `try` / `except` / `finally`

```biu
# 片段
try:
    statements
except TypeExpression as name:
    statements
except:
    statements
finally:
    statements
```

语法和分组约束：

- 一组 `try` 后面必须至少有一个 `except` 或一个 `finally`；只有 `try` 主体的写法不合法。
- `except` 可以有零个或多个；`finally` 至多一个，并且必须是最后一个分支。`finally` 之后不得再出现 `except`，`try` 之后不得直接出现 `finally` 之外的分支。
- `except` 的类型表达式可以省略，省略时等价于 `Any`；`as` 别名只能写在有类型表达式之后，不能写成 `except as e:`。
- 不支持 `try … else`。

在 `try` 的主体中，每条语句执行后都会检查是否有待处理异常；如果有，就立即进入 `except` 匹配，主体中剩余的语句不再执行。匹配按源码顺序从上到下进行，使用异常对象与 `except` 类型表达式做类型判定（判定规则与 `is` 一致）。第一个匹配的分支被执行，之后的 `except` 分支不会再参与本次匹配。

如果没有分支匹配，则执行 `finally`（如果有），然后原异常继续向外传播。`except:` 没有类型约束，等价于 `except Any:`，会匹配任意异常对象；因此它通常应写在最后。

处理分支中产生的新异常不会被当前分支重新捕获；同一 `try` 中排在后面的 `except` 分支会继续匹配这个新异常。例如：

```biu
# 片段（假定 result 已声明）
try:
    raise 1
except Int:
    raise 2
except Int as e:
    result = e      # 捕获到 2
```

如果新异常也没有匹配后续分支，则按上一条规则经 `finally` 继续向外传播。

需要重新抛出已捕获的异常时，在分支体内使用 `raise e`。没有不带表达式的 `raise`。

### `finally`

`finally` 在以下离开 `try` 的路径上都会进入：正常执行完、异常向外传播、`return`、`break`、`continue`。嵌套的 `try` 会按由内向外的顺序经过各自的 `finally`。

没有异常正在传播时，`finally` 的正常行为是：

- 执行其语句体，直到正常结束或产生新的异常。
- 正常结束时恢复原来的离开路径：继续执行 `try` 之后的语句、返回原来的返回值、跳到原来的 `break`/`continue` 目标，或继续传播原来的异常。
- 如果 `finally` 自身执行 `return`、`break` 或 `continue`，则它取代原来的返回或跳转。
- 如果 `finally` 自身 `raise` 或产生新的运行时错误，则新异常成为当前异常并向外传播。

`return` 的取值表达式在进入跨过的 `finally` 之前已经求值；`finally` 正常结束不会重新计算该值。若 `finally` 自身返回，则使用 `finally` 中的返回值。

**当前限制。** 只要异常处于待处理状态，`finally` 在每条语句执行后都会检查异常并停止，剩余语句不会执行。因此异常传播经过 `finally` 时，通常只执行其第一条语句，随后原异常继续向外传播；`finally` 中途产生的新异常同样会让后续的 `finally` 语句不再执行。若进入 `finally` 时已有待处理异常，该异常是粘性的：`finally` 中执行到的 `raise` 或新的运行时错误不会替换它。若 `finally` 的第一条语句是 `return`、`break` 或 `continue`，待处理异常仍然保留，调用方或程序入口仍会看到原异常。因此，在 0.1.0 中，若清理逻辑必须在异常路径上执行，应当把它放在 `finally` 的第一条语句中（或集中在一个调用里）。

下面示例展示在无待处理异常时，`finally` 如何配合 `return`、`break`、`continue` 执行：

```biu
# 完整示例
let log: Any = 0

for i in [1, 2]:
    try:
        continue
    finally:
        log = log + 1

for i in [1, 2]:
    try:
        break
    finally:
        log = log + 1

def f() -> Any:
    try:
        return 5
    finally:
        log = log + 10

let v: Any = f()
# 执行后 log 为 13，v 为 5
```

下面是一个完整的 `try`/`except`/`finally` 示例，展示别名、`finally` 和异常向外传播：

```biu
# 完整示例
let caught: Any = 0
let log: Any = 0

try:
    raise 1
except Int as e:
    caught = e
finally:
    log = 7

try:
    try:
        raise 2
    finally:
        log = 8
except Int as e:
    caught = caught + e

# 执行后 caught 为 3，log 为 8
```

## 传播与重抛

异常从发生点向最近的 `try` 传播；当前函数没有处理它的 `try` 时，函数以异常结束，调用方代码继续检查该异常。若异常发生在某个表达式求值过程中，处理发生在所在语句结束之后：表达式失败前已经发生的副作用不会回滚。

没有 `try` 的 `raise` 会一直传播到程序入口。被 `import` 的模块在初始化时不单独执行入口兜底；它的异常会传播给导入方。

程序入口对最终未捕获的异常执行以下动作：

- 向标准错误打印一行 `uncaught <类型名>: <消息>`；如果异常有抛出位置信息，再打印一行位置和帧深度信息。
- 清空该异常。
- 以非零状态结束程序。

`raise None` 不会设置异常，因此也不会触发入口边界。

```biu
# 完整示例（预期以非零状态退出）
let e: Any = Exception()
e.message = "boom"
raise e
```

以上程序未捕获异常，运行时会报告 `uncaught builtin.Exception: boom` 并以非零状态退出。

## trace 的当前限制

- trace 只记录最近一次显式 `raise` 的源位置（行、列）和帧深度，不包含完整的调用栈、函数名链或符号化的栈帧。尚未实现完整调用栈。
- 由运算符、类型约束、下标越界等运行期操作产生的错误使用通用的 `Exception`，其消息为 `runtime error`，没有抛出位置；这类错误可以被 `except Any` 或 `except Exception` 捕获。
- 对于 `Exception` 子类，抛出位置会写入实例的 `trace` 成员；非 `Exception` 对象没有该成员，但程序入口仍会保留控制流上的抛出位置信息。
- 重新 `raise e` 会按新的 `raise` 位置更新记录；入口报告的并不一定是对象第一次被抛出的位置。

## 当前限制汇总

- 异常检查发生在语句边界，不是表达式内部的栈展开；异常前已完成的部分副作用不会回滚。
- 没有裸 `raise`，没有 `try … else`。
- 异常对象不要求是 `Exception`，任意非 `None` 对象均可抛出。
- 待处理异常是粘性的：已有异常时，新的 `raise` 和运行时错误不会覆盖它。
- 有待处理异常时，`finally` 只执行第一条语句，后续语句不会执行；详见上文。
- trace 只有抛出位置和帧深度，没有完整调用栈；运行期错误没有抛出位置。
