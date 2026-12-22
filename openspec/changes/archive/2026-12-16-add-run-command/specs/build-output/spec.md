# Spec Delta

## MODIFIED Requirements

### Requirement: 可执行入口与运行时初始化

生成的可执行文件 MUST 提供原生 `main(int argc, char **argv)`，且不要求用户编写 `main`：

- 启动 MUST 初始化 GCState、`runtime_ctx`、底部栈帧与 `builtin` module，构造入口 module shell，并调用入口 module 的 `biu_module$init$*`。
- 启动 MUST 不创建编译环境，不执行 JIT 或任何编译期 macro；被链接的依赖 module init 仍由生成代码经函数指针调用。
- 入口 module init 完成后，程序 MUST 正常退出 0；入口 module init 留下未捕获异常时，MUST 通过入口边界输出 stderr、清理异常并以非零退出码结束；运行时初始化失败 MUST 同样非零退出并报告。
- 可执行入口 MUST 接收操作系统 `argc/argv` 并原样写入运行期启动上下文；`argv[0]` MUST 为调用时的可执行文件路径，其余参数 MUST 保持原顺序与内容。本次不新增用户可见 `main` 语法、语言级参数读取 API 或 `main` 模块变量。

#### Scenario: 程序正常运行

- **WHEN** 构建并运行一个 init 正常完成的入口 module
- **THEN** 进程退出码为 0

#### Scenario: 未捕获异常

- **WHEN** 构建并运行一个 init 中 `raise` 且未捕获的入口 module
- **THEN** 进程向 stderr 报告异常并以非零退出码结束

#### Scenario: 无编译环境

- **WHEN** 在具备 `libbiu_rt.so` 及其系统依赖、但没有编译器 / MLIR / JIT 的环境中运行产物
- **THEN** 不访问编译环境或编译期宏入口，仍能完成入口 init

#### Scenario: 命令行参数进入运行期上下文

- **WHEN** 构建后的可执行文件以 `./demo alpha --beta` 运行
- **THEN** 运行期启动上下文收到 `argc = 3` 与 `argv = ["./demo", "alpha", "--beta"]`，参数不被编译器解释或改写
