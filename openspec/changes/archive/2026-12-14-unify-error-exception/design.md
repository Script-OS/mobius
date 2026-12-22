# Design

## Context

上一轮已经实现了 `ctx->exception` / `exceptionTrace` / `entryDepth`、`builtin.Exception`、raise/try/except/finally、入口兜底和 `entryDepth` 保护。但旧运行期错误仍写各自的静态哨兵到 `ctx->error`，并靠 `biu_exception_pending` 在 try/入口边界物化为通用 Exception。

当前代码中 `ctx->error` 约有 142 处读写，24 处 `ctx->error = NULL` 入口清理；`ctx->exception` 是新的权威状态。两套状态并存导致：

- 旧错误要等到边界才成为 Exception，`except` 的直接捕获语义不够统一；
- ops 入口清理会丢弃旧错误；
- 异常对象不在 GC 根中（GC 只从 pin 根与帧链出发，不扫描 `runtime_ctx` 字段）；
- `ctx->error` / `ctx->exception` 的优先级与覆盖语义容易分叉。

## Goals / Non-Goals

**Goals**

- `runtime_ctx.error` 删除；`ctx->exception` 成为唯一异常载体。
- 旧错误路径在错误点产生/设置通用 `builtin.Exception`；不覆盖已有异常（粘性）。
- 移除所有 ops 入口的 `ctx->error = NULL`；异常只在 except 捕获、显式清除或入口边界清空。
- 为 `ctx->exception` / `exceptionTrace` / 通用模板提供 GC 根。
- 保持 raise/try/except/finally、入口报告、import entryDepth、无 try 代码生成形状与 List/Dict/控制流契约不变。

**Non-Goals**

- 不新增语法、异常子类、异常原因链、完整调用栈符号化。
- 不把每个旧错误改成语义不同的子类；旧错误统一为通用 `builtin.Exception`（message 表示运行期错误）。
- 不改变 `raise` 接受任意非 None 对象的规则。

## Decisions

### D1：唯一字段与内部根

`runtime_ctx`：

```c
biu_ptr exception;       // NULL = 无；否则异常对象（或早期 bootstrap 标记）
biu_ptr exceptionTrace;  // raise site trace
uint32_t entryDepth;
biu_ptr exceptionRoot;   // 内部 GC 根：pin 的 tuple
```

删除 `error`。`exceptionRoot` 为内部字段（size 3）：

| 槽 | 内容 |
|---|---|
| 0 | 当前 exception（与 `ctx->exception` 同值） |
| 1 | 当前 trace（与 `ctx->exceptionTrace` 同值） |
| 2 | 通用 Exception 模板/兜底（builtin init 后创建） |

`biu_runtime_ctx_init` 创建并 pin 该 tuple；所有异常设置/清空同步写入 tuple 槽位。GC 从 pin 的 tuple 追踪对象；无需按对象 owner 做 pin/unpin，避免“多个持有者共享同一对象”的引用计数问题。上下文生命周期结束/state 释放时整图回收。

### D2：旧错误入口

新增 `biu_exception_set_legacy(runtime_ctx *ctx)`：

1. `ctx->exception != NULL` → 直接返回（粘性；已有异常优先）。
2. 若通用模板已创建 → `ctx->exception = template`（共享旧错误对象）。
3. 否则若 `builtin.Exception` class 可用但仍无模板 → 尝试创建模板；成功则使用并写入 root slot 2；失败则退回 bootstrap 标记。
4. class 尚未初始化（builtin init 早期）→ `ctx->exception = BIU_EXCEPTION_BOOTSTRAP` 内部标记。

`biu_exception_current`：

- `NULL` → NULL。
- bootstrap 标记 → 若 class 可用，创建/取得通用模板并替换；否则返回 NULL（入口报告只能输出“unknown bootstrap error”）。
- 其他 → 对象。

`biu_exception_take`：返回 `current` 的对象并清空 exception / trace / root 槽；bootstrap 标记在 take 时尽量物化，物化失败返回 NULL 但清空状态。

`biu_exception_pending` 只判断 `ctx->exception != NULL`；不再读 `error`。

**为什么共享通用模板**：旧错误路径可能在 OOM 路径上，不能保证每次分配成功；共享一个上下文级 `builtin.Exception` 模板可以避免错误处理递归分配。代价是多次旧错误可能拿到同一个通用对象（旧错误本来没有逐点消息），显式 `raise` 的对象仍各自唯一。`ctx->exceptionTrace` 对旧错误不写入（无 raise 位置），入口报告仍可显示类型/message。

### D3：移除哨兵与清理入口

