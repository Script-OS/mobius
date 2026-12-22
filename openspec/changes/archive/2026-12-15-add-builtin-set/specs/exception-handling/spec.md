# Spec Delta

## MODIFIED Requirements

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
