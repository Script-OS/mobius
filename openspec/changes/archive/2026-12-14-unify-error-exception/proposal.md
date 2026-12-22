# Proposal

## Why

`raise/try/except/finally` 已加入，但既有运行期错误仍走 `ctx->error` 静态哨兵：既没有异常对象，也不会被 `except` 捕获；`ctx->error` 与 `ctx->exception` 还在维护两套状态。`ops` 入口的 `ctx->error = NULL` 还会清掉旧错误，破坏异常语义；同时异常对象当前未纳入 GC 根。

需要把旧错误路径统一到新的异常载体，让所有错误都走同一套 `ctx->exception` 状态。

## What Changes

- 删除 `runtime_ctx.error`；**唯一异常状态为 `ctx->exception`**（NULL = 无）。`ctx->exceptionTrace` / `entryDepth` 保留。
- 所有旧错误路径（call / ops / type_sys / bigint / str / flt / list / dict / builtin）不再写各自哨兵，统一经 `biu_exception_set_legacy(ctx)` 设置一个通用 `builtin.Exception`：
  - 不覆盖已有异常（粘性）；先发生的异常优先。
  - 运行时尚未初始化 `builtin.Exception` 或分配失败时，允许在 `ctx->exception` 放置内部 bootstrap 标记；后续 `current/take` 在 class 可用时物化，不引入第二个 `ctx->error` 字段。
- 异常/错误改为**粘性**：移除所有 `ops` 入口的 `ctx->error = NULL`；异常只在被 `except` 捕获、显式清除或入口边界清空。
- 旧错误检查点从 `ctx->error != NULL` 改为 `ctx->exception != NULL` / `biu_exception_pending`；需要 `prior` 比较的调用方改为比较 `ctx->exception` 指针。
- 为异常状态补齐 GC 根：新增内部 `exceptionRoot`（pin 的 tuple，保存当前异常、trace、通用 Exception 模板/兜底），确保异常挂起期间执行 GC 不会回收对象。
- 保留 `raise` 任意非 None 对象、`builtin.Exception`（message / trace）、`entryDepth` 入口边界和 import 保护；语义不变。
- `docs/runtime/exception.md`、`docs/runtime/call.md`、`docs/compile.md` 等更新为单字段模型。

## Capabilities

### New Capabilities

无：本变更修改既有 `exception-handling` 运行期语义。

### Modified Capabilities

- `exception-handling`: 旧错误路径统一使用 `ctx->exception`；删除 `ctx->error`；异常粘性；GC 根；保留 raise/try/except/finally 语义。

## Impact

- **修改**：`src/biu_rt/call.h`（删除 `error`、增加内部根字段）、`call.c`、`ops.c`、`type_sys.c`、`bigint.c`、`str.c`、`flt.c`、`list.c`、`dict.c`、`builtin.c`、`exception.c`、`module_cache.c`、`import` 路径及所有 `ctx->error` 读取/写入点。
- **测试**：`test/exception_test.cpp`、`test/builtin_test.cpp` 及所有断言 `ctx.error` 的 JIT/运行时测试改为 `ctx.exception` / `biu_exception_pending`；新增粘性、ops 清错、GC 存活、旧错误捕获测试。
- **不影响**：语法、`$IR` 形状、try/except/finally lowering、`raise` 语义、入口报告格式、List/Dict/控制流生成形状。
