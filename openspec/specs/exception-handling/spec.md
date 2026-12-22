# exception-handling Specification

## Purpose

`exception-handling` 定义 Mobius 的 raise / try / except / finally 语句、统一异常状态、类型匹配、别名捕获、finally 清理与入口兜底。

## Requirements

### Requirement: raise 语句

`commonExp` 的语句层 MUST 接受 `raise <commonExp>`（`builtin/raiseStmt`，category 0）。求值表达式后：

- 值为 `None`（C NULL）时 MUST 为空操作：不置异常、不跳转、不产生返回值。
- 值非 None 时 MUST 求值一次并保存为当前异常对象；随后当前语句之后的正常代码不再执行，控制流 MUST 转入最近的 try 处理边界。
- raise 表达式本身的求值失败 MUST 保留该失败异常，不覆盖为新的 raise 对象。
- raise 对象可以是任意非 None 对象；不要求 `builtin.Exception` 子类。

#### Scenario: raise 普通对象

- **WHEN** 执行 `raise e`
- **THEN** `ctx` 保存 `e`，控制流进入最近的 try；无 try 时到入口边界

#### Scenario: raise None

- **WHEN** 执行 `raise None`
- **THEN** 不置异常，后续语句继续执行

### Requirement: try / except / finally 文法

语句 MUST 注册为：

- `tryStmt`: `commonBlock Keyword("try")`，属性 `{category=4, head=true, next=false, tail=false, tailable=false}`。
- `exceptStmt`: `commonBlock Keyword("except")` 加可选 `commonExp` 与可选 `Keyword("as") + Identifier()`，属性 `{4, false, true, false, true}`。
- `finallyStmt`: `commonBlock Keyword("finally")`，属性 `{4, false, false, true, true}`。
- `raiseStmt`: `None Keyword("raise") + commonExp`，category 0。

`as` MUST 成为保留关键字；`except` 的表达式与别名均可省略，但别名只能出现在表达式之后。

#### Scenario: 解析 except 形态

- **WHEN** 解析 `except:`、`except E:`、`except E as e:`
- **THEN** 分别得到无类型 / 类型 / 类型加别名三种 except

### Requirement: try 分组约束

一组 MUST 为 `try (except)* (finally)?`，至少含一个 except 或 finally。`try` 后直接结束、`finally` 后再接 except、重复 finally、except 在 finally 后 MUST 编译失败。

#### Scenario: 合法组合

- **WHEN** 解析 `try:` + 一个 `except:`、`try:` + `except E as e:` + `finally:`、`try:` + `finally:`
- **THEN** 分别形成合法 try 分组

#### Scenario: 非法组合

- **WHEN** `try` 后无 except/finally，或 `finally` 后出现 `except`
- **THEN** 编译期报错

### Requirement: except 匹配与别名

- 省略类型约束时 MUST 使用 `builtin.Any`。
- 匹配 MUST 用 `biu_obj_is_type(currentException, typeExpr)`；类型表达式按源码求值。
- 匹配成功后 MUST 先取出并清空全局异常，再执行别名绑定与分支体；别名作用域 MUST 仅限该 except 分支体。
- 匹配失败 MUST 继续尝试后续 except；全部失败时执行 finally（若有）并重新抛出原异常。
- 分支体新产生的异常 MUST 由后续 except 继续匹配，不得被当前 except 再次捕获。
- 类型表达式求值失败 MUST 作为异常传播到后续 except / finally，不得静默不匹配。

#### Scenario: 类型匹配

- **WHEN** `raise Int(1)` 后进入 `except Int as e:`
- **THEN** 匹配成功，`e` 为该 Int，全局异常被清空

#### Scenario: 继续处理

- **WHEN** `except Any:` 分支体内再次 `raise`，后面还有 `except`
- **THEN** 后继 except 能匹配新异常

#### Scenario: 不匹配

- **WHEN** 异常对象类型不满足任何 except 约束
- **THEN** 执行 finally 后重新抛出，外层 try / 入口可继续处理

### Requirement: finally 在所有退出路径执行

