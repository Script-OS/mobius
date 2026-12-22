# Spec Delta

## MODIFIED Requirements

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

### Requirement: 兼容性与检查点

- `runtime_ctx` MUST NOT 再有 `error` 字段；异常唯一载体为 `ctx->exception`（NULL = 无异常）。
- 异常/错误 MUST 是粘性的：`ops` 等运行时入口 MUST NOT 清空异常；只有 `except` 捕获、显式清除、入口边界，或 `finally` 执行所需的受控保存/恢复可以暂停、恢复异常状态。
- 没有 try 的代码 MUST 保持既有生成形状；新增单字段异常状态不改变 List / Dict / 控制流 / 调用协议。
- try 体 MUST 在语句边界检查全局异常；异常存在时 MUST 立即转入处理链，不继续执行后续语句。
- `raise` / try 的 AST、`$IR` 节点 MUST 使用新 id/rule，不改变既有 node 的 id 与语义。

#### Scenario: 无 try 代码

- **WHEN** 编译不含 raise/try 的程序
- **THEN** 生成结果与变更前一致（除入口兜底检查外）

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
