# Tasks

## 1. Runtime state and roots

- [x] 1.1 `call.h` / `call.c`：删除 `runtime_ctx.error`，保留 `exception` / `exceptionTrace` / `entryDepth`；增加内部 `exceptionRoot` 并在 `biu_runtime_ctx_init` 创建 pin tuple。
- [x] 1.2 `exception.c` / `exception.h`：重写 pending/current/take/clear/rethrow 为单字段模型；新增 `biu_exception_set_legacy`、通用 Exception 模板/bootstrap 标记与 `biu_exception_init_runtime`；所有状态同步写 `exceptionRoot`。
- [x] 1.3 `builtin.c`：Exception class 创建后初始化通用模板；更新 `exceptionRoot` 槽；保证 early bootstrap 可被 `current` 物化。

## 2. Legacy error paths

- [x] 2.1 删除 `call.c` / `ops.c` / `type_sys.c` / `bigint.c` / `str.c` / `flt.c` / `list.c` / `dict.c` / `builtin.c` / `exception.c` 的静态 `error_sentinel` 与局部 error helper，全部改用 `biu_exception_set_legacy`。
- [x] 2.2 全量替换 `ctx->error` 读取为 `ctx->exception` / `biu_exception_pending`；`prior` 比较改为 exception 指针；修正 `biu_call` / `biu_import` / `biu_invoke` / 类型判定 / 模块缓存的错误传播。
- [x] 2.3 删除所有 `ctx->error = NULL` 入口清错（ops / call / type_sys / builtin 等）；实现异常粘性并补注释。

## 3. Tests and behavior

- [x] 3.1 更新现有测试中所有 `ctx.error` / `ctx->error` 断言为 `ctx.exception` / `biu_exception_pending`；确保工程重新编译暴露遗漏。
- [x] 3.2 新增测试：旧错误在错误点直接成为通用 `builtin.Exception`、`except Any` 直接捕获、ops 入口不清异常、已有异常不被后续旧错误覆盖。
- [x] 3.3 新增 GC 测试：异常挂起后两轮 `GCCollect`，异常对象与 trace 仍有效，可在 try 中捕获。
- [x] 3.4 跑全部 ctest / JIT；确认无 try 生成形状、raise/try/finally、入口报告、import entryDepth、List/Dict/控制流契约不变。

## 4. Documentation and validation

- [x] 4.1 更新 `docs/runtime/exception.md`、`docs/runtime/call.md`、`docs/runtime/runtime.md`、`docs/builtin.md`、`docs/PROJECT_OVERVIEW.md` / `docs/roadmap.md`：单字段模型、粘性、GC 根、移除 error。
- [x] 4.2 验证 `openspec validate "unify-error-exception" --type change --strict` 与 `openspec validate --specs`；确认 `exception-handling` 主 spec 的修改要求与实现一致。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
