# Design

## Context

仓库已经实现 `biu ls`（LSP：全文同步、诊断、格式化、full semantic tokens）、`biu build`、`biu run` 和 `biu fmt`，并有独立的 `tools/lldb` 工具目录；但仓库没有任何 VSCode 扩展源码或 Node 构建脚本。语言完整名称是 **Mobius**，源码文件扩展名是 `.biu`，CLI 产物的程序名仍是 `biu`。

本 change 建立后续 `add-vscode-debug-session` 和 `add-vscode-debug-ui` 会继续扩展的扩展包骨架，但语言支持本身不依赖 CodeLLDB。

## Goals / Non-Goals

**Goals:**

- 在 `tools/vscode` 交付一个可安装、可开发调试的 Mobius VSCode 扩展，复用既有 `biu ls` 与 `biu build/run`，不重复实现编译、诊断或格式化。
- 让 `.biu` 在没有编译器运行的情况下仍有可用的本地语法高亮与语言配置；有 `biu` 时获得 LSP 诊断、格式化和 semantic tokens。
- 给后续调试 change 留下稳定的扩展骨架、共享的编译器调用模块和资源目录约定。

**Non-Goals:**

- 不实现调试启动、CodeLLDB 插件加载、调试面板或 DAP 适配（分别属于后续两个 change）。
- 不增加 LSP 服务端能力（补全、悬停、跳转、代码操作、range semantic tokens 等）。
- 不实现 Mobius 表达式求值、原生 `frame variable`、JIT 调试或 Marketplace 发布流程。
- 不修改编译器、运行时或 LSP 协议。

## Decisions

### 1. 扩展代码与身份

扩展放在 `tools/vscode/`，使用 TypeScript + npm，提交 `package-lock.json`。`package.json` 使用 `mobius-language` 作为包名、`Mobius` 作为 `displayName` 和语言显示名，`publisher` 先使用占位值， Marketplace 发布标识在真正发布前确定。`engines.vscode` 取一个明确的兼容下限，当前验证环境为 VSCode 1.143.1。

扩展入口按 `src/extension.ts` 组织，使用 `esbuild` 打包成一个扩展主文件；`vscode-languageclient` 作为运行依赖打包。编辑行为与语言服务分别放在可测试的模块中，纯逻辑（路径解析、参数构造、设置读取）不直接依赖 VSCode API。

### 2. 语言贡献

`contributes.languages` 声明 `id: "mobius"`、`aliases: ["Mobius"]`、`extensions: [".biu"]`。本地贡献包含：

- TextMate grammar：`#` 行注释、单/双引号字符串与转义、带 `_` 的整数/浮点、完整语句与表达式关键字、内建类型/值、装饰器 `@`、运算符和标点、`def`/`class` 名称等；
- language configuration：行注释 `#`、括号与自动闭合、围绕括号、冒号块缩进规则（`:` 结尾增加缩进，`elif`/`else`/`except`/`finally` 退格）和基于缩进的折叠。

选择 TextMate 而非只依赖语义 token：语义 token 需要语言服务器成功编译后才有结果，且不能覆盖注释、字符串、缩进编辑行为；本地语法必须在没有 `biu` 时也工作。关键字、运算符与 token 规则以 `docs/grammar/tokenizer.md`、`docs/grammar/exp.md` 和根 `docs/grammar/*.md` 为 oracle，避免凭记忆添加不存在的词法类别。

### 3. LSP 客户端

使用 `vscode-languageclient` 启动 `biu ls` 的 stdio 进程，文档选择器绑定文件方案与语言 ID `mobius`。客户端不自行实现诊断、格式化或 semantic tokens，而是让服务器能力驱动 VSCode 集成；`biu ls` 已有的 full text sync、诊断、格式化和 full semantic tokens 是唯一行为来源。

设置 `mobius.compilerPath` 默认 `biu`：绝对路径直接使用，带路径分隔符的相对值按工作区目录解析，否则作为 PATH 命令启动。语言服务器输出进入独立 Output Channel；启动失败、路径缺失和异常退出以错误消息或状态提示暴露，并在修正设置后按新路径重启。扩展提供显式“重启语言服务器”命令。

首版按单个工作区根工作，与 `biu ls` 当前“首版只支持一个根”的约束一致；多根工作区不作为本 change 的支持承诺。

### 4. 构建/运行命令

共享一个轻量 `biu` 调用层。构建命令用 `child_process.spawn` 直接调用 `biu build <file>`（不经过 shell），把 stdout/stderr 写入 Output Channel，便于以后调试 change 复用“构建并等待结果”的能力。运行命令需要程序 I/O，因此创建 VSCode 集成终端并执行 `biu run <file>`，参数按平台安全引用。

两条命令都先保存当前文档，工作目录取当前工作区根（没有工作区时取文件目录）。非 `.biu` 当前文档、保存失败、编译器不存在、构建失败均返回可操作错误，不能误报成功。构建命令不解析 CLI 输出中的路径格式，避免把中文提示当稳定 ABI；调试构建的明确输出路径由后续 change 决定。

### 5. 测试与验证

纯逻辑（编译器路径解析、参数构造、当前文件/工作目录推导、配置读取）使用 Node 测试运行器，测试不加载真实 VSCode API。扩展构建使用 `npm run build`，并验证 `vsce package` 能生成包含 grammar、language configuration 与入口文件的 VSIX。

端到端验证在 VSCode 1.143.1 中手工执行：打开 `.biu` 文件确认语言 ID 与语法高亮；使用仓库 `build/biu` 验证未保存文档诊断、格式化、semantic tokens；验证构建/运行命令；改变 `mobius.compilerPath` 后重启并确认错误/恢复路径。该环境已有 Node 与 VSCode，暂不引入依赖下载的自动 VSCode 扩展宿主测试。

## Risks / Trade-offs

- **语法规则与编译器词法漂移** → grammar 以对应 grammar/tokenizer 文档为 oracle，扩展测试固定代表关键字与运算符样例；后续新增语言关键字时同步更新 grammar。
- **LSP 服务器只支持单根** → 扩展首版只承诺单根；文档明确限制，多根支持留待后续或服务端能力扩展。
- **`biu` 不在 PATH** → 提供设置、错误消息与重启命令；语言识别与语法高亮仍可用。
- **LSP 能力边界**：服务器不提供补全/悬停/跳转/rangedelta semantic tokens → 扩展不承诺这些功能，README 明确哪些是编译器现有能力、哪些尚未实现。
- **输出/路径约定与 CLI 耦合** → 构建和运行直接复用 CLI，不在扩展里复制路径解析规则；调试构建若需固定可执行文件路径，在后续 change 用显式 `-o` 约定。
- **Node/npm 成为新的工具链依赖** → 锁定 npm 依赖并提交 lockfile；语言支持运行时只需要已构建的 VSIX 和 `biu`，不需要 npm。

## Migration Plan

1. 在 `tools/vscode` 初始化扩展与依赖锁文件，先落地 identity/grammar/language configuration。
2. 接入 `biu ls` 客户端与编译器路径设置，再接入构建/运行命令。
3. 完成纯逻辑测试、`npm run build`/打包和 VSCode 1.143.1 手工冒烟测试。
4. 后续 `add-vscode-debug-session` 在同一个扩展内增加 CodeLLDB 调试入口；`add-vscode-debug-ui` 再增加调试面板。回滚语言支持只需移除 `tools/vscode` 并恢复相关文档，不迁移编译器或运行时数据。
