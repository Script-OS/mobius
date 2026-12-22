# Design

## Context

See `proposal.md` - Why, and `specs/vscode-debug-configuration/spec.md` for the required behavior.

- 当前 `tools/vscode/src/debugProvider.ts` 只实现 `resolveDebugConfiguration`，负责 Mobius 配置的 LLDB 插件、桥接脚本和 `expressions` 注入；`Mobius: Debug Current File` 在 `tools/vscode/src/commands.ts` 中保存当前文件、构建到扩展 storage 并直接启动 CodeLLDB。
- `lldb` 调试类型由 CodeLLDB 拥有。CodeLLDB 的 package.json 同时贡献 `configurationAttributes`（`launch` 为 `additionalProperties: false`）、`configurationSnippets`，并注册 initial/dynamic 配置 provider。VSCode 会把同一类型的 initial provider 结果合并；dynamic provider 按类型只取首个。直接新增另一个 `lldb` debugger 贡献或 dynamic provider 可能覆盖或干扰 CodeLLDB 的配置与 snippet。
- VSCode 的解析顺序是：先调用所有 provider 的 `resolveDebugConfiguration`，随后替换 `${...}` 变量，再调用 `resolveDebugConfigurationWithSubstitutedVariables`。CodeLLDB 的 provider 在这些阶段不校验 `program` 是否是可执行文件，只在后续 adapter 启动时使用它；因此扩展可以在变量替换后完成构建并替换 `program`。
- CodeLLDB schema 不允许自定义配置字段。模板必须使用 `type`、`request`、`name`、`program`、`cwd`、`sourceLanguages` 等已有字段，才能不在 `launch.json` 中产生 schema 警告。
- `biu build <module> -g -o <file>` 支持 `.biu` 文件或目录 module；目录入口必须有同名 `.biu` 实现，只有 `package.yaml` 的包根不能作为编译入口。
- 扩展当前由 `onLanguage:mobius`、`onDebugResolve:lldb`、命令和视图激活事件触发。初始调试配置 provider 需要新增 `onDebugInitialConfigurations`；JSON 补全 provider 只在扩展已激活时注册。

## Goals / Non-Goals

**Goals:**

- 通过 VSCode 初始调试配置流程和 `launch.json` JSON 补全提供 File/Package 两套 Mobius 模板。
- 模板的 `program` 表示 `.biu` 文件或目录 module 入口时，在 CodeLLDB 启动前自动完成 `-g` 调试构建并替换为构建产物。
- 保持 CodeLLDB 对 `lldb` 类型的所有权、现有 `Mobius: Debug Current File`、手动可执行文件配置和 Sidebar 语言视图行为；不影响非 Mobius 配置。
- 复用现有构建、编译器和扩展 storage 规则，不把调试产物写入用户工作区。

**Non-Goals:**

- 不新增自定义调试类型、DAP 适配器、用户可见的“创建 launch.json”命令或 CodeLLDB `debuggers` 贡献。
- 不修改 CodeLLDB 的 Add Configuration snippets/dynamic provider，也不替换 CodeLLDB 自带初始配置。
- 不实现 package 入口自动搜索、package 全量自动保存、attach/remote、参数专用模板、Mobius 表达式求值或原生 Variables/Scopes/Watch 注入。
- 不修改编译器、运行时、`biu` CLI 或 LLDB 插件/桥接服务。

## Decisions

### 1. 初始配置 + JSON 补全，不新增 debugger 贡献

在当前 `MobiusDebugConfigurationProvider` 上实现 `provideDebugConfigurations`，注册为 `lldb` 的默认（initial）provider，并增加 `onDebugInitialConfigurations` 激活事件。创建初始 `launch.json` 时，provider 用快速选择提供 `Mobius: Debug File` / `Mobius: Debug Package`；只返回用户选中的模板配置。

另注册 `json`/`jsonc` 的 completion provider，仅在 `launch.json` 的 `configurations` 数组内提供 Mobius 补全项；选中后调用一个内部命令，展示同一 File/Package 选择器并把选中模板插入当前文档。该内部命令不加入 package.json 的 commands 菜单，用户界面入口是 JSON 补全，不增加命令面板入口。

