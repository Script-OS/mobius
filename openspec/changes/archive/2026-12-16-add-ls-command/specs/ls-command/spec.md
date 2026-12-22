# Spec Delta

## Purpose

为 `biu ls` 定义基于 stdio 的 LSP 行为契约，使编辑器能够对未保存的 `.biu` 文档获得编译诊断和格式化结果，同时不改变既有 CLI、编译器与语言语义。

## ADDED Requirements

### Requirement: ls 命令与 stdio 传输

`biu ls` MUST 启动一个通过标准输入/输出通信的 language server，且 MUST NOT 接受模块、输出路径或其他位置参数；未知选项与多余参数 MUST 以 CLI 参数错误失败。服务 MUST 使用带 `Content-Length` 的 LSP/JSON-RPC 消息，stdout MUST 只输出协议消息；运行日志和非协议错误 MUST 写入 stderr。

#### Scenario: 启动语言服务

- **WHEN** 以 `biu ls` 启动服务并由客户端发送 initialize 请求
- **THEN** 服务通过 stdout 返回合法的 initialize 响应，且 stdout 中不含日志或进度文本

#### Scenario: 非法参数

- **WHEN** 执行 `biu ls demo.biu` 或向 `ls` 传入未知选项
- **THEN** 命令以参数错误失败、退出码非零，且不进入 LSP 消息循环

#### Scenario: 协议消息可跨多次往返

- **WHEN** 客户端在 initialize 之后继续发送 initialized、文档消息和请求
- **THEN** 服务持续读取并响应 stdin 上的 LSP 消息，直到收到 exit 或输入关闭

### Requirement: LSP 生命周期与能力

服务 MUST 处理 `initialize` / `initialized`、`shutdown`、`exit`，并 MUST 拒绝初始化前及 `shutdown` 后的普通请求。`initialize` 响应 MUST 声明全文文档同步（`openClose=true`、`change=Full`）和 `documentFormattingProvider=true`；本次 MUST NOT 声明或提供补全、悬停、跳转、语义高亮或代码操作。正常 `shutdown` 后收到 `exit` 时进程 MUST 退出 0；未先 `shutdown` 的 `exit` MUST 以非零退出码结束。

#### Scenario: 初始化能力声明

- **WHEN** 客户端发送合法的 initialize 请求
- **THEN** 响应声明 openClose/full 文本同步和文档格式化能力，且不声明补全、悬停或跳转能力

#### Scenario: 生命周期约束

- **WHEN** 客户端在 initialize 之前发送普通请求，或在 shutdown 之后发送除 exit 外的消息
- **THEN** 服务返回 JSON-RPC/LSP 错误而不执行该请求

#### Scenario: 正常关闭

- **WHEN** 客户端先发送 shutdown 请求，再发送 exit 通知
- **THEN** 服务退出消息循环并以退出码 0 结束

#### Scenario: 未关闭便退出

- **WHEN** 客户端未发送 shutdown 而直接发送 exit 通知
- **THEN** 服务以非零退出码结束

### Requirement: 文档同步与未保存内容

服务 MUST 跟踪已打开的 `.biu` 文档：`didOpen` 记录客户端提供的文本，`didChange` 以全文更新该文本，`didClose` 移除跟踪。诊断和格式化 MUST 使用当前内存文本而非磁盘内容；当打开的文档被其他 module 作为 `import` 依赖编译时，服务 MUST 同样使用其未保存内容。`didClose` 后服务 MUST 移除该文档的覆盖内容并清除其诊断。

#### Scenario: 未保存修改驱动诊断

- **WHEN** 客户端打开一个 `.biu` 文档并在未写盘的情况下通过 didChange 将其改为含语法错误的内容
- **THEN** 服务基于更新后的内存内容更新该文档的诊断

#### Scenario: 未保存依赖参与编译

- **WHEN** 文档 A 导入文档 B，且 B 在编辑器中已有未保存修改
- **THEN** 编译 A 时使用 B 的内存内容而不是磁盘上的旧内容

#### Scenario: 关闭后清理

- **WHEN** 客户端发送 didClose
- **THEN** 服务移除该文档的覆盖内容并发布空诊断以清除其错误

### Requirement: 编译诊断

收到 `.biu` 文档的 `didOpen` / `didChange` 后，服务 MUST 编译该文档并向触发文档的 URI 发布 LSP 诊断。编译失败 MUST 发布至少一个 Error 级诊断，消息 MUST 保留完整编译器错误文本；编译成功 MUST 发布空诊断以清除旧错误。诊断编译 MUST 不启动运行期程序，也不要求用户先保存文件。

