# Spec Delta

## ADDED Requirements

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

## MODIFIED Requirements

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
