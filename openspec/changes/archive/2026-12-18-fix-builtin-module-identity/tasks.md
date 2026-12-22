# Tasks

## 1. 运行时 builtin 单实例

- [x] 1.1 修改 `src/biu_rt/ops.c` 的根 `builtin` import 解析：在分配完整名/模块 shell、查询缓存和调用 `mod_init` 之前，若 `ctx->builtins` 是合法 builtin module 则直接返回同一对象；非空但非法则置 `ctx->exception` 并失败；为空时保留既有首次 import 路径。缓存可用时把 canonical builtin 同步到 `moduleCache` 根 `builtin` 条目，缓存不可用或同步失败仍返回锚点，不得替换锚点。同步 `src/biu_rt/ops.h` / `module_cache.h` 的契约注释。验证：构建 `unit_test` / `compiler`，现有 `Import.BuiltinRoot`、`Import.JitImport*` 与 build/run 测试通过。
- [x] 1.2 在 `test/ops_test.cpp` 增加运行期测试：已有合法 builtin 锚点时 import 返回同一对象且不再次调用 init、`ctx->builtins` 与类型/运算符锚点不变；模块缓存中有旧 `builtin` 条目时 import 仍返回 canonical builtin 并校正缓存；缓存不可用时仍返回锚点且不新建；非空非法锚点报错且不创建/初始化新 builtin；锚点为空的首次 import 仍只初始化一次并登记，后续复用；GC/pin 状态保持正确。验证：`ctest --test-dir build -R '^Ops\.' --output-on-failure` 通过。
- [x] 1.3 更新 `docs/runtime/runtime.md`、`docs/runtime/call.md`、`docs/builtin.md` 与 `docs/roadmap.md` 中 builtin 锚点、根 `builtin` import、`moduleCache` 同步和首次初始化一次的说明；移除会把 builtin import 描述成“再次创建/初始化 builtin”的过期表述。验证：文档与 1.1/1.2 行为一致，并用 grep 检查相关旧表述已清除。

## 2. 语言、JIT 与原生回归

- [x] 2.1 收紧 `test/import_test.cpp` 的 JIT 断言：生成的 `import builtin` / `import builtin as B` / `from builtin import ...` 绑定必须指向夹具已有的 builtin module（`fixture.builtinMod`），`ctx.builtins` 保持同一指针；更新 `JitFixture` 对 `runtimeBuiltin()` 的说明，明确已有锚点时不再经缓存新建 builtin。验证：`ctest --test-dir build -R '^Import\.' --output-on-failure` 通过。
- [x] 2.2 在 `test/def_test.cpp` 增加 `Def.JitLateBuiltinImport`：顶层函数先于 `from builtin import Int` 创建，函数体/返回约束引用 builtin 类型；import 后调用函数必须成功且类型锚点为同一对象。验证：`ctest --test-dir build -R '^Def\.' --output-on-failure` 通过。
- [x] 2.3 在 `test/cli_test.cpp` 增加原生与 JIT 回归：同一“先定义引用 builtin 类型的函数，再 `from builtin import Int`，再调用”的程序分别以 `biu run` 和 `biu build` 产物运行，均成功退出 0，且错误路径保持既有行为。验证：`ctest --test-dir build -R '^Cli\.' --output-on-failure` 通过。
- [x] 2.4 更新 `docs/grammar/import.md`，说明根 `builtin` import 解析到当前运行期上下文已有的 canonical builtin，不因 import 新建或替换 builtin，也不改变普通用户模块的缓存语义；对照 2.1–2.3 的测试确认文档一致。

## 3. 集成验证

- [x] 3.1 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler -j2 && ctest --test-dir build --output-on-failure`，确认全部编译器、运行时、JIT、原生构建与 LLDB 集成测试通过。
- [x] 3.2 执行 `openspec validate "fix-builtin-module-identity" --type change --strict`，确认 artifacts、任务计数与文档一致。
- [x] 3.3 手工 smoke：以 `biu run` 与 `biu build` 分别执行“先定义函数后 `from builtin import Int`”的程序，确认成功退出；更新 `docs/PROJECT_OVERVIEW.md` 的测试计数与受影响源文件行数（以及 `CMakeLists.txt` 的 Catch2 计数注释），并用 `ctest -N` / `wc -l` 校验。
