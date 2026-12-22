# build-output Specification

## Purpose

`build-output` 定义 `biu build` 的原生可执行文件输出：默认命名与 `-o`、依赖链接、运行期启动、动态运行时链接及错误/原子性。

## Requirements

### Requirement: build 输出可执行文件

`biu build <module> [-o <file>]` MUST 在成功时生成可运行的 ELF 可执行文件，并且只有链接完成后才报告成功。入口 `.biu` 文件或带实现的目录 module MUST 作为入口；入口 module 以及所有可到达的 `import` / `#biu:macro` 依赖 module MUST 进入同一个可执行文件。运行时 `builtin` MUST 来自 `libbiu_rt.so`，不得写成用户 module。

#### Scenario: 默认输出

- **WHEN** 在当前目录执行 `biu build demo.biu`
- **THEN** 当前目录生成可执行文件 `demo`，可运行并完成入口 module init

#### Scenario: 目录 module 输出

- **WHEN** 对 `lib/vec`（含 `lib/vec/vec.biu`）执行 `biu build lib/vec`
- **THEN** 当前目录生成可执行文件 `vec`

#### Scenario: 依赖链接

- **WHEN** 入口 module 通过 `import` 或 `#biu:macro` 依赖其他 module，且依赖 module 有 init 入口
- **THEN** 依赖的 init 符号与前端产物一起链接进同一个可执行文件，运行时不需要额外模块文件

### Requirement: 输出命名与 -o

- 未给 `-o` 时，输出文件 MUST 位于当前工作目录：`.biu` 入口取文件名去掉 `.biu` 的 stem，非 package 目录入口取目录名；目录入口自身含 `package.yaml` 时遵循 `package 目录默认命名`。
- `-o <file>` / `--output <file>` MUST 覆盖默认命名；相对路径按当前工作目录解析，绝对路径原样使用；输出路径的父目录 MUST 已存在。
- 目标路径是目录、入口 `.biu` 文件或入口目录 module 目录时 MUST 失败；已存在的普通文件 MAY 被新产物替换。
- 输出 MUST 以临时文件完成链接后再替换目标，失败不得留下新的或截断的输出文件。

#### Scenario: 显式输出路径

- **WHEN** 执行 `biu build demo.biu -o out/bin/demo`（父目录存在）
- **THEN** 只在 `out/bin/demo` 写出可执行文件，不生成默认 `demo`

#### Scenario: 拒绝覆盖输入

- **WHEN** 输出路径等于入口 `.biu` 文件，或 `-o` 指向与入口目录相同的位置
- **THEN** 构建失败，入口文件/目录不被修改

#### Scenario: 输出父目录不存在

- **WHEN** `-o missing/dir/app` 的父目录不存在
- **THEN** 构建失败并置非零退出码，不创建目录

### Requirement: package 目录默认命名

目录入口自身包含 `package.yaml` 时，未给 `-o` 的默认输出名 MUST 取该 `package.yaml` 中 package 的合法 `name`；`package.yaml` 无法读取、缺少 `name` 或名字不满足合法 package 名规则时，构建 MUST 失败且不产生默认输出。非 package 目录入口仍 MUST 取目录名。包根入口的实现文件 MUST 为 `<dir>/<package name>.biu`，缺少该文件时 MUST 构建失败；非 package 目录入口的实现文件 MUST 为 `<dir>/<dir>.biu`。本规则只影响默认输出命名和入口实现文件识别，不改变入口 module 的 package/module 解析与规范符号名。

#### Scenario: package 目录默认输出

- **WHEN** 目录 `pkgdir/` 自身含 `package.yaml`（`name: mypkg`）与实现 `pkgdir/mypkg.biu`，执行 `biu build pkgdir`
- **THEN** 当前目录生成 `mypkg`（不是 `pkgdir`），入口目录与源文件不被修改

#### Scenario: package 名不合法

- **WHEN** package 目录的 `package.yaml` 缺少合法 `name`（例如 `bad-name`）
- **THEN** 构建失败、退出码非零，且不产生默认输出

#### Scenario: package 目录缺少实现

- **WHEN** 入口目录自身含 `package.yaml`（`name: mypkg`）但没有 `pkgdir/mypkg.biu`
- **THEN** 构建失败，按既有规则报告目录 module 缺少实现文件

#### Scenario: 非 package 目录仍按目录名识别

- **WHEN** 目录 `lib/vec` 没有 `package.yaml`，实现文件为 `lib/vec/vec.biu`，执行 `biu build lib/vec`
- **THEN** 构建成功，默认输出名为 `vec`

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

### Requirement: 原生链接与运行时依赖

