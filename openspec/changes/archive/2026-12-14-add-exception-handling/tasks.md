# Tasks

## 1. Runtime exception state

- [x] 1.1 新增 `src/biu_rt/exception.h` / `exception.c`：`ctx->exception` / `exceptionTrace` / `entryDepth`，raise/pending/current/take/clear/rethrow/entry-boundary helper；更新 `runtime_ctx` 初始化与 `docs/runtime/call.md`。
- [x] 1.2 新增 `builtin.Exception`（导出下标 25、count 26）与默认成员 `message` / `trace`；`builtin.c`、`builtin_var_enum.h`、`import.hpp`、`CMakeLists.txt` 接线；补 `Builtin.*` / `Import.BuiltinException` / Exception class 测试。
- [x] 1.3 实现 legacy `ctx->error` 到通用 Exception 的规范化；覆盖 ops 清 error 但 exception 仍存活的场景；补 `Exception.LegacyError` / trace / take 测试。

## 2. Grammar and AST

- [x] 2.1 新增 `src/biuc/exception.hpp`：注册 raise / try / except / finally 四条语句、category 4 属性、`as` 关键字、四种语句的解析/语义检查；补文法合法 / 非法 / 分组测试。
- [x] 2.2 新增 `$IR/raise` / `$IR/try` 形状与载荷（try_body / except / except_type / except_name / finally）及访问器；接入 `compile.hpp` / `commonBlock` 分组转换、`test/grammar_test_util.hpp` 双装配点；补 `$IR` / 结构测试。

## 3. Lowering and runtime behavior

- [x] 3.1 `irExpPeak` / `irVarDefCountOfBlock` / `irFrameVarCountOfBlock` 递归覆盖 try/except/finally 体与 except alias；补帧容量 / 峰值测试。
- [x] 3.2 实现 `irGenerateRaise`：None no-op、任意对象 raise、源码位置 / 帧深度 trace、跳到最近 try 或异常出口。
- [x] 3.3 实现 `irGenerateTry`：try 体语句边界检查、typed except + Any 默认、alias 绑定、匹配清空、分支体异常交后续 except、无匹配 finally 后重抛。
- [x] 3.4 实现 finally：正常 / 异常 / return / break / continue 的 cleanup 链；`IrLoopContext.cleanupDepth` 与 `irGenerateReturn` / `irGenerateBreak` / `irGenerateContinue` 改造；补嵌套 try + loop 测试。

## 4. Entry boundary and compatibility

- [x] 4.1 `$IR/func` init 入口插入 `biu_exception_entry_boundary`；`biu_import` 维护 entryDepth；未捕获异常 stderr 报告 + 清空；验证 import 模块异常不被吞。
- [x] 4.2 确认无 try 代码生成形状与既有 `ctx->error` 行为不变；全量 ctest / JIT 回归。
- [x] 4.3 新增 JIT 端到端用例：raise None、类型匹配、alias、分支体再抛、无匹配、嵌套 try、finally 的 normal/exception/return/break/continue、入口兜底；补 `grammar_test/control/demo_exception*.biu`。

## 5. Documentation and validation

- [x] 5.1 新增 `docs/grammar/exception.md`、`docs/runtime/exception.md`；更新 `docs/runtime/call.md`（ctx）、`docs/builtin.md`（Exception）、`docs/compile.md`（$IR/try）、`docs/PROJECT_OVERVIEW.md` / `docs/roadmap.md` 计数与行数。
- [x] 5.2 验证 `openspec validate "add-exception-handling" --type change --strict` 与 `openspec validate --specs`；确认既有 Index / TypeSpec / FuncType / List / Dict / 控制流 / 调用协议契约未变。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
