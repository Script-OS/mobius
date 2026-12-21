# 运行期异常（exception）

> 状态：**已实现**。`ctx` 异常状态、`builtin.Exception`、legacy 错误规范化、trace、入口边界。
> 文法 / 语义见 [grammar/exception.md](../grammar/exception.md)。

---

## 1. 上下文状态

`runtime_ctx` 追加：

| 字段 | 含义 |
|---|---|
| `exception` | 唯一异常/错误载体；NULL = 无 |
| `exceptionTrace` | raise 站点 trace：`(file: Str, line: Int, col: Int, frameDepth: Int)` |
| `entryDepth` | import 嵌套深度；0 = 程序入口边界 |
| `exceptionRoot` | 内部 GC 根（pin tuple：exception / trace / 通用模板） |

`runtime_ctx.error` 已删除。旧错误路径直接从错误点写入 `ctx->exception`，不再有第二套哨兵字段。`exception` 在 builtin 早期初始化 / OOM 时可为内部 bootstrap 标记，class 可用后由 `current/take/suspend` 物化。

## 2. 原语（`exception.h`）

| 原语 | 作用 |
|---|---|
| `biu_exception_raise(ctx, obj, file, line, col)` | obj==NULL no-op；已有异常时粘性不覆盖；否则保存对象 + trace |
| `biu_exception_set_legacy(ctx)` | 旧错误统一入口：构造/复用通用 Exception；已有异常时保持 |
| `biu_exception_pending(ctx)` | `ctx->exception != NULL` |
| `biu_exception_current(ctx)` | 返回当前异常；bootstrap 标记在此物化 |
| `biu_exception_take(ctx)` | 返回异常并清空 exception / trace / root 槽 |
| `biu_exception_suspend(ctx)` | 受控挂起：保存异常与 trace，清空活动状态，返回 GC 句柄；finally 与 except 类型表达式求值使用，调用方须挂根 |
| `biu_exception_resume(ctx, saved)` | 恢复：已有新异常则保留，否则恢复 saved 的异常与 trace |
| `biu_exception_clear(ctx)` | 清空上述状态（保留通用模板） |
| `biu_exception_rethrow(ctx)` | 单字段模型下保留 API（异常已持久存在） |
| `biu_exception_entry_boundary(ctx)` | entryDepth==0 且 pending → stderr 报告 + 清空 |
| `biu_exception_init_runtime(ctx, cls)` | builtin.Exception class 可用后初始化通用模板（内部） |
| `biu_exception_attach_trace(ctx, obj, trace)` | 把 trace 写入 Exception 子类 |

异常/错误是**粘性**的：ops 等入口不再清空 `ctx->exception`；只有 except 捕获、显式清除、入口边界，或 finally / except 类型表达式求值期间的受控保存/恢复会暂停并恢复异常状态。生成代码在每个可能设置待处理异常的表达式运行期操作后调用 `biu_exception_pending`，并以 `cf.cond_br` 跳到当前异常目标；因此失败点之后的子表达式、实参和语句不再执行。

## 3. builtin.Exception

默认可见 class，导出下标 25、`BIU_BUILTIN_COUNT` 27。实例成员：

| 成员 | 类型 | 默认 |
|---|---|---|
| `message` | `Str` | `""` |
| `trace` | `Any` | None |

- 普通 class（非泛型），`Exception()` 由预填充设置默认值。
- 用户 class 可 `mixin(builtin.Exception)`；`except builtin.Exception` 可匹配。
- `raise` 任意非 None 对象；仅 Exception 子类会同步 `trace` 成员。

## 4. 错误规范化与入口

- 旧错误在错误点通过 `biu_exception_set_legacy` 写入通用 `builtin.Exception`（message = `runtime error`）；多次旧错误可复用上下文级模板，显式 raise 对象仍各自唯一。
- 因此 `except Any` 可直接捕获既有运行时错误；不再等待 try/entry 边界物化。
- 旧错误不记录 raise 站点；trace 为空，入口报告仍打印通用类型/message。
- 入口边界打印格式：

```text
uncaught <type>: <message>
  at <file>:<line>:<col> (frame depth N)
```

- `biu_import` 在调用目标 init 前 `entryDepth++`、返回后 `--`；导入模块的异常不被入口吞掉。

## 5. 测试

- `test/exception_test.cpp`：Exception class / raise-take / legacy normalize / legacy error path / sticky ops / GC root / import depth / suspend-resume / bootstrap 标记物化与 GC 存活。
- `ExpLowering.MlirExceptionGuard`：表达式失败检查的 `biu_exception_pending` 调用、`cf.cond_br` 异常分支目标与可达块收尾。
- `ExpLowering.JitException*`：basic、finally、None、legacy、chain、return / break / continue、normal finally。
- `JitRun.Finally*`：多语句与嵌套 finally、finally 新异常/return/continue/break 覆盖、finally 内算术、未捕获入口、finally IR 形状与清理栈恢复。
- `JitRun.ExpressionExceptionChecks`：失败点后的子表达式/实参停止、callee 与条件失败、无 try 函数立即退出、默认值 thunk、类预填充、except 类型表达式失败与模块初始化传播。
- 全量 ctest 覆盖既有错误入口深度回归。