`finally` MUST 在以下路径各执行一次：正常完成、异常传播、`return`、`break`、`continue`。嵌套 try 时 MUST 由内向外依次执行经过的 finally。由异常传播进入时，原异常及 trace MUST 在 finally 执行前保存，且 MUST 不干扰 finally 体内后续语句；finally 正常完成后 MUST 恢复原异常并继续原退出路径（返回原值 / 跳到原目标 / 重抛原异常）。finally 自身产生新异常、`return`、`break`、`continue` MUST 覆盖原异常或原退出路径。

#### Scenario: 异常后 finally

- **WHEN** try 体抛异常且无匹配 except
- **THEN** finally 执行，然后原异常重新抛出

#### Scenario: return 前 finally

- **WHEN** try 体内 `return x`
- **THEN** 先执行 finally，再返回 x（除非 finally 自己 return/raise）

#### Scenario: break/continue 前 finally

- **WHEN** try 位于循环内且执行 `break` / `continue`
- **THEN** 先执行跨过的 finally，再跳到循环目标

#### Scenario: 异常进入后 finally 完整执行

- **WHEN** try 体抛异常且无匹配 except，finally 体包含多条顺序语句
- **THEN** finally 的全部语句按顺序执行，随后原异常继续传播

#### Scenario: finally 新异常覆盖原异常

- **WHEN** try 体抛异常且无匹配 except，finally 体又抛出另一个异常
- **THEN** 外层处理器观察到 finally 的新异常，而不是原异常

#### Scenario: finally 的 return 覆盖原异常

- **WHEN** try 体抛异常且无匹配 except，finally 体执行 `return`
- **THEN** 原异常不继续传播，函数返回 finally 指定的值

### Requirement: 全局异常传播与入口兜底

- 异常 MUST 经 `ctx` 全局状态传播到最近的 try；没有 try 时 MUST 传播到函数调用方，最终到程序入口边界。
- 程序入口（生成的 init 入口）MUST 捕获未处理异常：将异常类型 / message / stacktrace 报到 stderr，清空异常并正常返回。
- 被 import 的模块 init MUST 不执行入口兜底（通过 entry 深度保护），其异常继续传给导入方。
- `raise None` MUST NOT 触发入口兜底。

#### Scenario: 无 try 传播

- **WHEN** 函数内 raise 且函数内无 try
- **THEN** 调用方能看到异常，并可由调用方的 try 捕获

#### Scenario: 入口兜底

- **WHEN** 顶层 init 结束后仍有未捕获异常
- **THEN** stderr 输出异常信息，`ctx` 异常清空，init 正常返回

### Requirement: builtin.Exception 与 stacktrace

- MUST 新增默认可见 `builtin.Exception` class（导出下标 25，`BIU_BUILTIN_COUNT` 27），含 `message: Str`（默认 `""`）与 `trace: Any`（默认 None）成员；用户类可 `mixin(builtin.Exception)`。
- `raise` 非 None 对象时 MUST 在 `ctx->exceptionTrace` 记录 raise 处源码位置（文件 / 行 / 列）与当前帧深度；对象为 `builtin.Exception` 子类时 MUST 同步写入 `trace`。
- 旧错误路径 MUST 在错误点通过 `biu_exception_set_legacy` 把 `ctx->exception` 设置为通用 `builtin.Exception`（message 表明运行期错误，trace 可为空）；不得再通过 `ctx->error` 承载错误。
- `ctx->exception` 在 class 尚未初始化时 MAY 保存内部 bootstrap 标记；首次 `current/take` 在 class 可用时 MUST 物化为通用 `builtin.Exception`。该标记不是第二个错误字段。
- `ctx->exception` 与 `ctx->exceptionTrace` MUST 受 GC 根保护，异常挂起期间执行 GC 不得丢失对象。

#### Scenario: 基类与 mixin

- **WHEN** 用户类 `class E: mixin(builtin.Exception)` 实例化并 raise
- **THEN** `except builtin.Exception` 能匹配，且 `trace` 非 None

#### Scenario: 既有错误可捕获

