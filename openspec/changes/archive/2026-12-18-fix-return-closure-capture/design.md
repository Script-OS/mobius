# Design

## Context

闭包捕获分析位于 `src/biuc/closure.hpp`。`irClosurePlanOf` 先把模块级名字作为更外层声明压入，再遍历函数体/嵌套函数体，按块作用域栈解析 `Var` 引用，最终生成 `IrClosurePlan{captured, ownsClosure}`。当前语句遍历处理 `var_def`、`def`、`class`、`assign`、`exp`、`if`、`loop`；`$IR/return` 被落到最后的“其他语句”分支而直接忽略。

`$IR/return` 由 `return.hpp` 产出，形状是裸节点或带一个取值表达式子节点（`return expr` / `return ref(expr)`）。`walkExpr` 已经能递归遍历任意表达式并识别其中的 `Var`，因此缺少的只是 `walkStmt` 对 `return` 的入口分派。现有 `test/def_test.cpp` 的 `Return.JitCapturedValue` 通过“先把捕获变量复制到当前帧局部再返回”规避了这个缺口。

## Goals / Non-Goals

**Goals:**

- 闭包捕获分析遍历 `return` 的取值表达式，并沿用既有的边界、声明解析和槽号规则。
- 直接返回外层函数局部变量/参数的嵌套函数能够正确拥有和读取 closure 槽。
- 增加 AST 捕获分析、JIT 运行行为和 LLDB 观察的回归测试，更新文档。

**Non-Goals:**

- 不扩展到 `try` / `except` / `finally`、`raise` 或其他尚未接入闭包遍历的语句形态。
- 不改变函数 `return` 的代码生成、帧断链、返回值约束校验、模块 closure、runtime ABI 或调试 metadata。
- 不改变捕获失败/作用域检查规则，也不引入新的语言语法。

## Decisions

### 1. 在 `walkStmt` 中显式分派 `$IR/return`

在 `closure_detail::walkStmt` 增加 `return` 分支：遍历该语句的直接 AST 子节点并调用现有 `walkExpr`。裸 `return` 没有表达式子节点，不产生任何声明或引用；带值 `return` 的表达式由 `walkExpr` 递归下探，找到 `Var` 原子后走既有的 `Analyzer::reference`。

这个修改不引入新作用域，不声明名字，也不修改 `walkExpr` 或捕获槽号分配逻辑。

备选方案：在 `walkStmt` 的未知语句兜底中统一遍历所有 AST 子节点。这样能顺手覆盖 `raise` 等表达式，但也会把尚未接入的语句体/载荷误当成普通表达式遍历，可能改变声明解析和边界判断；本 change 只采用精确的 `return` 分派。

### 2. 捕获结果沿用现有解析逻辑

`walkExpr` → `Analyzer::reference` 的既有规则已经保证：

- 只有在 `fnDepth > 0`（位于嵌套函数边界内）时才可能产生捕获；
- 从最内层块/函数层向外解析，命中模块级哨兵层、内层自己的声明或 builtin 时不捕获；
- 捕获项按声明出现顺序分配 closure 槽，`pending` 已做去重与排序。

因此新增 `return` 入口只补上被遗漏的引用来源，不改变捕获边界、遮蔽、声明顺序、`ownsClosure()` 判据或已有 `if`/`loop` 块行为。

### 3. 验证范围

- `test/closure_test.cpp`：纯 AST 测试覆盖直接 `return captured`、`return ref(captured)`、在 `if`/循环块中的 return、裸 return、返回模块变量/内层自身局部不产生捕获，以及既有声明顺序和两级嵌套。
- `test/def_test.cpp`：JIT 测试直接让内层函数 `return captured` 调用的成功结果；保留现有复制到局部变量的回归用例，同时移除不再需要的规避说明或新增直接版本。
- `test/lldb_plugin_test.py`：把依赖工作区规避的捕获程序改为/增加“只在 return 中引用捕获变量”的场景，确认 `biu vars` / `biu print` 仍能显示捕获变量。
- 现有 `Return.*`、`Closure.*`、`Def.*` 测试和全量 CTest 必须通过。

### 4. 文档

更新 `docs/grammar/def.md` §5.4 的捕获分析遍历列表，明确 `return` 取值表达式参与分析；在 `docs/grammar/return.md` 说明返回表达式与闭包捕获的关系；同步 `docs/roadmap.md` 的闭包捕获条目。文档中的声明/槽号与边界规则保持不变。

## Risks / Trade-offs

- **其他语句形态仍有捕获盲区**：`try`/`except`/`finally`、`raise` 等尚未被 `walkStmt` 遍历，本 change 不修复。缓解：在 proposal/design 中明确非目标；以后按语句形态单独补齐。
- **错误地多捕获**：若 `return` 表达式位于当前函数自身（而非嵌套函数边界），`fnDepth == 0` 时既有 `reference` 规则不会标记捕获；模块级/import 名仍走哨兵层。需要用 AST 测试锁定不产生多余 closure。
- **移除测试规避可能暴露更多依赖**：现有 LLDB/JIT 用例可能假设复制到局部才可返回；需要同时保留旧用例并新增直接返回用例，避免测试弱化。
- **捕获计划变化影响运行时布局**：新增捕获会让原本不开 closure 的函数现在拥有 closure，从而多分配一个 closure 槽；这是修复预期，不改变公开布局契约，但需覆盖 `ownsClosure()` 和调用返回路径。

## Migration Plan

本 change 不改变 ABI、帧布局或 metadata，只是让编译期捕获分析识别一类已有的表达式引用；无需迁移。回退时删除 `return` 分派分支和新增测试即可恢复旧行为。

## Open Questions

无。
