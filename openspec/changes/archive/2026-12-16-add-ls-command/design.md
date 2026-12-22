# Design

## Context

See proposal.md — Why. 当前实现中：

- 主 CLI 由 `src/biuc/cli.cpp` 中的 argparse 子命令分派；已有 `pkg init`、`build`、`run`、`fmt`，没有常驻服务入口。
- 编译器已具备解析、语义检查、import 解析、完整 transform、MLIR 生成和源码位置；解析/语义/注释错误以 `std::runtime_error` 抛出，文本通常为 `file:row:col: reason`。
- `formatSource(filename, source)` 已能对内存中的字符串执行语法校验并返回规范格式文本；格式化失败以异常报告。
- `CompileManager` 通过 `ModuleResolver` 解析依赖，在 worker 线程上的 `compile` 协程中从 `mp.sourceFile` 的磁盘文件创建 `CompileContext`；当前没有内存源码覆盖机制，也没有按单次诊断进行临时目录隔离的既有 LSP 调用点。
- 项目依赖 MLIR/LLVM 20、yaml-cpp、argparse、pcre2、GMP、mimalloc、Catch2，无 JSON/LSP 库。`llvm::json` 虽可用，但不是本次选定的方案。

用户已确认：首版提供 stdio LSP 生命周期、编译诊断、文档格式化和未保存内容支持；引入 `lsp-framework` 2.0.0 作为唯一新增依赖，使用 CMake FetchContent 固定版本；不额外引入 `nlohmann_json` 或复用 LLVM JSON。

## Goals / Non-Goals

**Goals:**

- 新增 `biu ls` 子命令，通过 `lsp-framework` 的 typed `ServerEndpoint` 在标准输入/输出上提供 LSP 服务。
- 将打开的未保存 `.biu` 文档内容同时用于入口及 `import` 依赖编译；不要求保存，不污染工作区。
- 将编译器错误映射为 LSP 诊断，并将现有格式化器暴露为整文档格式化。
- 在不改变语言、运行期和既有 CLI 行为的前提下，保持新的 LSP 路径可测试、可回退。

**Non-Goals:**

- 不实现补全、悬停、跳转/定义、引用、语义高亮、代码操作、重命名或诊断拉取（pull diagnostics）。
- 不支持 LSP 增量文档同步、TCP/WebSocket 传输、多工作区配置、workspace 配置变更、请求取消或后台诊断队列。
- 不实现保存/写盘、代码修复、格式化以外的编辑，不改变既有 `formatSource` 产生文本的规则。
- 不把 LSP 放进运行期或 `biu run`，也不为 language server 产生 ELF/对象/启动文件。
- 不在首版做持久化编译缓存或跨文档依赖图缓存；每次诊断编译使用独立临时目录。
- 不引入 `nlohmann_json`、其他 JSON 库或新的传输库。

## Decisions

### 1. 固定 `lsp-framework` 2.0.0，使用其自带 JSON 与 LSP 类型

在 `CMakeLists.txt` 中通过 `FetchContent` 获取 `leon-bckl/lsp-framework`，固定到 2.0.0（release commit `2f7224dfa99f0afe23220a80dd327d3cfe2944b4`），并关闭不相关的 examples/tests/install 选项。链接其 `lsp` target，供 `biuc_core` 里的 LSP 服务实现使用。

选择它是因为 2.0.0 提供：C++20、CMake >= 3.12、类型安全的生成式 LSP 消息（`lsp::ServerEndpoint` / 消息结构）、内置 JSON 解析/序列化、`Content-Length` 帧处理和 `lsp::io::standardIO()`。其许可证为 MIT；其自带的 LSP 3.18 元模型声明为 CC BY 4.0。**不加入 `nlohmann_json`**：框架自带 JSON 实现，额外 JSON 库会与协议类型系统重复。

替代方案 rejected：

- 仅用 `llvm::json` 并手写 LSP 路由/类型：依赖更少，但需要维护协议类型和 JSON 字段兼容性，用户已选择引入专门 LSP 库。
- 仅引入 `nlohmann_json`、LSP 协议仍手写：JSON 更简单，但仍要维护类型和传输层；用户已选择 `lsp-framework`。
- Vendor `lsp-framework`：可离线，但增加仓库体积和维护；用户已选择 FetchContent 固定 2.0.0。

### 2. `biu ls` 作为独立子命令进入现有 argparse，不改变其他子命令

