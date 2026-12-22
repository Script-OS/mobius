# Proposal

## Why

目前编译器只能通过一次性 CLI 调用完成构建、运行或格式化；编辑器在保存文件后调用 CLI，无法通过常驻进程获得实时诊断和格式化结果。编译器已经具备解析、语义检查、import 处理、源码位置和格式化能力，可以复用为 language server。

实现 language server 需要 JSON-RPC/LSP 消息与类型。项目当前没有 JSON/LSP 依赖；经分析，采用 C++20 的 `lsp-framework` 2.0.0 可以一次提供类型安全的 LSP 消息、JSON 编解码和标准 IO/传输处理。选择固定版本通过 CMake FetchContent 引入，不额外引入 `nlohmann_json` 或复用 LLVM JSON。首个版本只做生命周期、诊断、格式化与未保存文档，不扩大语言语义或现有 CLI 行为。

## What Changes

- 为主 CLI 增加 `biu ls` 子命令：启动通过标准输入/输出通信的 language server；无模块位置参数，不构建 ELF、不启动运行期程序。
- 支持 LSP 基础生命周期：`initialize` / `initialized`、`shutdown`、`exit`；按 LSP 约定处理初始化前/关闭后请求。
- 支持全文文档同步（full sync）：`textDocument/didOpen`、`didChange`、`didClose`；服务维护未保存文档的内存覆盖层，诊断和格式化基于编辑器内容而非磁盘旧内容。
- 首次发布 `biu ls` 的 LSP 能力：
  - 编译器诊断：打开/修改 `.biu` 文档后编译，将编译器错误转换成 LSP 诊断并发布；成功后清空该文档诊断。
  - 文档格式化：`textDocument/formatting` 使用现有 `formatSource`，返回整文档文本编辑；格式化失败通过 LSP 请求错误报告。
  - 不提供补全、悬停、跳转、语义高亮或代码操作。
- 复用 build/run 的入口解析、`CompileManager` 编译流程和格式化器；为未保存文档增加受控的内存源码覆盖能力，不要求用户先保存文件，不生成或修改当前目录的 `.biu_cache`。
- 引入 `lsp-framework` 2.0.0（MIT，C++20，CMake，内含 JSON 与 LSP 类型；其 LSP 元模型声明为 CC BY 4.0）作为唯一新的运行时/构建依赖，通过 CMake FetchContent 固定到 2.0.0 tag；不新增 `nlohmann_json`、LSP 无关 JSON 库或 LLVM JSON 使用。
- 不改变 Mobius 语言文法、语义、运行期 ABI、`build` / `run` / `fmt` / `pkg init` 的既有行为；补充 LSP 单元/端到端测试、CLI 帮助与文档。

## Capabilities

### New Capabilities

- `ls-command`: `biu ls` 的 stdio LSP 启动、生命周期、文档同步与未保存内容覆盖、编译诊断、文档格式化及错误/退出契约。

### Modified Capabilities

（无。既有 CLI、格式化、编译与构建规格的要求不变。）

## Impact

- **修改**：`CMakeLists.txt`（FetchContent 引入并链接 `lsp-framework` 2.0.0）、`src/biuc/cli.cpp`（注册/分派 `biu ls`）、`CompileManager` / `CompileContext`（未保存源码覆盖和编译诊断入口）、入口解析辅助代码（供 CLI 与 LSP 共用）、文档与测试。
- **新增**：LSP 服务实现与文档状态/诊断映射模块、LSP 集成/协议测试、`ls-command` 规格。
- **依赖**：新增 `lsp-framework` 2.0.0；不复用 LLVM JSON，不引入 `nlohmann_json`。首次 CMake 配置需要联网获取固定版本源码；构建中会生成并编译框架的 LSP 类型/序列化代码。
- **不变**：Mobius 语言与运行期行为、现有 `pkg init` / `build` / `run` / `fmt` 的命令行契约、`build-output` / `run-command` / `source-formatting` 等规格；不增加补全、悬停、跳转、LSP 工作区配置或 TCP 传输。