- 构建 MUST 将各 module 的 MLIR 降为原生 PIC 对象并链接，不得继续把 link 当作校验 stub。
- 可执行文件 MUST 动态链接 `libbiu_rt.so`；链接时 MUST 写入运行时库目录的 rpath，使产物在构建环境中可直接运行；运行时库目录 MUST 由编译器构建配置提供。
- 构建 MUST 使用系统 C 链接驱动（`cc`）完成最终链接；缺少链接器或运行时库时 MUST 以 `biu: ...` 报告并失败。
- `.biu_cache` MAY 保存中间对象与启动文件；最终可执行文件 MUST 位于用户指定/默认输出路径。
- 本项不定义 `--lib`；`build` 不新增动态库输出选项，`--lib` 作为未知参数保持失败。

#### Scenario: 动态链接与运行

- **WHEN** 在构建环境中运行默认输出产物
- **THEN** 动态加载 `libbiu_rt.so` 成功，入口 module init 执行

#### Scenario: 缺少运行时库

- **WHEN** 编译器无法找到配置的 `libbiu_rt.so` 或链接器失败
- **THEN** 构建失败、输出 `biu: ...`、退出码 1，最终输出路径不出现新产物

### Requirement: 构建失败与退出码

- 词法/语法/语义/import/宏注释错误、原生代码生成失败、启动文件生成/编译失败、链接器失败 MUST 统一使 `biu build` 退出 1，错误写 stderr，格式以 `biu: ` 开头。
- 成功构建 MUST 退出 0，并在 stdout 输出最终产物路径（或包含路径的完成信息）。
- 失败 MUST 不修改入口源码；不得把 target/对象文件写成最终输出文件。

#### Scenario: 编译失败无产物

- **WHEN** 对包含语法错误的入口 module 执行 `biu build`
- **THEN** 退出码 1，默认输出路径不存在，stderr 包含 `biu: `

#### Scenario: 链接失败无半成品

- **WHEN** 链接器失败
- **THEN** 目标输出路径不被替换为部分文件，退出码 1

### Requirement: 可选构建调试信息开关

`biu build` MUST 接受 `-g` / `--debug-info` 选项，用于显式请求生成构建调试信息。该选项 MUST 只影响调试信息生成，MUST NOT 改变入口解析、依赖链接、默认输出命名、输出路径校验、成功/失败结果或运行期语义；未提供该选项时，构建 MUST 保持既有行为。调试信息生成失败 MUST 使构建失败并遵循既有的 `biu: ` 错误输出和非零退出码规则。

#### Scenario: 显式启用调试构建

- **WHEN** 执行 `biu build demo.biu -g` 或 `biu build demo.biu --debug-info`
- **THEN** 构建正常完成并生成可执行文件，输出路径、退出码和成功输出与相同参数但不带调试选项的构建一致

#### Scenario: 默认构建不受影响

- **WHEN** 执行不带 `-g` / `--debug-info` 的 `biu build demo.biu`
- **THEN** 构建仍按既有规则完成，默认输出和错误行为不因新增选项改变

### Requirement: 原生构建 DWARF 行表

提供 `-g` / `--debug-info` 构建时，最终原生 ELF 可执行文件 MUST 包含标准 DWARF 行表，覆盖入口 module 及所有可达用户 `.biu` module 的源码位置。每个可执行源码位置 MUST 能映射回对应的 `.biu` 源文件、行号和列号；映射 MUST 足以让 LLDB/GDB 按 `.biu` 源文件行号设置断点并在断点处显示对应的函数调用栈。

#### Scenario: 源码行断点

- **WHEN** 以调试选项构建 `demo.biu`，并在 LLDB 或 GDB 中对 `demo.biu` 的某个可执行源码行设置断点后运行
- **THEN** 程序在对应源码位置停下，调试器可显示该位置的函数和调用栈

#### Scenario: 依赖模块行表

- **WHEN** 入口 module 通过 `import` 引入另一个有实现的用户 module，并以调试选项构建
- **THEN** 最终 ELF 同时包含两个用户 `.biu` 源文件的行表，调试器可分别在各自源文件中按行设置断点

### Requirement: 调试构建运行等价

带行表调试信息的原生可执行文件 MUST 保持与默认构建相同的语言层运行语义、入口初始化行为、标准输出、标准错误和退出码。调试信息 MUST NOT 要求运行期环境中存在调试器或额外调试库。

#### Scenario: 无调试器运行

- **WHEN** 直接运行以调试选项构建的可执行文件，且没有调试器附加
- **THEN** 程序仍正常完成入口 init，并按既有规则返回退出码

#### Scenario: 调试信息不影响异常路径

- **WHEN** 以调试选项构建的入口 module init 抛出未捕获异常
- **THEN** 产物仍按既有规则向 stderr 报告异常并以非零退出码结束