- 删除各文件中的 `*_error_sentinel` 与局部 `*_error(ctx)`，替换为 `biu_exception_set_legacy(ctx)`（或语义等价的统一 helper）。
- 删除 ops / call / type_sys / builtin 等所有 `ctx->error = NULL` 入口清理。异常状态为粘性；需要“本次调用是否失败”的判定一律比较 `ctx->exception` 是否较 prior 变化。
- `const biu_ptr prior = ctx->error` → `const biu_ptr prior = ctx->exception`；判断 `ctx->exception != prior`。
- 现有“只置不清”纪律升级为统一异常纪律：运行时入口不清异常；错误写入不覆盖已有异常。
- 调用方在装配/返回检查处读 `ctx->exception != NULL`；`biu_call` / `biu_import` / `biu_invoke` / 类型判定等仍返回 NULL/false 并保留异常。

**注意**：旧代码中有些入口清除是为了让当前调用自身从 NULL 开始；粘性后，如果调用前已有异常，调用方应优先分支/传播，不应继续调用。生成代码已有 try 语句边界检查；C API 调用方（测试/宿主）必须先处理 pending 再调用新操作。设计文档与测试要明确这一点。

### D4：异常对象的产生

- `raise`：保持原有路径，设置 `ctx->exception` 为 raise 对象并记录 trace；若当前已有异常，正常生成代码不会执行 raise；C API 直接调用时 `biu_exception_raise` 不覆盖已有异常（与粘性一致）。
- 旧错误：通用模板（`message = "runtime error"`，`trace = NULL`），不记录调用栈位置。
- `builtin.Exception` class 创建后，由 `biu_exception_init_runtime(ctx)`（builtin init 末尾）创建模板并写入 root slot 2。若 builtin init 早期失败，exception 可为 bootstrap 标记；后续 `biu_exception_current` 物化。
- bootstrap 标记是运行时内部常量，不是用户可见对象，也不是第二个字段；class 初始化完成后不得再出现在正常 catch/entry 报告中。

### D5：入口与 import

- `biu_exception_entry_boundary` 仍只在 `entryDepth == 0` 时报告并清空。
- `biu_import` 仍以 `entryDepth++/--` 包住模块 init；失败判断从 `ctx->error` 改为 `ctx->exception != NULL`。
- 入口报告若遇到 bootstrap 标记（极早期失败），打印 `uncaught bootstrap error` 并清空；不创建第二个错误字段。

### D6：GC 根

- `exceptionRoot` 在 `biu_runtime_ctx_init` 创建（pin=true）。若分配失败，异常 state 可能无法持久化；该极端路径保留 bootstrap 标记并继续，不引入 `ctx->error`。
- 设置 exception/trace 时同步写 root tuple 槽位；清空时同步清空。
- 测试：异常挂起后两轮 `GCCollect`，`ctx->exception` 与 `trace` 仍有效，并可被 `except` 捕获。

### D7：测试与兼容性

- 更新所有测试中的 `ctx.error` / `ctx->error` 断言为 `ctx.exception` / `biu_exception_pending`；`ctx` 字段删除后必须编译期暴露遗漏。
- 旧错误测试改为：错误点后 `biu_exception_pending` 为真，`current` 是 `builtin.Exception`，`except Any` 能捕获。
- 新增粘性测试：旧错误后调用普通 ops 入口，异常仍存在；try 捕获成功。
- 新增 ops 入口不再清错测试：`ctx->exception` 在每个入口前后指针不变（或错误对象不变）。
- 现有 JIT 错误测试通过 `entryDepth=1` 验证传播；入口测试通过 `entryDepth=0` 验证报告/清空。
- 无 try 代码生成形状不变；只有 runtime 错误状态字段改变。

## Risks / Trade-offs

- **粘性改变 C API 行为**：某些旧测试/宿主代码依赖 ops 入口清错；必须同步更新，且调用方应先处理 pending。迁移任务中包含全量 grep 与测试修正。
- **共享通用 Exception 对象**：旧错误对象可能复用；不保证每次旧错误 identity 唯一。需要消息/identity 的代码应显式 `raise` 一个对象。若后续需要逐点 identity，可再改为分层对象并在 `exceptionRoot` 增加模板池。
- **bootstrap 标记**：在 builtin 初始化极早期仍是内部哨兵，不是完全的对象化；这是 class 尚不存在的技术边界，但不再有 `ctx->error` 字段。
- **异常 GC 根**：`exceptionRoot` 是 ctx 生命周期内 pin 的 tuple；上下文销毁/state 释放时回收。若宿主长期复用栈上 ctx 但不重置，旧 tuple 时长与 state 一致；与现有 `moduleCache` 等 pin 资源同模式。
- **错误明细**：旧错误仍只有通用 message；细分错误类型/消息留后续。

## Migration Plan

1. 删除 `error` 字段、增加 `exceptionRoot`；实现 legacy setter/bootstrap/current/take、GC 根同步。
2. 机械替换所有旧哨兵写入与 `ctx->error` 读取；删除所有入口清错；编译期找出遗漏。
3. 更新 `biu_call` / `biu_import` / `biu_invoke` / `entry_boundary` 与运行时测试。
4. 补粘性 / GC / 旧错误捕获测试，跑全量 ctest。
5. 更新文档与计数；验证 OpenSpec。
