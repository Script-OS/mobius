# Tasks

## 1. 捕获分析与 AST 测试

- [x] 1.1 在 `src/biuc/closure.hpp` 的 `walkStmt` 中为 `$IR/return` 增加显式分派，遍历其取值表达式的 AST 子节点并复用 `walkExpr`；裸 return、无表达式和既有声明/作用域规则保持不变。验证编译通过，现有 `Closure.*` 测试通过。
- [x] 1.2 在 `test/closure_test.cpp` 增加捕获分析用例：直接 `return captured`、`return ref(captured)`、`if`/循环中的 return、裸 return 不捕获、返回模块变量/内层自身局部不捕获、多变量槽号按声明顺序，以及保持两级嵌套/既有捕获行为。运行 `ctest --test-dir build -R '^Closure\\.' --output-on-failure` 通过。
- [x] 1.3 更新 `docs/grammar/def.md` §5.4、`docs/grammar/return.md` 和 `docs/roadmap.md` 的闭包捕获说明，明确 return 取值表达式参与捕获分析；对照实现和测试确认边界、槽号与文档一致。

## 2. JIT 与 LLDB 回归

- [x] 2.1 在 `test/def_test.cpp` 增加/调整 JIT 用例，让内层函数直接 `return captured`（移除仅在测试中为规避该 bug 的中间局部复制；可保留原有复制用例作回归），验证调用返回正确值；运行 `ctest --test-dir build -R '^(Def|Return)\\.' --output-on-failure` 通过。
- [x] 2.2 更新 `test/lldb_plugin_test.py`：把依赖 `let copy: Any = captured` 规避的捕获程序改为直接 `return captured`（或新增等价场景），验证 `biu vars` / `biu print` 仍可读取捕获变量；运行 CTest `lldb_plugin_test` 通过。

## 3. 集成验证

- [x] 3.1 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler -j2 && ctest --test-dir build --output-on-failure`，确认编译器、JIT、运行时、原生构建和 LLDB 相关测试全部通过。
- [x] 3.2 执行 `openspec validate "fix-return-closure-capture" --type change --strict`，确认 artifacts、任务计数和文档一致。
- [x] 3.3 手工 smoke：执行内层函数直接 `return captured` 的程序，确认无需中间复制即可成功返回；检查错误/回归场景后更新 `docs/PROJECT_OVERVIEW.md` 的测试计数和受影响源文件行数，并用 `ctest -N` / `wc -l` 校验。
