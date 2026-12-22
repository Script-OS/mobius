# vscode-language-support Specification

## Purpose

为 Visual Studio Code 提供 Mobius 语言支持：以 Mobius 名称识别 `.biu` 文件、提供语法与语言配置、连接现有 `biu ls` 语言服务器，并支持编译和运行当前文件。

## Requirements

### Requirement: 扩展身份与语言关联

Visual Studio Code 扩展 MUST 以 `Mobius` 作为显示名和语言名称，提供语言 ID `mobius` 与 `.biu` 文件关联；语言功能 MUST 不依赖 CodeLLDB 即可使用。

#### Scenario: 打开 Mobius 文件

- **WHEN** 用户在 Visual Studio Code 中打开一个 `.biu` 文件
- **THEN** 编辑器把该文件识别为 Mobius 语言，并使用 `Mobius` 作为语言显示名

#### Scenario: 未安装 CodeLLDB

- **WHEN** 用户的 Visual Studio Code 没有安装 CodeLLDB
- **THEN** 语言识别、语言服务器和编译/运行命令仍可继续使用，扩展不因缺少调试器而激活失败

### Requirement: 语法高亮与语言配置

扩展 MUST 为 Mobius 的注释、字符串、整数/浮点、关键字、内建类型/值、装饰器、运算符和符号提供语法高亮，并 MUST 提供与冒号块、注释和括号一致的缩进、配对与折叠配置。

#### Scenario: 语法高亮

- **WHEN** 用户打开包含注释、转义字符串、数字、关键字、装饰器和运算符的 Mobius 源码
- **THEN** 这些词法元素获得对应的语法高亮，而不是全部显示为普通文本

#### Scenario: 块缩进与注释

- **WHEN** 用户在 `def`、`class`、`if`、`while` 等以 `:` 结尾的块头后换行，或使用行注释/括号配对
- **THEN** 编辑器提供与 Mobius 冒号块和 `#` 行注释一致的自动缩进、注释切换和括号闭合行为

### Requirement: `biu ls` 语言服务器集成

扩展 MUST 通过标准输入/输出启动现有 `biu ls` 语言服务器，并 MUST 提供全文同步、编译诊断、整文档格式化和 full semantic tokens 的编辑器集成；服务器启动失败或退出时 MUST 给出可操作错误且不崩溃。

#### Scenario: 未保存文档的诊断

- **WHEN** 用户在未保存的 `.biu` 文件中引入编译错误或修复错误
- **THEN** 编辑器诊断随当前内存文本更新，并在修复后清除

#### Scenario: 格式化与语义高亮

- **WHEN** 用户对已打开的 Mobius 文档执行格式化或修改标识符
- **THEN** 格式化通过 `biu ls` 应用，语义高亮按当前文档版本刷新

#### Scenario: 语言服务器启动失败

- **WHEN** 配置的 `biu` 可执行文件不存在或无法启动语言服务器
- **THEN** 扩展显示包含路径与修复提示的错误，保持其他编辑器功能可用，并允许在修正配置后重试

### Requirement: 编译与运行当前文件

扩展 MUST 提供构建和运行当前 `.biu` 文件的命令；执行前 MUST 保存当前文档，MUST 使用工作区目录（无工作区时为文件目录）作为工作目录，并在输出中反映编译器结果。

#### Scenario: 构建当前文件

- **WHEN** 用户对已保存或未保存的 Mobius 文件执行构建命令
- **THEN** 扩展先保存文件，再运行 `biu build`，并在输出中显示编译结果或错误

#### Scenario: 运行当前文件

- **WHEN** 用户对 Mobius 文件执行运行命令
- **THEN** 扩展先保存文件，再启动 `biu run`，并允许在集成终端中查看程序输出和输入

#### Scenario: 无效输入或编译失败

- **WHEN** 当前文件不是 `.biu` 文件、文件无法保存、编译器缺失或构建失败
- **THEN** 扩展给出明确错误，不把失败当作成功，也不继续启动运行或调试会话

### Requirement: 编译器路径设置

扩展 MUST 提供 `mobius.compilerPath` 设置，默认值为 `biu`；该设置 MUST 同时作用于语言服务器、构建和运行命令，并 MUST 在修改后使语言服务器重启并采用新路径。

#### Scenario: 默认路径与自定义路径

- **WHEN** 用户使用 PATH 中的 `biu`，或通过 `mobius.compilerPath` 指定一个可执行文件的绝对路径
- **THEN** 语言服务器和编译/运行命令使用对应的编译器

#### Scenario: 修改路径

- **WHEN** 用户在扩展运行期间修改 `mobius.compilerPath`
- **THEN** 语言服务器按新路径重启，后续构建/运行命令使用新路径；若新路径无效则显示可操作错误
