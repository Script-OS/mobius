# Design

## Context

当前运行时以 `ctx->error` 静态哨兵表示失败：所有组件（call/ops/type_sys/bigint/str/list/dict/flt/builtin）各自写自己的哨兵，非 NULL 即失败，没有异常对象、类型匹配或清理路径。控制流层已有 category 分组（if=2、loop=3）与 CFG 生成；`return` / `break` / `continue` 直接终结当前块。函数入口由 `$IR/func`（module init / macro）或 `$IR/def` 生成，均以 `biu_frame_enter` / `biu_frame_leave` 管理帧。

异常系统必须：
1. 保留 `ctx->error` 的既有「非 NULL = 失败」契约，避免逐点替换 100+ 个错误写入；
2. 增加真正的异常对象、类型匹配与 trace；
3. 让 try 的语句边界能把既有哨兵错误物化为可捕获异常；
4. 在所有退出路径执行 finally；
5. 在入口兜底，但不吞掉 imported module 的异常。

## Goals / Non-Goals

**Goals**

- raise / try / except / finally 的完整文法、分组、AST、`$IR`、lowering、JIT、测试与文档。
- `builtin.Exception`（message / trace）+ 任意非 None 对象可 raise。
- 类型匹配、`as` 别名、分支体异常交给后续 except。
- finally 覆盖 normal / exception / return / break / continue。
- 既有 `ctx->error` 错误在边界规范化为 Exception，可被 `except Any` 捕获。
- 入口兜底：stderr 报告异常 + trace，清空并正常返回；import 的 init 不兜底。
- raise 处记录源码位置与帧深度；Exception 子类同步 trace。

**Non-Goals**

- 不实现跨进程 / 跨 C++ 边界的真实栈展开（unwind）：异常是 `ctx` 中的协作式状态，生成代码在检查点跳转。
- 不提供完整符号化调用栈（帧没有函数名 / 调用点元数据）；本变更记录 raise 站点 + 帧深度，完整调用栈留待帧元数据扩展。
- 不改变 `ctx->error` 既有写入点的外部「非 NULL」语义。
- 不新增异常消息格式化 / 继承构造器语法；Exception 的 message 由预填充默认 `""`，用户子类可覆盖成员。

## Decisions

### D1：运行期异常状态

`runtime_ctx` 追加：

```c
biu_ptr exception;       // 当前异常对象（NULL = 无）
biu_ptr exceptionTrace;  // 最近 raise 的 trace（tuple：file, line, col, frameDepth）
uint32_t entryDepth;     // import 嵌套深度：0 = 程序入口边界
```

`ctx->error` 保留。新增 `exception.h`：

- `biu_exception_raise(ctx, obj, file, line, col)`：obj 为 NULL → no-op；否则保存 obj + trace，并置 `ctx->error` 为非 NULL 哨兵。
- `biu_exception_pending(ctx)`：`exception != NULL || error != NULL`；仅 error 时创建通用 Exception（message = `"runtime error"`，trace = 当前 trace 或空）并写入 `exception`。
- `biu_exception_current(ctx)`：pending 时返回规范化后的异常对象；否则 NULL。
- `biu_exception_take(ctx)`：返回当前异常并清空 exception / trace / error。
- `biu_exception_clear(ctx)`：清空三者。
- `biu_exception_rethrow(ctx)`：若 exception 非 NULL，确保 error 置位，供调用方继续传播。
- `biu_exception_entry_boundary(ctx)`：`entryDepth == 0 && pending` 时向 stderr 打印异常类型、message、trace，随后 clear；depth > 0 时只保留异常给导入方。
- 旧错误写入点保持不动；`biu_exception_pending` 在边界规范化。

**ops 入口清错的影响**：现有 `biu_*` 入口可能清 `ctx->error`；模板异常对象 `ctx->exception` 不随之清除，因此 `pending` 仍为真，异常不会丢失。捕获点以 `exception` 为主，`error` 为兼容标志。

### D2：builtin.Exception

新增默认可见 class `builtin.Exception`（导出下标 25，`BIU_BUILTIN_COUNT` 26，尾部追加）。实例成员：

| 成员 | 类型 | 默认 |
|---|---|---|
| `message` | `Str` | `""` |
| `trace` | `Any` | None |

- 预填充 `Exception()` 构造 `message = ""`、`trace = NULL`；用户类通过 `mixin(builtin.Exception)` 合并两个成员。
- `biu_exception_wrap(ctx, message)` 创建 Exception 实例并设置 message；trace 由调用方设置。
- `raise` 任意对象；若对象是 Exception 子类，把 trace 写入其 `trace` 成员（按实例成员索引表查找）；否则只写 `ctx->exceptionTrace`。
- `builtin.Exception` 是普通 class（非泛型），class 对象容量 = 8 + 2 个实例成员；`message` / `trace` 为可读写实例成员。

### D3：文法与分组

新增 `src/biuc/exception.hpp`，在 `commonBlock` 注册（与 if / loop / return 同级）：

