# run-command Specification

## Purpose

定义 `biu run`：即时解析、编译并通过进程内 JIT 执行 `.biu` 入口 module 及其运行期依赖，同时把 `<module>` 与 `--` 后参数形成运行期 argv 并保持临时运行环境的无产物语义。

## Requirements

### Requirement: run 命令与目标

`biu run <module> [-- <other-args>]` MUST 接受单个 `.biu` 文件或带实现的目录 module。入口解析、package/module 名、包根判定与错误条件 MUST 与 `biu build` 一致；缺少入口、非法目标或目录 module 缺实现文件时 MUST 以 `biu: ...` 报告并退出 1。`run` MUST NOT 接受输出路径参数。

#### Scenario: 单文件入口

- **WHEN** 对语法合法且 init 可正常完成的 `demo.biu` 执行 `biu run demo.biu`
- **THEN** 入口 module init 在当前进程中执行完成并以退出码 0 结束

#### Scenario: 目录 module 入口

- **WHEN** 对包含实现 `<dir>/<dir名>.biu` 的目录 module 执行 `biu run <dir>`
- **THEN** 该目录 module 的入口 init 被执行

#### Scenario: 非法或缺失入口

- **WHEN** 目标不存在、不是 `.biu` 文件也不是带实现的目录 module，或给出输出路径选项
- **THEN** 命令报告 `biu:` 错误并以退出码 1 结束

### Requirement: 即时 JIT 执行

`biu run` MUST 使用现有解析、语义检查、transform 与 MLIR 生成流程，在进程内将入口 module JIT 并执行其 init。运行时 `builtin` MUST 来自 `libbiu_rt.so`，不得由用户 module 实现。`run` MUST NOT 生成 ELF、调用系统链接器、要求用户编写 `main` 或新增 `main` 语法；编译期 macro-import 与 macro 入口语义 MUST 保持与 `build` 相同。

#### Scenario: 无原生产物

- **WHEN** 执行 `biu run demo.biu`
- **THEN** 不生成可执行文件、对象文件或启动文件，不调用 `cc`

#### Scenario: init 执行与正常退出

- **WHEN** 入口 module 的顶层 init 正常完成
- **THEN** `run` 返回 0，不额外输出编译器的成功提示

#### Scenario: 未捕获异常

- **WHEN** 入口 module init 触发未捕获异常
- **THEN** 运行期边界输出错误到 stderr，`run` 以非零退出码结束

### Requirement: 运行期依赖 module

`biu run` MUST 编译入口通过 `import` 可达的全部用户 module，并在同一进程中提供其 JIT init 入口。导入链 MUST 按现有 import 与 moduleCache 语义执行，同一 module 的 init 不得重复执行；跨 package 与多层 import 链 MUST 正常解析。`builtin` 仍作为运行时内置模块处理。JIT 或符号注册失败 MUST 报告错误并要求非零退出；编译期 macro-import 的依赖解析不因 `run` 改变。

#### Scenario: 导入用户 module

- **WHEN** 入口 module `import` 一个可达的用户 module
- **THEN** 被导入 module 的 init 被执行，入口使用其导入结果完成初始化

#### Scenario: 导入链与缓存

- **WHEN** 入口通过多层 `import` 依赖同一 module，且运行期重复取得该 module
- **THEN** 被依赖的 module init 只执行一次，后续取得命中同一 module 实例

#### Scenario: JIT 符号缺失

- **WHEN** 运行期导入目标的 JIT init 入口无法解析或注册
- **THEN** 命令报告错误，入口 init 不得被报告为成功

### Requirement: 程序参数传递

`<module>` 后第一个 `--` 分隔出的全部参数 MUST 原样追加到运行期启动参数数组；该数组的 `argv[0]` MUST 为调用 `biu run` 时给出的 `<module>` 原文（不解析、不规范化），其余元素为 `--` 后的参数。没有 `--` 时数组 MUST 只包含 `argv[0]`。编译器 MUST NOT 将这些参数解析为自己的选项；位于 `<module>` 与第一个 `--` 之间的额外参数 MUST 报错。本次 MUST NOT 新增 Mobius 语言级参数读取 API；`build` 输出程序的对应参数写入由 `build-output` 规格约束。

#### Scenario: 编译器样式参数

- **WHEN** 执行 `biu run demo.biu -- --help --check value`
- **THEN** 运行期参数数组为 `["demo.biu", "--help", "--check", "value"]`；`--help` 与 `--check` 不被当作 `biu` 选项，命令不显示编译器帮助、不触发 `fmt --check`，入口 init 正常执行

#### Scenario: 无参数分隔符

- **WHEN** 执行 `biu run demo.biu` 且没有 `--`
- **THEN** 运行期参数数组只包含 `"demo.biu"`（`argc = 1`）

#### Scenario: 分隔符前的多余参数

- **WHEN** 在 `<module>` 与 `--` 之间提供额外参数
- **THEN** 命令报参数错误并以退出码 1 结束

#### Scenario: 参数不能由 Mobius 代码读取

- **WHEN** Mobius 源码引用参数读取能力
- **THEN** 本次变更不提供新的 `builtin` 变量或函数；argv 仅保存在运行期上下文，`build` 输出程序的参数写入见 `build-output` 规格

### Requirement: 错误处理与退出码

编译、语义检查、import 解析、JIT 初始化或运行期错误 MUST 使 `run` 以退出码 1 结束；错误 MUST 写入 stderr。编译器与 JIT 错误 MUST 使用 `biu:` 前缀；入口 init 的未捕获异常 MUST 使用现有运行期入口边界报告。成功时 `run` MUST 不输出编译器进度或完成消息，stdout/stderr 仅来自被运行程序及其运行期错误。

#### Scenario: 编译失败

- **WHEN** 入口 module 含语法错误或语义错误
- **THEN** stderr 包含错误信息，退出码为 1，且不执行入口 init

#### Scenario: 运行期失败

- **WHEN** 入口 init 触发运行期错误但未捕获
- **THEN** stderr 报告异常，退出码为非零

#### Scenario: 成功静默

- **WHEN** 入口 init 正常完成且程序不自行输出
- **THEN** `run` 的 stdout 和 stderr 均为空，退出码为 0

### Requirement: 临时运行环境

`biu run` MUST 使用临时运行目录完成编译管理，MUST NOT 在当前工作目录创建或修改 `.biu_cache`。正常结束与失败结束 MUST 都清理本次创建的临时目录；运行失败 MUST 不修改入口源码。临时目录的创建或清理失败 MUST 以 `biu: ...` 报告并退出 1。

#### Scenario: 不创建缓存目录

- **WHEN** 在干净目录执行 `biu run demo.biu`
- **THEN** 当前目录不出现 `.biu_cache`、可执行文件或对象文件

#### Scenario: 失败后清理

- **WHEN** `biu run` 因编译、JIT 或运行期错误失败
- **THEN** 本次临时目录被清理，入口源码保持不变，退出码为 1

#### Scenario: 无临时目录残留

- **WHEN** 连续多次执行 `biu run`
- **THEN** 每次运行结束后不保留可辨识的临时编译目录
