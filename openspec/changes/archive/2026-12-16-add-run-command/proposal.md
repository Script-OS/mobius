# Proposal

## Why

目前执行一个 `.biu` module 必须先执行 `biu build` 生成原生可执行文件，再运行产物。这个流程需要生成对象文件、启动文件并通过 `cc` 链接，对于脚本式运行、试验和自动化测试来说过重，而且会留下构建产物。

编译器已经能把 `$IR` 降级为 MLIR，测试中也已有使用 MLIR `ExecutionEngine` 直接执行入口 module init 的夹具，但主 CLI 尚未提供将其作为正式运行路径的入口。因此需要增加 `biu run`：即时解析、编译并 JIT 执行指定 module，不生成 ELF 或链接产物。

同时，`build` 产物与 `run` 在 runtime 上的启动入口需要统一：两者都通过同一个带参数的运行期启动 API，把程序名与参数写入 `runtime_ctx`。当前 `build` 生成的 `main(void)` 不接收命令行参数，而 `run` 只把 `--` 后的参数放进上下文；若不统一，未来依据 runtime 上下文提供参数读取能力时，两个启动路径会得到不同形状的 argv。

## What Changes

- 新增主 CLI 子命令 `biu run <module> [-- <other-args>]`：
  - `<module>` 沿用 `build` 的入口规则，支持 `.biu` 文件与带实现的目录 module；不提供 `-o`。
  - 使用现有前端完成解析、语义检查、transform、依赖解析与 MLIR 生成，并将入口及其可达的 `.biu` 依赖 module 交给进程内 JIT 执行。
  - 直接执行入口 module 的 init；成功完成后退出 0，不生成可执行文件，不调用 `cc`，也不要求用户编写 `main`。
  - JIT 运行期使用现有 `libbiu_rt.so`；`builtin` 仍来自运行时，不得被用户 module 替代。
  - `run` 使用临时工作目录，不建立或修改当前目录的 `.biu_cache`，命令结束后清理临时产物。
  - 编译、JIT、运行时初始化及入口 init 失败时以 `biu: ...` 报告到 stderr 并退出 1；入口 init 的未捕获异常沿用现有运行期边界报告方式。
  - 成功时不输出编译器进度信息；输出只来自 Mobius 程序自身。
- 统一 `build` 与 `run` 的运行期入口结构：
  - `run` 的运行期参数数组为 `[调用时的 <module> 原文, 全部 -- 后参数]`；没有 `--` 时数组只含 `argv[0]`。
  - `build` 生成的入口 `main` 接收操作系统 `argc/argv` 并原样传给运行期启动上下文；`argv[0]` 为调用时的可执行文件路径，其余参数保持原顺序与内容。
  - 两个入口使用同一个 `runtime_ctx` 参数字段和同一个带参数启动 API；不改变 build 的输出命名、原生链接、rpath 或退出码语义。
  - 本次**不新增 Mobius 语言级参数读取 API**（不增加 `builtin.Args` / `builtin.argv` 或类似变量/函数）。程序名与参数先进入运行期上下文，供后续语言能力使用。
- `--` 之后的参数不被 `biu` 解析为编译器选项；`run` 中位于 `<module>` 与第一个 `--` 之间的额外参数报错。
- 不改变 `build` / `pkg init` / `fmt` 的输出产物、解析/格式化行为与既有错误契约；仅扩展 build 可执行入口的参数存储。
- 补充 CLI、JIT、运行期启动、依赖执行、参数数组形状与错误路径测试及文档。

## Capabilities

### New Capabilities

- `run-command`: `biu run` 的模块目标解析、即时 JIT 执行、依赖 module 运行、运行期参数数组、临时运行环境、输出与失败/退出码契约。

### Modified Capabilities

- `build-output`: `biu build` 生成的入口从忽略参数改为接收 OS `argc/argv` 并写入运行期上下文；`argv[0]` 为调用时的可执行文件路径，不新增语言级参数 API。

## Impact

- **修改**：`src/biuc/cli.cpp`（`run` 子命令与 `--` 参数拆分/argv 构造）、`src/biuc/compile_manager.*`（复用入口可达 module 收集，供 JIT 使用）、运行期启动/上下文 API（保存启动期参数）、`src/biuc/native_backend.cpp`（生成的启动 `main` 接收 argc/argv）、相关 CMake 链接与 CLI/JIT/运行期测试、`docs/cli.md`、`docs/compile.md` 与运行期文档。
- **新增**：生产 JIT 运行后端（MLIR `ExecutionEngine`、跨 module 入口符号注册 + 现有运行期符号注册）、JIT 运行测试、`build-output` 变更规格。
- **不变**：`biu build` 的输出路径/命名、原生链接、rpath、退出语义与 `pkg init` / `fmt` 行为；Mobius 语言内置变量集合、默认解析/transform/MLIR 生成语义；不引入新的 `main` 语法，不在本次暴露语言级参数读取 API。
- **依赖**：编译器可执行文件需要链接 `biu_rt` 以在进程内复用 `libbiu_rt.so` 的运行时启动与对象系统；编译期 JIT 仍依赖现有 MLIR/LLVM。
