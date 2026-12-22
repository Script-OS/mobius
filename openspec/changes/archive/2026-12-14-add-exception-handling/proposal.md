# Proposal

## Why

当前 `ctx->error` 只是静态哨兵：错误发生后没有异常对象、无法按类型捕获、没有 finally 清理路径，也没有入口兜底。需要把 raise / try / except / finally 接入统一的运行期异常状态，并规范化既有错误。

## What Changes

- 新增四条语句：
  - `raiseStmt`：`raise commonExp`，category 0；`raise None` 为 no-op，其余非 None 对象进入全局异常状态。
  - `tryStmt`：category 4，`head=true, next=false, tail=false, tailable=false`。
  - `exceptStmt`：category 4，`head=false, next=true, tail=false, tailable=true`；可选 `commonExp` 类型约束与 `as Identifier` 别名；省略类型 = `Any`。
  - `finallyStmt`：category 4，`head=false, next=false, tail=true, tailable=true`。
  - 一组语句约束为 `try (except)* (finally)?`，且至少有一个 except 或 finally。
- 新增默认可见 `builtin.Exception` 基类：`message: Str`（默认 `""`）、`trace: Any`（默认 None）；用户类可 `mixin(builtin.Exception)`。`raise` 接受任意非 None 对象（不强制 Exception 子类）。
- 运行时新增全局异常对象与 stacktrace 信息：
  - `ctx->exception` 保存当前异常对象；保留 `ctx->error` 作为既有哨兵兼容标志。
  - `ctx->exceptionTrace` 记录 raise 处源码位置与帧深度；`builtin.Exception` 实例同步写入 `trace`。
  - 既有 `ctx->error` 错误在 try / entry 边界规范化为通用 `builtin.Exception`，因此可被 `except` 捕获。
- 匹配与捕获：
  - `except T` 用 `biu_obj_is_type(exception, T)`；省略类型等价 `Any`。
  - 匹配成功后先取出并清空全局异常，再绑定 `as` 别名、执行分支体；因此分支体新异常可被后续 except 继续处理。
  - 无匹配 → finally（若有）→ 重新抛出。
- finally 在任何离开路径执行：正常完成、异常、`return`、`break`、`continue`；finally 自身抛出的新异常覆盖原异常。
- 程序入口（生成的 init 入口）设置最终捕获边界：未捕获异常按 stacktrace 报到 stderr、清空异常、正常返回；导入的模块 init 通过 entry 深度保护，不被静默吞掉。
- 规范化既有错误：保留现有 C 侧 `ctx->error` 写入点，新增异常状态 helper；try/entry 边界把哨兵错误物化为通用 Exception。
- 兼容性：现有 Index / TypeSpec / FuncType / List / Dict / 控制流与函数调用协议不变；`ctx->error` 现有判定继续有效。

## Capabilities

### New Capabilities

- `exception-handling`: raise/try/except/finally 文法、分组、异常状态、匹配、finally 清理、入口兜底与 builtin.Exception。

### Modified Capabilities

无既有主 spec 需要修改；新异常系统是独立能力，现有 builtin 只新增 `Exception` 导出。

## Impact

- **新增**：`src/biu_rt/exception.h` / `exception.c`；`src/biuc/exception.hpp`；`test/exception_test.cpp`；`grammar_test/control/demo_exception*.biu`；`docs/grammar/exception.md`、`docs/runtime/exception.md`。
- **修改**：`src/biu_rt/call.h`（`runtime_ctx` 新字段 + 入口深度）、`ops.*`（异常状态原语 / entry boundary）、`builtin.c` / `builtin_var_enum.h`（Exception class，count 26）、`import.hpp`、`mlir_gen.hpp`（`$IR/try` / `$IR/raise` / 最终 catch / cleanup 栈）、`mlir_exp.hpp`（异常检查点 / 峰值 / 帧变量）、`block_category.hpp` / `compile.hpp` 装配、`exp.hpp` / `return.hpp` / `loop.hpp`（cleanup 与关键字）、`CMakeLists.txt`、JIT 符号表、文档与计数。
- **不影响**：现有 `ctx->error` 写入点的外部语义；List/Dict 布局与方法；既有控制流在无 try 时的生成形状。