不新增 `contributes.debuggers`、dynamic provider 或独立的 Mobius 调试类型：`lldb` 的 snippet/dynamic provider 已属于 CodeLLDB，第二个 dynamic provider 不会被 VSCode 用于该类型，重复 debugger 贡献还有覆盖 CodeLLDB 配置 schema/snippet 的风险。

**已知限制：** VSCode 会合并所有 `lldb` initial provider 的结果，因此初始创建流程仍可能同时包含 CodeLLDB 自己的 generic Launch 配置；扩展不会删除或修改它，用户可自行移除。这一限制写入文档，不尝试通过覆盖 CodeLLDB provider 规避。

### 2. 标准 `lldb` 字段，`program` 同时承载 Mobius 构建入口

模板使用现有 CodeLLDB schema 允许的字段，不增加 `mobius.*` 自定义属性：

- File：`name: "Mobius: Debug File"`、`type: "lldb"`、`request: "launch"`、`program: "${file}"`、`cwd: "${workspaceFolder}"`、`sourceLanguages: ["mobius"]`。
- Package：同名规则，`program` 为 `${workspaceFolder}`。
- 模板不写 `initCommands`/`expressions`；现有的 `resolveDebugConfiguration` 仍会在启动时注入 LLDB 插件和桥接脚本，并默认 Python 表达式求值。

`program` 在 Mobius 配置中首先作为构建入口解释：变量替换后如果是 `.biu` 文件或目录，provider 构建并替换为可执行文件；如果是指向已有可执行文件的普通文件，保持原样交给 CodeLLDB。这样既不需要自定义字段，也保留了现有手动可执行文件配置的语义。

考虑过自定义 `mobius.entry` 字段，但会被 CodeLLDB 的 `additionalProperties: false` schema 拒绝并产生警告；考虑过 `preLaunchTask`，但它需要额外的任务 provider，且难以复用现有按入口哈希的扩展 storage 输出路径，也会把构建暴露为用户任务而非模板启动的一部分。

### 3. 在变量替换后构建，复用现有构建管线

在 provider 的 `resolveDebugConfiguration` 中保持现有插件/桥接注入。新增 `resolveDebugConfigurationWithSubstitutedVariables`，在变量替换后识别 Mobius 配置的构建入口，调用抽出的共享调试构建 helper，成功后把 `program` 设为构建产物。

共享 helper 从 `Mobius: Debug Current File` 的现有逻辑提取：解析编译器和 `cwd`、保存入口 `.biu` 文档（如果已打开）、用 `biu build <entry> -g -o <storage debug path>` 构建、将输出写入 `Mobius` 输出通道。构建输出继续位于扩展 `storageUri`/`globalStorageUri` 下，不写入工作区。

File 入口的 `.biu` 文档在构建前保存；目录入口的入口文档指 `<dir>/<dir>.biu`（存在时），若已打开也保存。其他打开但未保存的 `.biu` 模块不会被强制保存，遵守 VSCode 保存设置和用户当前磁盘内容。

CodeLLDB provider 的当前实现不依赖 `program` 校验；如果未来 CodeLLDB 版本在该阶段拒绝入口路径，扩展仍可改用其他配置阶段，但本次按 VSCode 1.143.1 + CodeLLDB 1.12.1 验证。

### 4. 仅在 Mobius 工作区提供模板

初始配置 provider 和补全 provider 都先确认目标 workspace folder 含 `.biu` 源文件或 `package.yaml`。检测使用 `workspace.findFiles`（限制 1 个结果）和缓存，且以 provider 收到的 folder / `launch.json` 所在 folder 为准。非 Mobius 工作区不返回模板、不提供补全，也不修改 CodeLLDB 的配置。

不新增 `workspaceContains:**/*.biu` 激活：这会为了 `launch.json` 补全而在打开任意 Mobius 工作区时主动激活语言服务器。JSON 补全在扩展已激活时可用（例如打开 `.biu`、执行调试命令或创建初始配置）；初始配置流程由新增的 `onDebugInitialConfigurations` 激活事件覆盖。

