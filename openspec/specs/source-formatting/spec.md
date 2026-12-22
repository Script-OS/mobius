# source-formatting Specification

## Purpose

定义 `biu fmt` 的规范化格式化行为、注释保留与空行保留/压缩规则、目录/文件模式、检查与标准输出模式及错误退出语义。

## Requirements

### Requirement: fmt 命令与目标

`biu fmt <path>` MUST 支持单个 `.biu` 文件与目录。未提供模式选项时 MUST 原地格式化；单文件模式 MUST 只处理该文件，目录模式 MUST 递归处理目录内全部 `.biu` 文件，跳过目录名以 `.` 开头的目录（含 `.biu_cache`），并按稳定顺序处理。非 `.biu` 文件或非文件/目录目标 MUST 报错并退出 1。

#### Scenario: 单文件原地格式化

- **WHEN** 对语法合法的 `demo.biu` 执行 `biu fmt demo.biu`
- **THEN** `demo.biu` 被替换为规范格式内容，未生成其他文件

#### Scenario: 目录递归与跳过

- **WHEN** 目录包含 `a.biu`、`sub/b.biu`、`.hidden/c.biu` 和 `.biu_cache/d.biu`
- **THEN** `a.biu` 与 `sub/b.biu` 被格式化，隐藏目录与 `.biu_cache` 下的文件不被处理

#### Scenario: 非法目标

- **WHEN** 目标不是 `.biu` 文件也不是目录
- **THEN** 输出 `biu:` 错误并以退出码 1 结束

### Requirement: 规范化排版与 token 保真

格式化 MUST 使用 4 空格缩进单位，规范化行首缩进及 token 之间空白，并以单个换行符结束文件。格式化 MUST NOT 改变任何 token 的原文（标识符、字面量、关键字、符号）、语句顺序或表达式结构，也不得自动换行或做语义改写。

#### Scenario: 缩进与空白

- **WHEN** 输入使用混合缩进且运算符两侧空白不统一
- **THEN** 输出使用 4 空格缩进，并按项目规范统一 token 间空白

#### Scenario: token 原文保持不变

- **WHEN** 输入包含字符串转义、带数字分隔符的整数、装饰器和自定义标识符
- **THEN** 这些 token 的拼写、转义和顺序与输入完全一致

#### Scenario: 无自动换行

- **WHEN** 一条合法语句的行宽很长
- **THEN** 格式化后仍保持同一行，不自动折行

### Requirement: 空行保留、压缩与不自动插入

本阶段格式化 MUST NOT 自动插入任何空行。文件内部的原有空行 MUST 保留；连续空行 MUST 合并为一个空行；文件开头与结尾的空行 MUST 删除。删除空行 MUST NOT 删除注释行或代码行；更完备的空行规范不在本次范围。

#### Scenario: 保留并压缩内部空行

- **WHEN** 源文件两条语句之间有单个空行，另两处有连续多个空行
- **THEN** 单个空行保留，两处连续空行各压缩为一个空行

#### Scenario: 删除文件首尾空行

- **WHEN** 源文件开头和结尾包含一个或多个空行
- **THEN** 格式化结果删除这些首尾空行，并以单个换行符结束

#### Scenario: 不自动插入空行

- **WHEN** 相邻的顶层 `def`、`class`、`interface`、`enum` 或普通语句之间没有空行
- **THEN** 格式化后不插入空行

#### Scenario: 保留空行不删除注释

- **WHEN** 一个独立注释行前后各有一个空行
- **THEN** 两个空行保留，注释行仍作为独立行保留

### Requirement: 注释完整保留

格式化 MUST 保留全部注释的原文、顺序与行尾/独立行归属：行尾注释仍位于同一格式化后的代码行，独立注释行按所在块缩进输出，文件头 `#biu:` / `#!` 与文件尾注释均不得丢失、重复或改写。格式化 MUST 使用注释保留模式解析源文件。

#### Scenario: 行尾与独立注释

- **WHEN** 源文件同时包含独立注释行和语句行尾注释
- **THEN** 格式化后注释数量、原文、顺序不变，行尾注释仍为行尾、独立注释仍独立成行

#### Scenario: 文件头与文件尾注释

- **WHEN** 文件以 `#biu:macro ...` / `#!` 开头并以注释结束
- **THEN** 这些注释全部保留在原相对位置，且不被解析为或重写为普通代码

### Requirement: --check 与 --stdout

实现 MUST 提供 `--check` 与 `--stdout`，两者 MUST 互斥。`--check` MUST 不写入任何文件，对存在格式差异或任何错误的运行退出 1，对全部已规范文件退出 0，并输出会发生变化的文件路径；`--stdout` MUST 只接受单个 `.biu` 文件，将格式化结果写到 stdout 而不写文件；`--stdout` 遇目录或非 `.biu` 文件 MUST 报错退出 1。

#### Scenario: check 有差异

- **WHEN** 对一个需要格式化的文件执行 `biu fmt demo.biu --check`
- **THEN** 不修改 `demo.biu`，输出该路径并以退出码 1 结束

#### Scenario: check 无差异

- **WHEN** 对已规范化文件执行 `biu fmt demo.biu --check`
- **THEN** 不修改文件、不报告变化，并以退出码 0 结束

#### Scenario: stdout 单文件

- **WHEN** 执行 `biu fmt demo.biu --stdout`
- **THEN** stdout 只包含格式化后的文件内容，源文件不变

#### Scenario: stdout 与目录/互斥选项

- **WHEN** 执行 `biu fmt dir --stdout` 或同时提供 `--check --stdout`
- **THEN** 报参数错误并以退出码 1 结束，不修改任何文件

### Requirement: 目录错误处理与退出码

目录模式 MUST 逐文件处理；某个文件读取、解析或写入失败时 MUST 报告错误并保持该文件不变，同时继续处理其他文件；只要存在任一失败，命令最终退出 1。单文件模式失败 MUST 保持源文件不变并退出 1。格式化只做语法解析，不解析 import / macro-import、不做语义检查、不触发编译或执行；语法合法但语义不合法的源文件仍可被格式化。

#### Scenario: 部分文件失败

- **WHEN** 目录中一个 `.biu` 文件含语法错误、另一个文件合法
- **THEN** 合法文件被格式化，错误文件保持原样，报告错误并以退出码 1 结束

#### Scenario: 语法合法但语义不合法

- **WHEN** 单文件语法合法但引用不存在的模块
- **THEN** 格式化成功，不报告模块/语义错误

#### Scenario: 格式化失败不写文件

- **WHEN** 单文件格式化过程中解析失败
- **THEN** 源文件字节不变，退出码为 1

#### Scenario: 幂等

- **WHEN** 对同一文件连续格式化两次
- **THEN** 第二次结果与第一次完全相同
