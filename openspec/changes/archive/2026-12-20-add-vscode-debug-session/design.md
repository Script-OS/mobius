# Design

## Context

前序 `add-vscode-language-support` 将提供 `tools/vscode` 扩展与共享的 `biu` 调用层。`biu_lldb.py` 已经是纯 LLDB 插件，CodeLLDB 可以通过 `initCommands` 加载它；CodeLLDB 1.12.1 的启动配置支持 `initCommands`、`sourceLanguages` 和 `expressions`，而 VSCode 的 [DebugConfigurationProvider](https://code.visualstudio.com/api/references/vscode-api#debug.registerDebugConfigurationProvider) 允许同一调试类型注册多个 provider。[CodeLLDB MANUAL](https://github.com/vadimcn/codelldb/blob/master/MANUAL.md) 说明了这些配置项与 Python 脚本环境。

本 change 的目标是把“手工写 launch.json + 找插件路径”变成 Mobius 调试配置的自动接线。调试 UI 留给后续 `add-vscode-debug-ui`。

## Goals / Non-Goals

**Goals:**

- 让 `sourceLanguages` 包含 `mobius` 的 CodeLLDB 配置自动加载随扩展分发的 `biu_lldb.py`，同时不破坏用户自定义命令和其他 CodeLLDB 配置。
- 提供 `Mobius: Debug Current File`：一次完成保存、`-g` 构建、CodeLLDB 可用性检查和调试启动。
- 调试构建与普通构建输出隔离；语言支持在没有 CodeLLDB 时仍可独立使用。

**Non-Goals:**

- 不实现自定义变量/作用域/值树面板（后续 `add-vscode-debug-ui`）。
- 不实现自定义 DAP 适配器、原生 CodeLLDB Variables/Scopes 注入、Watch/Evaluate 表达式求值、JIT 调试或 attach/remote 调试。
- 不修改 `biu_lldb.py` 的调试 ABI，也不要求用户工作区中存在 `tools/lldb`。

## Decisions

### 1. 复用 CodeLLDB，不新增调试类型

继续使用 CodeLLDB 的 `type: "lldb"`，不实现一个 `mobius` 调试类型或自定义 DAP。扩展为 `lldb` 类型注册 `DebugConfigurationProvider`，只在 `sourceLanguages` 包含 `mobius` 时追加插件初始化；VSCode 允许同一类型有多个 provider，因此 CodeLLDB 自己的配置解析仍可继续工作。

`resolveDebugConfiguration` 负责：

- 保留 `program`、`cwd`、`args`、`initCommands`、`postRunCommands`、`sourceLanguages` 等用户设置；
- 在 `initCommands` 末尾追加 `command script import "<绝对路径>"`，并检测已有 `biu_lldb` 导入以避免重复；
- 若配置未显式给出 `expressions`，设置为 `python`；显式值不被覆盖；
- 非 `mobius` 配置原样返回。

扩展在 `onDebugResolve:lldb` 和调试命令的激活事件下激活，确保 provider 在配置解析前注册。

### 2. 插件资源随扩展分发

构建 `tools/vscode` 时将 `tools/lldb/biu_lldb.py` 复制到扩展资源目录（例如 `resources/lldb/`），随 VSIX 分发；运行时从 `context.asAbsolutePath` 解析绝对路径。`mobius.lldb.pluginPath` 设置用于开发或高级用户覆盖。路径写入 LLDB 命令时必须按 LLDB 命令语法引用，避免空格和引号破坏命令。

不在运行时要求工作区存在 `tools/lldb`，因为用户安装的 VSIX 可能位于任意目录；源文件只作为构建输入，不作为运行依赖。

### 3. 调试构建与启动命令

`Mobius: Debug Current File` 复用前序 change 的 `biu` 调用层，但增加调试模式：保存当前 `.biu` 文件，`cwd` 取工作区根（无工作区时取文件目录），执行 `biu build <file> -g -o <debug-output>`。输出位于扩展存储目录（优先 `context.storageUri`，无工作区时回退 `globalStorageUri`），以源文件路径的稳定哈希分目录，避免和普通构建输出冲突。

先检查当前文档、保存结果和 CodeLLDB 可用性；构建成功后通过 `vscode.debug.startDebugging` 启动 `type: "lldb"` 的 launch 配置。生成的配置至少包含 `program`、`cwd`、`sourceLanguages: ["mobius"]`、`expressions: "python"`，其余由 provider 补全。任一步失败立即报告并停止，不保留部分启动状态。

调试构建输出放在扩展存储而不是工作区，是因为 `biu build` 的默认输出规则属于 CLI 行为，且调试构建不应覆盖用户的普通可执行文件；明确 `-o` 也避免解析本地化输出文本。

### 4. CodeLLDB 可选依赖

扩展不在 `extensionDependencies` 中硬性要求 CodeLLDB。命令启动前通过扩展 API 检测 `vadimcn.vscode-lldb`；缺失时提示安装/启用，不尝试直接调用不存在的调试类型。`onDebugResolve:lldb` 激活事件不影响语言支持；没有 CodeLLDB 的用户仍能使用前序 change 的语言、LSP 和构建/运行功能。

### 5. 测试与验证

- Node 单元测试覆盖配置识别、插件注入幂等性、用户命令保留、显式 `expressions` 保留、路径引用、调试构建参数、缺失 CodeLLDB 的错误分支和输出路径构造。
- 构建产物检查确认 `biu_lldb.py` 已进入 VSIX 的 `resources/lldb/`，且路径解析指向包内副本。
- VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证：一键调试停在 `.biu` 断点；`biu frames` / `biu vars` 与 Python 服务可用；非 Mobius 的 `lldb` 配置不加载插件；编译失败不启动；插件路径无效给出错误。

## Risks / Trade-offs

- **激活时序与 provider 顺序**：如果 `onDebugResolve:lldb` 未能保证 provider 已注册，自动注入会失效 → 将激活事件与调试命令激活一起验证；必要时再增加更宽的 `onDebug` 激活并在文档记录。
- **`sourceLanguages` 作为 Mobius 标记**：CodeLLDB 未来版本可能改变未知语言名的处理 → 以当前 1.12.1 验证，并保持 provider 检测逻辑独立，必要时可改为专用标记字段，但不影响用户配置格式。
- **LLDB 命令引用**：带空格/引号/反斜杠的插件路径可能破坏 `command script import` → 实现专用转义并用含空格路径单测。
- **调试构建目录与平台**：不同平台的可执行后缀和存储路径不同 → 使用 Node `process.platform` 和扩展 storage API，输出路径由单测覆盖。
- **额外扩展体积**：随包携带 Python 插件副本 → 资源很小且避免用户定位路径；若插件以后变大，可考虑构建期压缩或明确外部设置。
- **可选依赖的 UX**：未安装 CodeLLDB 时调试命令不可用 → 语言功能不受影响，错误信息直接给出安装/启用路径。

## Migration Plan

1. 在 `tools/vscode` 中加入插件资源复制步骤、路径解析与 `mobius.lldb.pluginPath` 设置。
2. 注册 `lldb` 调试配置 provider，完成 Mobius 配置识别、插件注入和错误处理。
3. 实现 `Mobius: Debug Current File`，复用前序共享构建层，接入扩展 storage 输出。
4. 运行单元测试、VSIX 资源检查和 VSCode/CodeLLDB 手工验证，并更新调试文档。
5. 后续 `add-vscode-debug-ui` 在本 provider 的插件初始化之后追加 CodeLLDB webview 脚本；本 change 的回滚只需移除 provider、命令和插件资源，不影响语言支持。
