# Design

## Context

See proposal.md — Why. 当前实现中：

- `CompileManager` 已能以 `.biu` 文件/目录 module 为入口完成编译器注释、解析、语义检查、import/macro-import 依赖、transform 与 MLIR 文本生成。
- 原生 `build` 路径将每个 module 的 MLIR 降为对象、生成启动 `main` 并由 `cc` 链接。`libbiu_rt.so` 的启动 API 负责创建 GCState、`runtime_ctx`、底部帧、builtin module 与入口 module shell，并调用入口 init。
- 现有测试已经在大量 JIT 用例中通过 MLIR `ExecutionEngine` 注册运行时 C 符号、执行 module init、经 `biu_import` 加载 module；生产编译器尚未接入这一执行路径。
- `CompileManager::link` 的依赖收集是私有的，返回顺序也没有为“先 JIT 依赖、再 JIT 入口”准备。
- 语言当前没有命令行参数读取语义；`build` 生成的 `main(void)` 忽略操作系统参数。本设计把 build/run 的 runtime entry 统一为带 `argc/argv` 的启动 API，并为两者约定程序名槽位。

## Goals / Non-Goals

**Goals:**

- 提供 `biu run <module> [-- <other-args>]`，与 `biu build` 使用同一套入口解析和编译流程，但通过进程内 JIT 执行入口 init。
- 支持入口的运行时 `import` 依赖：依赖 module 的 init 入口可由 JIT 代码解析，并继续复用运行时 `moduleCache` 的实例化/缓存语义。
- 统一 `build`/`run` 的运行期入口：两者都通过带参数的启动 API 将 argv 写入 `runtime_ctx`；`run` 为 `[<module>原文] + -- 后参数`（无 `--` 时仅 module），`build` 为操作系统 `argc/argv`（含可执行文件路径）。不新增语言级参数读取 API。
- 不在当前目录产生构建产物或 `.biu_cache`，运行结束清理临时目录。
- 复用既有运行期/异常/退出语义，不引入第二套启动器。

**Non-Goals:**

- 不新增 Mobius 语言级参数读取 API、`builtin.Args` / `builtin.argv` 或 `main` 语法。
- 不改变 `biu build` 的输出命名/链接/rpath/退出码语义，也不改变其不要求用户编写 `main` 的约束；仅让生成的启动 `main` 接收并传递 OS `argc/argv`。
- 不实现 compile-time macro 入口的 JIT 注入；`#biu:macro` 的编译期依赖规则保持与 `build` 相同，本次 `run` 只执行运行期入口 init 及运行期 `import` 触发的 init。
- 不提供交互式 REPL、调试器、`--lib`、JIT 优化选项或跨进程服务化运行。
- 不将 JIT 结果写入 `.biu_cache` 或磁盘对象缓存。

## Decisions

### 1. 复用 build 的入口解析与编译流程

`run` 直接复用 `resolveBuildEntry` / `resolveEntryModulePath` 的入口规则和 `CompileManager` 的 `clean` → `emit(entry).wait()` 流程；只是不调用 `link`，也不计算输出路径/`-o`。目标错误、package 根、目录 module 缺实现等错误文本与 `build` 保持一致。

这样 `run` 的包/模块名、import 搜索路径、编译器注释和宏依赖行为天然与 `build` 一致，避免出现第二套入口解析。

### 2. 为 JIT 提供依赖优先的 module 快照

把 `CompileManager::link` 中的“从入口沿 `dependencies` 收集全部 module”抽成可复用接口（例如 `collectReachableModules(entry)`，返回规范的 module 全名 + MLIR 文本），并采用**依赖优先**顺序。

- JIT 按此顺序建立每个 module 的执行引擎：先完成依赖引擎并取得其 init 函数地址，再建立依赖它的 module 引擎。
- 现有 `link` 改用它，保持对象链接结果不变。
- 同时返回入口全名，供符号查找与运行期启动使用。

