# Tasks

## 1. Dependency and build integration

- [x] 1.1 在 `CMakeLists.txt` 中用 FetchContent 固定引入 `lsp-framework` 2.0.0（tag `2.0.0` / commit `2f7224dfa99f0afe23220a80dd327d3cfe2944b4`），关闭 examples/tests/install 选项，并把其 `lsp` target 链接到 `biuc_core`（及直接使用框架类型的测试目标）。确认没有加入 `nlohmann_json` 或 LLVM JSON；完整重新配置/构建并验证 `<lsp/server_endpoint.h>` 与生成类型可用。
- [x] 1.2 在 `docs/PROJECT_OVERVIEW.md` 的依赖/构建说明中记录新增依赖、固定版本、FetchContent 的首次配置网络要求、MIT 许可证和框架内嵌 LSP 元模型的 CC BY 4.0 声明；验证文档片段与 CMake 配置一致。

## 2. Reusable in-memory compilation and entry resolution

- [x] 2.1 为 `CompileContext` 增加从 `(filename, source_text)` 构造内存源码的路径，内部沿用既有 Tokenizer/TokenStream；用编译/解析测试验证未保存文本的错误位置、注释和语义检查与磁盘源码路径一致。
- [x] 2.2 为 `CompileManager` 增加可选的内存源码覆盖快照，使 `compile` 对入口及 `import` 依赖优先使用覆盖内容，未覆盖时保持磁盘读取；用 `compile_manager` 测试验证打开依赖使用未保存文本且不修改磁盘。
- [x] 2.3 将 CLI 中的 `resolveBuildEntry` / `resolveEntryModulePath` 抽为 CLI 与 LSP 共用的内部辅助模块，更新调用点和相关编译/CLI 测试，确保 build/run 的入口解析与错误行为不变。
- [x] 2.4 在 `docs/compile.md` 记录内存源码覆盖层与共享入口解析的边界（仍不改变 `.biu` 解析/编译语义），并用现有 `compile_manager`/CLI 回归测试验证。

## 3. `biu ls` CLI and LSP lifecycle

- [x] 3.1 在现有 argparse CLI 中注册无参数的 `ls` 子命令并分派到语言服务入口；`biu ls demo.biu`、未知选项等参数错误必须走既有 CLI 错误路径，`--help` 仍由 argparse 处理。用 CLI 测试验证分派/参数错误。
- [x] 3.2 用 `lsp::ServerEndpoint` 和标准输入/输出实现服务核心，处理 initialize/initialized/shutdown/exit 与 LSP 生命周期；initialize 仅声明 openClose/full 文本同步和文档格式化，不声明未实现能力。用协议测试验证能力字段、初始化前/关闭后请求拒绝、正常/未 shutdown 退出的退出码。
- [x] 3.3 确保 stdout 仅由 LSP 框架输出协议消息，服务日志/启动错误写 stderr，并验证 `biu ls` 启动失败或传输错误时非零退出；补充 CLI/协议错误路径测试。
- [x] 3.4 在 `docs/cli.md` 增加 `biu ls` 章节，说明 stdio、生命周期、能力、退出码、stdio stdout 契约和首版不支持的补全/悬停/跳转；同步更新 `docs/PROJECT_OVERVIEW.md` / `docs/roadmap.md` 的命令与实现状态。

## 4. Document synchronization, diagnostics, and formatting

- [x] 4.1 实现 LSP 文档表：URI 到规范化绝对路径/文本/版本的映射，以及 didOpen、full-sync didChange、didClose；只跟踪 `.biu` 文件。用协议测试覆盖打开、未保存修改、关闭清理和 URI 规范化。
- [x] 4.2 实现诊断编译管线：复用入口解析，在独立临时目录中用内存覆盖创建 `CompileManager`，捕获编译器错误并对触发文档发布/清除 LSP 诊断；用测试验证未保存入口/依赖、成功清空、依赖文件错误回退和 `.biu_cache` 不落地。
- [x] 4.3 实现编译器错误解析与 UTF-16 Position 映射：把 `file:row:col: message` 转为 LSP Range，行/列 0-based、列按 UTF-16 code unit，覆盖到行尾；用 ASCII、非 ASCII、越界/缺失位置单测验证。
- [x] 4.4 实现 `textDocument/formatting`：对已打开文档当前内存文本调用现有格式化器，返回全文 TextEdit 或空列表，不写磁盘；格式化失败返回 LSP 错误且服务继续运行。用协议/格式化测试覆盖未保存修改、已格式化、语法错误。
- [x] 4.5 保证诊断/格式化错误隔离和临时目录 RAII 清理，服务在任何业务错误后继续处理后续消息；用顺序协议测试验证 stdout 无非协议文本、工作区无临时产物、错误后继续服务。

## 5. Integration verification

- [x] 5.1 重新配置/构建项目，运行新增 LSP/CLI/编译单元测试与全量 ctest，执行 `openspec validate "add-ls-command" --type change --strict`；确认 `biu ls` 端到端生命周期、诊断、格式化、未保存覆盖和退出码均符合规格。