### 5. JSONC 插入使用 `jsonc-parser`

JSON 补全的插入逻辑使用 `jsonc-parser` 的 tree/modify/applyEdits 能力定位 `configurations` 数组并计算带逗号和缩进的插入内容，保留注释和已有配置。该库已在依赖树中（作为传递依赖），但会声明为直接依赖并由 esbuild 打包，避免把传递依赖当作运行期契约。实现中 esbuild 需使用 `mainFields: ['module', 'main']` 从 `jsonc-parser` 的 ESM 入口打包；其 UMD 入口在 esbuild 下会保留运行期 `require('./impl/…')`，导致扩展激活失败。

补全 provider 只对 `launch.json` 且光标位于 `configurations` 数组内提供 Mobius 项；补全命令捕获文档 URI 和位置，在用户选择模板后再次校验文档仍可编辑，再应用 `WorkspaceEdit`。取消选择不产生编辑。采用命令式插入而不是直接 `insertText`：数组为空、已有尾逗号、注释和光标位于数组首/尾时的 JSONC 编辑需要统一处理，否则容易生成非法 JSON。

### 6. 保留并共享现有行为

`Mobius: Debug Current File` 继续作为独立入口，并与 provider 共用构建 helper；它传入的 `program` 已是构建产物，不会在 provider 的构建识别阶段被再次构建。非 Mobius（`sourceLanguages` 不含 `mobius`）配置不进入模板检测和构建逻辑。LLDB 插件、桥接脚本、侧栏语言视图和 CodeLLDB 原生面板的代码不因本 change 改变。

## Risks / Trade-offs

- **[CodeLLDB 共享 `lldb` 类型与 provider 顺序]** → 已验证当前 CodeLLDB provider 不校验 `program`；在 VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证模板启动，确认 `program` 在 adapter 启动前被替换。未来 CodeLLDB 行为变化需要重新评估。
- **[初始配置与 CodeLLDB 自带 Launch 并存]** → 不修改 CodeLLDB 的 provider；在 README 说明可删除多余 generic 配置，避免用户误以为模板替换了 CodeLLDB。
- **[`program` 在模板中表示入口而非可执行文件]** → 文档清楚说明 File/Package 模板语义；手动可执行文件配置不受影响；无效入口给出明确错误。
- **[File 模板使用非 `.biu` 当前文件]** → 此时不会被识别为 Mobius 构建入口，CodeLLDB 会报告普通启动错误；文档要求打开目标 `.biu` 或编辑 `program`。不通过名称推断来猜测用户意图。
- **[`onDebugInitialConfigurations` 扩大扩展激活范围]** → provider 在非 Mobius 工作区返回空数组，模板不会出现；扩展在其它调试入口已有激活行为。若语言服务器提前启动造成问题，后续可把 provider 拆到更窄的激活路径。
- **[JSONC 插入在用户操作期间文档被修改]** → 捕获 URI/位置并在应用前校验；失败时提示而不写入非法文档。使用 `jsonc-parser` 降低空格、注释和末尾逗号处理的错误风险。
- **[目录模板只支持工作区根目录目录 module]** → 入口要求 `<workspaceFolder>/<workspaceFolderName>.biu`；不自动搜索 package 内的入口。不满足时在启动前报错并提示编辑 `program`。
- **[package 其他模块未自动保存]** → 只保证入口 `.biu` 文档保存；其他文件遵循 VSCode 保存设置。文档提示构建读取磁盘内容。

## Migration Plan

本 change 为增量功能，无数据或配置迁移。现有手动 `launch.json` 配置、`Mobius: Debug Current File`、语言视图和非 Mobius 调试流程保持原行为。唯一需要用户注意的行为是新模板的 `program` 入口语义；回滚时移除 provider 的 initial/substituted 方法、JSON 补全与模板模块、`onDebugInitialConfigurations` 激活事件以及新增的 JSONC 依赖即可，不影响现有配置。