```text
macro stmt raiseStmt   None        Keyword("raise") + commonExp
macro stmt tryStmt     commonBlock Keyword("try")
macro stmt exceptStmt  commonBlock Keyword("except") + (commonExp + (Keyword("as") + Identifier())?)?
macro stmt finallyStmt commonBlock Keyword("finally")
```

属性：

| 规则 | category | head | next | tail | tailable |
|---|---|---|---|---|---|
| raiseStmt | 0 | true | true | false | true |
| tryStmt | 4 | true | false | false | false |
| exceptStmt | 4 | false | true | false | true |
| finallyStmt | 4 | false | false | true | true |

`raise` / `try` / `except` / `finally` / `as` 加入 keywordSet（保留字）。`except` 的可选组：`(commonExp + (as Identifier)?)?`；省略表达式 = `Any`，别名仅允许在表达式之后。

分组由现有 BlockCategory 处理：`try (except)* (finally)?`，`try` 的 `tailable=false` 强制至少一个后续语句，`finally` 的 `tail=true` 封口，`finally.next=false` / `except.next=true` 形成顺序约束。`except` 类型/别名在组内解析，alias 是 `exceptStmt` 的子节点。

### D4：`$IR` 形状

```text
$IR/raise
└─ <commonExp>

$IR/try
├─ $IR/try_body{ 语句… }          ← try 体
├─ $IR/except{
│    $IR/except_type{ <commonExp> }?   ← 省略 = Any
│    $IR/except_name{ Identifier }?    ← as 别名
│    $IR/try_body{ 语句… }
│  }*
└─ $IR/finally{
     $IR/try_body{ 语句… }
   }?
```

- `$IR/try_body` 仅作载荷（no-op），由 `irGenerateTry` 展开。
- `irExpPeak` / `irVarDefCountOfBlock` / `irFrameVarCountOfBlock` 递归进入 try/except/finally 体；except 别名占一个帧变量槽（分支体作用域）。
- `irGenTable` 增加 `$IR/raise` / `$IR/try` 两个生成器，及 `try_body` / `except` / `except_type` / `except_name` / `finally` no-op 载荷。表项 52 → 58（2 生成器 + 5 载荷，含 try_body）。

### D5：raise lowering

```text
value = 求值(expr)                       # 结果落槽 d
if value == NULL:                         # raise None
    continue normal
biu_exception_raise(ctx, value, file, line, col)
jump nearest.try.dispatch                 # 无 try → 函数出口 / 入口边界
```

- `raise None` 不调用 runtime。
- 求值失败（value 为 NULL 且已有 pending）不得被当成 None：先检查 `biu_exception_pending`；若 pending，跳到处理链，不执行 raise。
- 生成代码需要知道「最近的 try dispatch 块」；由 `IrGenState.tryStack` 提供；没有 try 时跳到入口/函数出口的异常传播块（见 D8）。

### D6：try / except lowering

`irGenerateTry`：

1. 生成 try 体语句序列；**每条语句后**调用 `biu_exception_pending(ctx)`，cond_br → dispatch 或继续下一条。try 体正常完成 → finally（若有）或结束。
2. dispatch 从第一个 except 开始；每个 handler 块：
   - `exception = biu_exception_current(ctx)`（必要时规范化旧错误）。
   - 求值 `except_type`（缺省 Any）；类型求值失败 → 跳到下一个 handler（但保留原异常）。
   - `biu_obj_is_type(ctx, exception, type)`；不匹配 → 下一个 handler。
   - 匹配 → `biu_exception_take(ctx)` 清空；把 alias 绑定到分支体作用域（帧变量槽）；执行分支体。
   - 分支体正常完成 → finally / 结束；分支体出现异常 → 跳到**后续** handler（不重试当前）。
3. 所有 handler 不匹配 → finally（若有）→ `biu_exception_rethrow` → 外层 handler / 函数出口。
4. finally 正常完成：
   - 原异常仍 pending → rethrow 到外层。
   - 无异常 → 正常继续。
   finally 自身 raise → 新异常覆盖旧异常（`ctx->exception` 被覆盖），继续外层。
5. alias 作用域：仅在 except body 内；分支体结束时弹出。别名是普通帧变量，可被闭包捕获（按现有作用域机制）。

**语句边界检查**：try body 和 except body 内每个顶层语句后检查；嵌套 if/loop 的内部语句由各自的外层检查点覆盖（进入 try 处理前至少检查一次）。这是协作式异常模型的边界，不承诺表达式中途停止。

### D7：finally 与 abrupt exits

新增 `IrGenState.cleanupStack`：每层 try-with-finally 推入 `{finallyBody, tryId}`。`IrLoopContext` 增加 `cleanupDepth`（进入循环时的 cleanup 栈深度）。