替代方案是把所有 module 的 MLIR 拼成一个大 module 后单引擎 JIT。这需要处理重复的运行时函数声明、内部符号冲突和跨 module 的初始化/模块缓存语义，复杂度高于逐 module 引擎；依赖优先的多引擎方案可直接沿用现有测试中的单 module JIT 模式。

### 3. 每个 module 一个 MLIR ExecutionEngine，跨 module 注册 init 符号

JIT 后端（新增独立实现，放在编译器侧并链接 `biu_rt`）对每个可达 module：

1. 解析其 MLIR 文本，执行与原生后端一致/相容的 `SCF → CF`、`ControlFlow → LLVM`、`Func → LLVM`、`ConvertToLLVM` 降级并校验；
2. 建立该 module 的 MLIR `ExecutionEngine`；运行时 C 符号由 `libbiu_rt.so` 提供，生成代码需要的 `biu_module$init$builtin` 也来自运行时库；
3. 把此前已解析出的、该 module 依赖的 module init 函数地址注册进本引擎；
4. 查找本 module 的 `biu_module$init$<mangle(fullName)>`，保存函数指针与引擎生命周期；
5. 继续处理依赖方 module。

入口也由同一个流程建立；最终用入口 init 指针调用运行期启动 API。所有引擎必须保活到入口 init 及嵌套 import 全部返回。

运行时 C 符号走运行时共享库，而不是在编译器里再维护一份生成代码的 C 符号清单；这样 `irDeclareRuntimeFns` 增删函数时不会出现生产 JIT 与测试夹具各写一套清单的漂移。跨 module 的 `biu_module$init$*` 是 JIT 产物，不能从运行时库取得，因此显式注册。引擎创建、加载运行时库、符号查找任一步失败都转为 `biu: ...` 错误并使命令退出 1。

### 4. 统一 build/run 运行期启动入口

`biu_runtime_run_module_with_args` 是 build 与 run 共用的运行期启动 API：它初始化 GCState / 底部帧 / runtime_ctx / builtin / 入口 module shell，把传入的 `argc/argv` 写入 `runtime_ctx.programArgc/programArgv` 后调用入口 init。既有 `biu_runtime_run_module` 保留为无参数委托；两条生产路径都使用带参数版本。

- **build**：生成的启动文件由 `main(void)` 改为 `main(int argc, char **argv)`，直接调用 `biu_runtime_run_module_with_args(entry, ..., argc, argv)`；`argv[0]` 是操作系统给出的可执行文件调用路径，其余参数保持原样。
- **run**：CLI 把 `<module>` 原文作为 `argv[0]`，后面追加 `--` 后的参数；无 `--` 时 `argc = 1`。该向量传给 JIT 启动路径，后者同样调用带参数启动 API。
- 本次不增加任何 builtin 绑定；`runtime_ctx` 参数只供未来语言 API 使用。build 的产物、链接、rpath 与退出码规则不变。

编译器可执行文件需要链接 `biu_rt`；`biuc_core` 的 JIT 后端同时需要运行时头文件和 `BIU_RT_LIBRARY_DIR`，以配置的 `libbiu_rt.so` 作为 JIT 运行时符号来源。

### 5. 使用 argparse 的 `--` 选项 + `remaining()` 捕获程序参数

当前 argparse v3.1 不把裸 `--` 当作自动终止符（它会落入 unknown option），但提供 `Argument::remaining()`。在 `run` 子解析器中显式声明一个名为 `--` 的选项并启用 `.remaining()`（默认值为空字符串向量）：

- `biu run demo.biu -- --help --check value`：parser 识别 module 与 `--`，remaining 原样捕获 `--help`、`--check`、`value`，不触发编译器帮助或 `fmt --check`。
- `biu run demo.biu`：`--` 未使用，程序参数为空。
- `biu run demo.biu value -- x` 或 `biu run demo.biu --check`：`--` 前多余位置参数或未知选项由 argparse 报错。
- `biu run demo.biu --help` 仍使用 argparse 默认 help；要把它传给程序，需放在 `--` 之后。

