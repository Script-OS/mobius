# Tasks

## 1. 运行时模块 closure 预分配

- [x] 1.1 在 `src/biu_rt/ops.h/.c` 增加模块 closure 预分配原语（如 `biu_scope_reserve(ctx, module, slots)`）：容量不足时创建 `BIU_CLOSURE_VAR_BASE + slots` 的 closure 并保留父槽/已有变量，容量足够时 no-op；修改 `biu_scope_define` / `biu_scope_var_def` 的公共追加路径，优先填入第一个空变量槽，没有空槽时保留旧的复制追加行为。验证编译通过，模块对象、GC pin、父/ambient 槽和错误路径保持正确。
- [x] 1.2 在 `test/ops_test.cpp`（及必要的 `debug_inspection_test.cpp`）增加运行期测试，覆盖预分配、扩容保留、容量足够 no-op、原位填入、无空槽时追加、空槽读取报错、函数对象持有稳定 closure 后看到后续填入、GC 用量与 `ctx->exception`；运行相关 `Ops` / `DebugInspection` CTest 通过。
- [x] 1.3 更新 `docs/runtime/layout.md`、`docs/runtime/runtime.md`、`docs/runtime/debug.md`、`tools/lldb/README.md` 和 `docs/roadmap.md` 的模块 closure/append 描述，移除“每次 import 都替换 body[1]”的过期表述；对照实现与测试确认文档一致。

## 2. 编译器预分配与语言回归

- [x] 2.1 在 `src/biuc/mlir_util.hpp` 声明并在模块 init（`$IR/func subId 0`）入口生成预分配调用，传入 `irBindModuleScope` 后的模块作用域槽位总数；调用位于打开本函数 closure 和任何顶层定义/闭包创建之前，模块宏入口不生成该调用。验证生成的 MLIR 中含预分配调用且槽位数、顺序正确，现有 MLIR/编译测试通过。
- [x] 2.2 增加编译/JIT 语义测试：先定义引用后续模块绑定的顶层函数、类和嵌套闭包，再定义 `let`/`const`/`import`，验证初始化后调用可读到绑定；验证初始化前读取产生运行期错误、初始化顺序和既有模块作用域行为不变。运行相关 `ExpLowering` / `Def` / `ClassRuntime` / `Import` CTest 通过。
- [x] 2.3 增加原生与 LLDB 回归：在 `test/cli_test.cpp` 验证同一含提前定义函数和后续模块变量的程序在 `biu build` 与 `biu run` 下结果一致；在 `test/lldb_plugin_test.py` 验证在函数帧中也能观察后置模块变量且现有 `biu vars` / `biu frames` / `biu print` 不回归。运行 `Cli` 与 `lldb_plugin_test` 通过。
- [x] 2.4 更新 `docs/grammar/exp.md` §9.8、`docs/grammar/var.md` §2、`docs/grammar/def.md` §4/§5、`docs/compile.md` §11.7 和 `docs/debugging.md` 中模块环境、预分配和 debug 观察的说明；对照代码与测试确认模块槽号、初始化和调用顺序描述一致。

## 3. 集成验证

- [x] 3.1 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler -j2 && ctest --test-dir build --output-on-failure`，确认编译器、运行时、JIT、原生构建和 LLDB 集成测试全部通过。
- [x] 3.2 执行 `openspec validate "fix-module-closure-snapshot" --type change --strict`，确认 artifacts、任务计数和文档一致。
- [x] 3.3 手工 smoke：分别以 `biu build` 与 `biu run` 执行“顶层函数/类定义早于后续模块绑定”的程序，验证调用成功和未初始化读取错误；更新 `docs/PROJECT_OVERVIEW.md` 的测试计数与受影响源文件行数，并用 `ctest -N` / `wc -l` 校验。