- **WHEN** try 体内发生既有运行期错误
- **THEN** 错误在发生点写入 `ctx->exception`（通用 Exception），`except Any` 可直接捕获

#### Scenario: GC 存活

- **WHEN** 异常挂起时执行两轮 GC
- **THEN** `ctx->exception` 仍指向有效异常对象

### Requirement: 兼容性与检查点

- `runtime_ctx` MUST NOT 再有 `error` 字段；异常唯一载体为 `ctx->exception`（NULL = 无异常）。
- 异常/错误 MUST 是粘性的：`ops` 等运行时入口 MUST NOT 清空异常；只有 `except` 捕获、显式清除、入口边界，或 `finally` 执行所需的受控保存/恢复可以暂停、恢复异常状态。
- 异常检查 MUST 按“表达式求值中的异常检查点”执行；语句边界检查 MAY 保留作补充，但 MUST NOT 延迟失败点的转交或允许失败后的子表达式继续求值。
- `raise` / try 的 AST、`$IR` 节点 MUST 使用新 id/rule，不改变既有 node 的 id 与语义。

#### Scenario: 无 try 代码

- **WHEN** 编译不含 raise/try 的程序，并在一处表达式求值中产生运行期异常
- **THEN** 程序仍可编译；异常在失败点经函数异常出口传播，失败点之后的表达式不再执行

#### Scenario: 语句边界停止

- **WHEN** try 体内某语句抛出异常
- **THEN** 该语句之后的 try 体语句不执行，直接进入 except 匹配

#### Scenario: 入口清错不再吞异常

- **WHEN** try 体内先发生旧运行期错误，随后还有一次普通运行时调用
- **THEN** 该调用入口不清空 `ctx->exception`，try 仍能捕获原错误

#### Scenario: finally 清理期间受控暂停

- **WHEN** 异常待处理且控制流进入 finally
- **THEN** 原异常在 finally 执行期间处于保存状态，不受普通运行时调用的粘性检查阻断；finally 正常完成后恢复

#### Scenario: finally 期间新异常不被旧异常吞掉

- **WHEN** finally 执行期间产生新的 raise 或运行期错误
- **THEN** 新异常覆盖保存的原异常，不以“已有异常”为由丢弃新异常

#### Scenario: 表达式失败仍执行经过的 finally

- **WHEN** 表达式求值在 try 内失败，且该 try 带有 finally
- **THEN** 失败点立即转交处理链，经过的 finally 按既有异常传播规则执行

### Requirement: 表达式求值中的异常检查点

在表达式求值中，每个可能设置待处理异常的运行期操作返回后、任何后续求值或副作用发生前，MUST 检查待处理异常并立即转入最近的 try 处理链或函数异常出口。失败操作之前已经完成的副作用 MUST 保留且 MUST NOT 回滚；失败操作之后的子表达式、实参、运算符和调用 MUST NOT 继续执行。

#### Scenario: 失败点后的子表达式不再执行

- **WHEN** try 体内求值由 `mark(1)`、`mark(fail())`、`mark(2)` 组成的表达式，其中 `mark` 记录实参、`fail` 抛出异常
- **THEN** 控制流进入 except 后，记录只包含失败前已执行的 `1`；外层 `mark(fail())` 和 `mark(2)` 不再执行

#### Scenario: 失败前副作用不回滚

- **WHEN** 表达式在抛出异常前已经修改模块状态或对象成员，异常随后被捕获
- **THEN** 已完成的修改仍然可见，不因表达式求值被中断而撤销

#### Scenario: 无 try 时立即向函数出口传播

- **WHEN** 不含 try 的函数在表达式求值中遇到运行期失败
- **THEN** 该函数立即以异常状态退出，不继续执行该表达式后面的求值或该语句后面的代码，调用方可以观察到异常

#### Scenario: 失败点后的实参不继续求值

- **WHEN** 调用表达式在求值 callee 或前面的实参时已经产生异常，后面还有带副作用的实参表达式
- **THEN** 后续实参不求值，调用不建立在失败操作之后的副作用上
