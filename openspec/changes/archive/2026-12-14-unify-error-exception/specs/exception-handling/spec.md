# Spec Delta

## MODIFIED Requirements

### Requirement: builtin.Exception 与 stacktrace

- MUST 新增默认可见 `builtin.Exception` class（导出下标 25，`BIU_BUILTIN_COUNT` 26），含 `message: Str`（默认 `""`）与 `trace: Any`（默认 None）成员；用户类可 `mixin(builtin.Exception)`。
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
- 异常/错误 MUST 是粘性的：`ops` 等运行时入口 MUST NOT 清空异常；只有 `except` 捕获、显式清除或入口边界可以清空。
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