#### Scenario: 语法错误产生诊断

- **WHEN** 客户端打开或修改一个含词法/语法错误的 `.biu` 文档
- **THEN** 服务向该文档 URI 发布包含错误消息的 Error 诊断

#### Scenario: 语义错误产生诊断

- **WHEN** 客户端打开或修改一个能解析但语义检查失败的 `.biu` 文档
- **THEN** 服务向该文档 URI 发布 Error 诊断且服务保持运行

#### Scenario: 修复后清除诊断

- **WHEN** 文档经 didChange 变为可成功编译
- **THEN** 服务为该 URI 发布空诊断数组

### Requirement: 诊断位置映射

当编译器错误位置属于触发文档时，诊断范围 MUST 从该位置开始并覆盖到该行行尾；位置 MUST 转换为 LSP 的 0-based `Position`，并依照 UTF-16 code unit 计算列偏移。错误指向其他文件或没有可用位置时，诊断 MUST 使用触发文档的 `(0,0)` 位置，并 MUST 在消息中保留原始错误文本（包含原始文件位置）。

#### Scenario: 行列转换

- **WHEN** 编译器报告触发文档第 3 行第 5 列的错误
- **THEN** 诊断范围的起点为 LSP 的 `line=2, character=4`，终点覆盖到该行末尾

#### Scenario: 非 ASCII 行内列偏移

- **WHEN** 错误位置之前存在非 ASCII 字符
- **THEN** 诊断列偏移按 UTF-16 code unit 计算，能够落在客户端文本的对应位置

#### Scenario: 错误属于依赖文件

- **WHEN** 编译触发文档时编译器报告的位置属于另一个文件
- **THEN** 服务仍向触发文档发布置于 `(0,0)` 的诊断，消息中保留原文件位置与错误文本

### Requirement: 文档格式化

`textDocument/formatting` MUST 对已打开的 `.biu` 文档使用当前内存内容并应用项目既有的格式化规则，MUST NOT 写磁盘。格式化结果发生变化时 MUST 返回一个覆盖全文的 TextEdit；内容无变化时 MUST 返回空编辑列表。解析或格式化失败 MUST 返回 LSP 错误响应，且服务 MUST 继续运行。

#### Scenario: 格式化未保存内容

- **WHEN** 客户端对含未保存格式修改的打开文档请求格式化
- **THEN** 响应返回覆盖全文的 TextEdit，磁盘文件保持不变

#### Scenario: 已格式化文档

- **WHEN** 打开的 `.biu` 文档已经符合项目格式规则
- **THEN** 格式化响应返回空编辑列表

#### Scenario: 格式化失败

- **WHEN** 打开的 `.biu` 文档存在语法错误而无法格式化
- **THEN** 请求返回 LSP 错误响应，服务保持运行并继续处理后续消息

### Requirement: 临时编译环境

诊断编译 MUST 使用临时运行目录，MUST NOT 在打开文档所在工作区创建或修改 `.biu_cache`、可执行文件、对象文件或启动文件。每次诊断编译结束（成功或失败）MUST 清理本次临时目录；服务 MUST 不修改入口或依赖源文件。

#### Scenario: 不污染工作区

- **WHEN** 客户端打开并反复修改工作区中的 `.biu` 文档
- **THEN** 工作区不出现 `.biu_cache`、可执行文件或对象文件

#### Scenario: 失败后清理

- **WHEN** 文档诊断编译失败
- **THEN** 本次临时编译目录被清理，源文件内容保持不变

### Requirement: 错误隔离与退出

编译和格式化错误 MUST 只影响对应文档或请求，服务 MUST 继续处理后续 LSP 消息。未处理异常 MUST NOT 向 stdout 写出非协议文本。CLI 参数错误、初始化失败或不可恢复的输入/输出错误 MUST 写入 stderr，并以非零退出码结束进程。

#### Scenario: 格式化错误后继续服务

- **WHEN** 初始化完成后，一个格式化请求因语法错误失败，随后客户端发送另一个合法请求
- **THEN** 后续合法请求仍能正常处理

#### Scenario: stdout 保持协议通道

- **WHEN** 编译或格式化内部发生异常
- **THEN** 错误不会以纯文本写入 stdout，stdout 中只出现 LSP/JSON-RPC 消息

#### Scenario: 不可恢复错误

- **WHEN** CLI 参数非法或标准输入/输出出现不可恢复错误
- **THEN** 错误信息写入 stderr，进程以非零退出码结束