在现有 CLI 解析器中注册无模块参数的 `ls` 子命令；`runArgs` 分派到新的 LSP server 入口。`ls` 不接收模块/输出路径参数，额外位置参数和未知选项走既有 CLI 参数错误路径。`--help` 仍由 argparse 处理。LSP 协议消息只走 stdin/stdout；诊断日志和启动错误写 stderr，stdout 不做普通文本输出。

服务使用 `lsp::ServerEndpoint(lsp::io::standardIO())`，注册消息处理器后调用消息循环。正常 `shutdown` + `exit` 的 `biu ls` 返回 0；未收到 `shutdown` 的 `exit`、参数错误或不可恢复的 I/O/初始化错误返回非零。生命周期由框架约束，服务层记录是否见过 `shutdown` 以决定退出码。

### 3. 文档状态与未保存内容覆盖

LSP 服务维护一个由规范化绝对文件路径索引的文档表，记录当前文本和版本：

- `didOpen` 插入/替换文本；`didChange` 以 full sync 的最后一项 `text` 整体更新；`didClose` 删除文本并清除诊断。
- URI 到路径使用 `lsp-framework` 的 URI 工具（2.0.0 提供 `Uri::fileUriFromPath` / `fsPath`）；规范化、绝对化后再作为编译覆盖键，避免同一文件的不同 URI 表达产生不同键。
- 只跟踪 `.biu` 文件 URI；其他扩展名的文档不进入编译/诊断路径。
- 所有打开的 `.biu` 文档形成一个不可变/快照式的“内存源码覆盖表”，同时用于入口文档和编译过程触发的 `import` 依赖。未打开的依赖仍从磁盘读取。
- `initialize` 时记录第一个 workspace folder / `rootUri` 作为本进程的 module library root；如果客户端未提供，则使用触发文档所在目录。首版只支持一个根，不处理 `workspace/didChangeWorkspaceFolders`。

编译器侧必须支持内存源码，而不是在 LSP 中临时写源文件：

- 为 `CompileContext` 增加从 `(filename, source_text)` 构造的路径，内部仍创建同一套 Tokenizer/TokenStream，只把 `ifstream` 换成 `istringstream`。
- 给 `CompileManager` 增加可选源码覆盖提供器（例如路径 → 内容快照/回调），`compile` 在创建 `CompileContext` 时优先使用覆盖内容；无覆盖时保持现有磁盘读取。构造后不修改、或使用共享不可变快照，避免 worker 线程与 LSP 消息线程之间的数据竞争。
- 诊断编译每次使用独立临时目录并创建/销毁独立的 `CompileManager`，不建立持久 `.biu_cache`，避免旧编译记录污染未保存内容。诊断不运行入口 init，不生成 ELF。

这样 `didOpen`/`didChange` 的未保存文本能在入口和依赖两层生效（spec 的“文档同步与未保存内容”要求）。

### 4. 诊断管线与位置映射

对每个被跟踪的 `.biu` 文档，在 `didOpen`/`didChange` 后执行一次诊断编译：

1. 用与 build 相同的入口规则把文档路径解析到 `ModulePath`；入口规则从 CLI 的匿名命名空间抽为共享内部辅助模块（CLI 与 LSP 共用），避免两套路径/package 解析。
2. 用当前内存覆盖表和临时 cache 目录创建 `CompileManager`，调用 `clean()` / `emit(entry).wait()`；只做编译校验，不调用 `link` 或 JIT。
3. 成功时向触发文档发布空诊断。失败时捕获异常，保留完整错误文本，并解析 `file:row:col: ` 前缀；若路径属于触发文档，则把 1-based 行列转换为 LSP 0-based UTF-16 position，范围从错误位置覆盖到该行末尾；若错误来自依赖文件或无法解析位置，则发布到触发文档的 `(0,0)`，并在消息中保留原始文件位置。
4. 向触发文档 URI 发布至少一个 Error 诊断；当前编译器一次只产生一条错误，首版即发布这一条。

位置映射单独实现为纯函数并用单测覆盖：行号直接减一；列号需要从编译器基于 Unicode code point 的 1-based 计数换算为该行前缀的 UTF-16 code unit 数。对无效行/列（越界、缺失）使用 `(0,0)`，保证不会发送超出客户端文本范围的 Position。

诊断编译在消息循环线程同步执行，不另起后台任务；这样文档覆盖、临时目录和 `CompileManager` 生命周期都是单线程可推理的。代价是大文件编译会暂时阻塞后续 LSP 消息，首版接受并记入风险。

### 5. 格式化

`textDocument/formatting` 对已打开的 `.biu` 文档使用文档表中的文本调用 `formatSource(filename, text)`：

