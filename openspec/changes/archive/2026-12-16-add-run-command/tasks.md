# Tasks

## 1. Runtime launch arguments

- [x] 1.1 扩展 `runtime_ctx` 保存运行期启动参数，并在 `startup.c` / `runtime.h` 增加 `biu_runtime_run_module_with_args(...)`；保留既有 `biu_runtime_run_module` 作为无参数委托。用新增运行期单元测试验证入口收到精确的参数计数/字符串、旧 API 保持空参数。
- [x] 1.2 保持本次无语言级参数 API：不新增 `builtin` 变量/函数、不改变 `BIU_BUILTIN_COUNT`；build 输出程序的参数写入由第 5 组处理。用既有 builtin 导出契约测试与 CLI 构建测试验证无回归。

## 2. CompileManager module collection

- [x] 2.1 将 `CompileManager::link` 中可达 module 收集抽成公开、依赖优先的 module 快照接口（规范全名 + MLIR 文本 + 入口名），并保证同一 module 只返回一次。新增 `compile_manager` 测试覆盖入口/直接依赖/多层依赖/重复依赖及顺序；更新 `docs/compile.md` 的模块收集说明。
- [x] 2.2 让既有 `CompileManager::link` 复用该快照接口，保持原生链接结果与错误文本不变。用既有 build / compile_manager 测试及 CLI 产物执行用例验证回归。

## 3. Production JIT backend

- [x] 3.1 新增生产 JIT 后端：解析并降级每个可达 module 的 MLIR，按依赖优先建立 MLIR `ExecutionEngine`，从运行时库解析 C 符号，注册已完成依赖的 `biu_module$init$*` 入口，并由入口引擎查找入口 init；引擎存活到入口执行结束。用 JIT 单元测试验证单 module init、用户 module import、多层 import、运行时错误与符号缺失路径。
- [x] 3.2 将编译器/JIT 后端链接到 `biu_rt` 并配置运行时库路径，复用启动 API 执行入口 init；确保 `build` 的原生链接路径不依赖 JIT 后端。用完整构建、现有 build 测试与新增 JIT 测试验证。
- [x] 3.3 为 `run` 的 JIT 执行补充测试覆盖：`import` module 的 init 执行与 moduleCache 复用、builtin 导入、未捕获异常/运行期失败、引擎符号注册错误。更新 `docs/compile.md` §6.3/§7 中“即时 JIT 运行”的说明与 `docs/roadmap.md` 的 run / JIT 条目。

## 4. `biu run` CLI

- [x] 4.1 注册 `biu run <module>` 子命令并复用 build 的入口解析：支持 `.biu` 文件与带实现的目录 module，拒绝缺失/非法入口与输出路径选项；不改变 `pkg init` / `build` / `fmt` 的分派。用 CLI 测试验证文件/目录 / 缺失入口 / 非法选项。
- [x] 4.2 在 `run` 解析器声明字面量 `--` 选项并启用 `remaining()`（默认空向量），由 argparse 捕获 `--` 后的参数（含 `--help`/`--check`），移除 `runArgs` 的预拆分；无 `--` 时为空，分隔符前多余位置/未知选项报错。用 CLI 测试验证参数分隔、未知选项、空 `--` 与启动成功；运行期 argv 的 `argv[0]` 形状由第 5 组接入。
- [x] 4.3 为 run 创建并清理系统临时 cache 目录，确保成功、编译失败、JIT/运行期失败路径都不在当前目录产生 `.biu_cache`、ELF 或对象文件。用 CLI 测试验证成功/失败后的目录与源码不变。
- [x] 4.4 实现 run 的输出与退出码：成功静默，参数/入口/编译/JIT 错误走 `biu: ...` 并退出 1，入口 init 未捕获异常沿用运行期入口边界。用 CLI 测试验证成功、编译失败、未捕获异常及 stdout/stderr 行为；更新 `docs/PROJECT_OVERVIEW.md` / `docs/roadmap.md` 的命令与实现状态。

## 5. Unified build/run runtime entry

- [x] 5.1 修改原生构建生成的启动 `main` 为 `main(int argc, char **argv)`，调用 `biu_runtime_run_module_with_args(...)` 并把 OS `argc/argv` 原样写入运行期上下文（`argv[0]` 为调用时的可执行文件路径）；保持 build 输出/链接/rpath/退出语义。用 CLI build 测试检查生成启动源与构建产物仍可运行，并覆盖无参数和有参数运行；同步更新 `docs/cli.md` §3、`docs/compile.md` §7.1（及 runtime 启动文档）。
- [x] 5.2 使用 4.2 由 argparse `remaining()` 捕获的 post-`--` 向量，构造运行期参数数组为 `[调用时的 <module> 原文, -- 后的全部参数]`，无 `--` 时 `argc = 1`；不把参数解析为编译器选项。用可单测的 argv 构造接口验证数组形状，并用 CLI 测试覆盖有/无 `--` 与参数透传；同步更新 `docs/cli.md` §8、`docs/compile.md` §7.2、`docs/runtime/call.md` 与 `docs/roadmap.md`，保持“无语言级参数读取 API”契约。

## 6. Integration verification

- [x] 6.1 重新配置/构建项目，运行新增与全量 ctest（含现有 build、fmt、JIT、运行期回归），并执行 `openspec validate "add-run-command" --type change --strict`；确认全部任务完成且 change 可进入归档阶段。
