# Spec Delta

## ADDED Requirements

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