- 若输出与当前文本相同，返回空 TextEdit 列表；
- 若不同，返回一个覆盖全文（起点 `(0,0)`，终点为当前文本末行末列）的 TextEdit，`newText` 为规范化文本；
- 不写磁盘，不修改文档表；客户端收到 TextEdit 后自行通过 `didChange` 更新。
- 格式化失败（语法错误/异常）作为 LSP 请求错误返回，服务继续运行。

该项目格式化器不读取客户端 `FormattingOptions` 的缩进/换行风格，沿用项目固定规则；首版不新增可配置风格。

### 6. 错误隔离、生命周期与退出

- LSP 请求/通知处理器只把业务错误转换为诊断或请求错误，不把异常异常终止服务；框架负责 JSON-RPC 错误响应和 `Content-Length` 帧错误。
- 服务层避免向 stdout 写日志；自身诊断信息写 stderr。LSP stdout 由框架独占。
- 记录 `shutdown` 状态与是否正常退出；`shutdown` 后 `exit` 返回 0，未先 `shutdown` 的 `exit` 返回非零。CLI 参数错误和无法恢复的 I/O/初始化错误返回非零。
- 每次诊断编译的临时目录用 RAII 清理；成功、编译失败、格式化失败路径都清理。诊断编译失败不得修改任何源文件。

### 7. 依赖与构建接线

- `lsp-framework` 通过 FetchContent 拉取并构建；固定版本 tag 2.0.0（及/或 commit）。首次配置需要网络；这是使用新的外部依赖的既有代价。若要支持离线构建，后续可增加本地源码路径覆盖或预填充 FetchContent 缓存，但不在本次改变中引入。
- `lsp` 链接到 `biuc_core`（LSP 代码属于编译器侧）；`compiler` 和 `unit_test` 通过既有 `biuc_core` 传递获得。若 LSP 测试直接使用框架类型，测试目标也显式链接 `lsp`。
- 记录新增依赖和许可证（MIT；内嵌 LSP 元模型 CC BY 4.0）在现有项目文档/依赖说明中。
- 不新增 `/usr` 系统依赖要求；FetchContent 由 CMake 管理。

## Risks / Trade-offs

- **[首次配置需要联网/供应]** → 固定 release tag/commit 并在文档写明需要网络或预填充 FetchContent 缓存；FetchContent 失败在配置阶段清晰报告。回退仅需移除该依赖和 LSP 源文件。
- **[lsp-framework 2.0 新 API/版本漂移]** → 固定 2.0.0/commit，使用其 2.0 生成的 `ServerEndpoint`，不跟随 master；测试覆盖生命周期、诊断、格式化。
- **[同步编译阻塞消息循环]** → 首版明确接受；LSP 测试和文档说明只做轻量单文档诊断；后续可迁移到异步 handler/排队，但不改变外部协议行为。
- **[未保存覆盖路径/符号链接不一致]** → 统一用 URI → 绝对规范路径作为覆盖键；测试相对/绝对、空格/特殊字符 URI 和已打开依赖的未保存修改。
- **[UTF-16 位置换算错误]** → 位置映射作为独立纯函数，覆盖 ASCII、非 ASCII、行尾、越界位置；无法定位时退回 `(0,0)` 且保留原始错误文本。
- **[诊断指向依赖文件]** → 首版固定发布到触发文档的 `(0,0)` 并保留原文件位置，避免引入跨文档诊断缓存的额外复杂度；这是已文档化的首版限制。
- **[临时目录隔离/清理失败]** → 每次编译独立 RAII 临时目录，成功/失败都清理；测试覆盖成功和失败路径，确保工作区不出现 `.biu_cache`、ELF 和对象文件。
- **[新增 JSON 依赖重复]** → 明确只使用 `lsp-framework` 自带 JSON；不加入 `nlohmann_json`，也不在 LSP 路径复用 LLVM JSON。
- **[生命周期退出码与框架实现差异]** → 服务层显式记录 shutdown 状态并测试正常/异常退出，避免仅依赖框架默认退出行为。

## Migration Plan

本变更是纯增量：新增 `biu ls` 和 `add-ls-command` 规格，不迁移语言/包/运行期数据。引入依赖后先重新配置 CMake（首次需获取 `lsp-framework`）；现有 `biu build`、`run`、`fmt`、`pkg init` 的入口和输出保持不变。回退时移除 `biu ls` 分派、LSP 实现、`CompileManager`/`CompileContext` 的覆盖参数、共享入口辅助模块和 FetchContent 依赖，恢复 CLI 编译器即可；既有功能不依赖这些改动。