这样移除 `runArgs` 的自定义预拆分，参数捕获和错误诊断统一由 argparse 处理；`cmdRun` 再从解析结果取出 post-`--` 向量，并按 `[<module>原文, ...]` 构造运行期 argv。

### 6. 临时目录而非 `.biu_cache`

`run` 使用系统临时目录下的唯一目录作为 `CompileManager` 的 cacheDir。该目录在命令结束（包括编译、JIT、init 与清理失败）时由 RAII 清理；不创建当前目录的 `.biu_cache`，也不生成 ELF/对象文件。编译结果只保存在内存中的 MLIR/编译记录和 JIT 引擎中。

因此 `run` 适合脚本和一次性运行，但不会提供增量编译缓存；需要缓存的执行仍使用 `build`。

### 7. 输出与退出码

- 成功：不输出编译器进度或“已生成”消息；stdout/stderr 只可能来自被运行程序与运行期错误。
- 参数/入口/编译/依赖/JIT/临时目录错误：`biu: ...` 到 stderr，退出码 1。
- 入口 init 的未捕获异常：沿用 `biu_exception_entry_boundary` 的现有输出（如 `uncaught ...`）与非零返回码，不另造错误格式。
- 运行期启动返回非零时直接作为 `run` 的退出码。

## Risks / Trade-offs

- **[跨引擎符号解析失败] →** 依赖优先建引擎，并在每个引擎创建后注册已解析的依赖 init；增加覆盖直接 import、多层 import、重复 import 的 JIT 测试；符号缺失必须报错，不能把入口执行成功当作成功。
- **[运行时 C 符号清单漂移] →** 使用运行时共享库作为生成代码的符号来源，避免在编译器内维护第二份手工清单；同时保留加载失败的可诊断错误。
- **[`runtime_ctx` ABI 变化] →** 这是内部 ABI，编译器与新 `libbiu_rt.so` 必须一起重建；启动 API 采用追加函数、旧 API 委托的方式。build 产物的输出/链接/rpath/退出不变，仅扩展其运行期参数存储。
- **[参数对 Mobius 代码不可见] →** 这是本次明确范围；规格/文档写清只有运行期上下文字段，不新增 builtin。build 与 run 的参数数组都含程序名槽位，但 `argv[0]` 的值分别是调用时的可执行文件路径与用户给出的 `<module>` 原文；未来增加语言 API 时再决定列表类型。
- **[build 可执行程序行为扩展] →** build 产物从此在 runtime 内接收 OS `argc/argv`，但当前语言无读取入口，输出/链接/rpath/退出不受影响；测试用生成启动源与 runtime API 双层覆盖，避免改变既有构建契约。
- **[临时目录清理失败] →** 使用 RAII，并把清理失败作为命令错误报告；不能静默留下临时目录。编译/JIT 失败路径同样执行清理。
- **[argparse `--` / `remaining()` 语义依赖] →** 使用固定版本的 argparse API，并用测试覆盖 `--` 后 `--help` 透传、空 `--`、无 `--`、分隔符前多余位置参数与未知选项；升级 argparse 时重跑这些用例。
- **[JIT 与编译器共享运行时的库加载问题] →** 使用编译配置的运行时库路径进行 JIT 符号解析，并保持编译器/测试对 `biu_rt` 的链接；新增的 `run` 端到端测试覆盖 builtin/import 与运行期错误。
- **[多引擎存活期] →** 引擎容器必须晚于入口 init 与所有 import 返回销毁；在 JIT 后端接口上明确生存期，禁止只返回裸 init 函数指针。

## Migration Plan

本变更是运行时入口的增量扩展：新增 `biu run`，并让 build 生成的启动 `main` 接收 `argc/argv`、写入 `runtime_ctx`；不改变 build 的输出、链接、rpath 与退出语义，也没有数据或语言迁移。回退时移除 `run` 子命令、JIT 后端、build 启动参数传递并恢复 `main(void)` 调用即可，不影响 `fmt`、`pkg init` 与现有产物格式。无需迁移配置或包格式。