- **正常完成**：try/except body 结束后直接生成 finally body，然后继续。
- **异常**：dispatch 无匹配 / 分支体异常 → finally body → rethrow。
- **return**：`irGenerateReturn` 生成“清理链”——从当前 cleanup 栈顶向下到函数根，逐层生成一个 continuation 块；每层先内联该 finally body（重新 dispatch AST），完成后跳到下一层，最后执行 frame_leave + return。finally 内的新 return 直接覆盖原返回。
- **break/continue**：目标 `IrLoopContext` 记录 `cleanupDepth`；生成从当前深度到目标深度的清理链，完成后 `cf.br` 到 `breakTarget` / `continueTarget`。finally 内新异常 → 跳到异常传播路径；新 break/continue → 覆盖原跳转。
- 清理链的代码生成需要独立块与 continuation，避免和当前控制流合并；每个 abrupt exit 生成一份 finally 体（可接受重复；不引入运行期闭包）。
- 若 finally 自己含 return/break/continue，按普通生成规则处理；其目标必须在当前函数/循环内（既有语义检查）。

### D8：异常传播与入口兜底

- raise / 无匹配异常需要「最近的 try dispatch」；`IrGenState.tryStack` 保存每个活动 try 的 dispatch 块。没有 try 时跳到函数的 **异常出口块**：
  - 用户函数 `$IR/def`：`biu_exception_rethrow(ctx)` 后执行 frame_leave + return NULL（返回值由调用方检查 `ctx->error`）。
  - module init：直接到 `$IR/func` 出口的入口边界检查。
- try 体外的普通错误不自动跳转；只有 raise 与 try 语句边界检查会激活跳转。既有错误在 try 边界被 `biu_exception_pending` 规范化。
- `$IR/func`（subId 0 init）出口插入 `biu_exception_entry_boundary(ctx, file, line)`：
  - `biu_import` 调用目标 init 前 `entryDepth++`，返回后 `--`；因此只有最外层入口报告并清空。
  - 未捕获异常 stderr 格式：`uncaught <type-name>: <message>\n  at <file>:<line>:<col> (frame depth N)\n`；无 message 时用对象显示名。
  - 报告后 clear，init 正常返回 module 对象。
- macro 入口不安装入口边界（不是程序入口）。

### D9：trace 与 legacy 错误

- raise 记录 `(file bytes, line int, col int, frameDepth int)` 四元组到 `ctx->exceptionTrace`；Exception 子类同步 `trace` 成员。
- 帧深度 = 从 `ctx->callerFrame` 沿 `BIU_FRAME_NEXT` 计数；不是完整调用栈。
- 既有哨兵错误没有位置；规范化通用 Exception 的 message = `"runtime error"`，trace = 当前 trace 或空元组。
- 入口打印类型名：Exception 子类取 class 名；其他对象取 `biu_class_of` 名或 `"<object>"`。

### D10：装配顺序与测试

- `initExceptionStmt` 在 `initControlStmt` / `initLoopStmt` / `initReturnStmt` 之后注册；`test/grammar_test_util.hpp` 同步。
- `raise` / try 关键字加入公共 keywordSet；`as` 加入保留字，确保不被表达式原子吞掉。
- 单元测试：
  - 文法：四种语句、except 三形态、分组合法/非法、关键字保留、`try` 必须跟 handler。
  - runtime：raise None / 对象 / trace、Exception 基类 / mixin、legacy 错误规范化、take/clear。
  - JIT：类型匹配、alias、分支体再抛给后续 except、无匹配、嵌套 try、finally 正常/异常/return/break/continue、入口 stderr 报告（捕获 stderr 或测试 hook）。
  - 既有全量回归（不得改变无 try 代码生成形状）。
- 文档：`docs/grammar/exception.md`、`docs/runtime/exception.md`、`docs/runtime/call.md`（ctx 字段）、`docs/builtin.md`（Exception）、`docs/compile.md`（`$IR/try`）、`docs/PROJECT_OVERVIEW.md` / `docs/roadmap.md` 计数、`docs/grammar/iter.md` 等无影响。

## Risks / Trade-offs

- **协作式异常不是真 unwind**：try 体语句边界检查，表达式中途失败可能已产生副作用；与 C++ 异常不同。文档必须明确。
- **ops 清 error**：`ctx->exception` 作为权威状态，避免旧入口清错导致异常丢失；需要测试 legacy 错误被 catch。
- **finally 代码重复**：每个 abrupt exit 克隆 finally 体，代码体积增长；换取不引入运行期清理闭包。
- **return/break 清理链**：嵌套 try + loop + finally 的组合最易错；测试矩阵必须覆盖。
- **入口边界吞异常**：只在 entryDepth 0 报告；import 路径必须正确 ++/--，否则导入错误被吞。
- **trace 不完整**：只记录 raise 站点 + 帧深度；完整符号化栈需帧元数据，列为后续工作。
- **任意对象 raise**：非 Exception 对象没有 message/trace 字段；入口打印退化为类名，trace 只在 ctx。

## Migration Plan

1. runtime 异常状态 + builtin.Exception + 语法/分组。
2. raise/try/except IR + lowering + 入口边界。
3. finally cleanup（return/break/continue）。
4. 测试、文档、全量回归。
