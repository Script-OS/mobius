# Design

## Context

See `proposal.md` - Why, and `specs/vscode-debug-configuration/spec.md` for required behavior.

- `add-vscode-launch-templates` 已在 `lldb` provider 上实现 `provideDebugConfigurations`，使初始 `launch.json` 创建流程返回 File/Package 模板；同时提供 `launch.json` JSON 补全、内部插入命令和模板启动前调试构建。
- VSCode 在创建初始 `launch.json` 时会合并同一调试类型的所有 initial provider 结果。CodeLLDB 对 `lldb` 始终返回自己的 `Launch`，我们的 provider 又返回选中的 Mobius 配置；因此在选择 CodeLLDB 时会出现强制 Mobius 选择，选中模板后会同时写入两个启动配置。取消选择最多只能避免追加，无法避免额外的选择步骤；VSCode API 没有提供排除 CodeLLDB initial 配置的方式。
- Add Configuration 按钮不是另一个配置来源：在 VSCode 1.143.1 中，它执行内置 `debug.addConfiguration` 命令，进入 debug editor contribution，在 `configurations` 数组中插入空行后调用 `editor.action.triggerSuggest`，因此其 suggestion 列表会同时包含 JSON schema 的调试器 snippets 和扩展注册的自定义 completion provider。当前 `package.json` 没有为 `debug.addConfiguration` 增加激活事件，扩展未激活时只打开 `launch.json` 的 suggestion 中不会出现 `Mobius`。
- 当前 `tools/vscode/src/extension.ts` 在 `activate()` 末尾无条件调用语言服务器 `lifecycle.start()`。若为了 Add Configuration 再增加激活事件，仅编辑 `launch.json` 也会启动 `biu ls`；这与 `add-vscode-launch-templates` 中“不要为了 `launch.json` 补全主动启动语言服务器”的方向冲突。
- CodeLLDB 拥有 `lldb` debugger 类型。VSCode 按类型合并 debugger contribution：后加入的非内置扩展贡献只补充缺失属性，已有 `configurationSnippets` 数组不会可靠地追加；若本扩展先加载，还可能影响 CodeLLDB 自身 snippet 的加载。直接给 `lldb` 增加第二个 debugger contribution 不是可行的 snippet 注入方式。独立的 snippet-only debugger 类型虽然可静态显示两个模板，但会新增调试类型、使 snippets 在所有工作区可见，并可能和现有 `Mobius` 补全入口重复，因此本 change 不采用。

## Goals / Non-Goals

**Goals:**

- 移除会与 CodeLLDB 初始配置合并的 Mobius initial 配置入口，使新建 `launch.json` 选择 CodeLLDB 时保持 CodeLLDB 原流程，只生成它自己的启动配置。
- 让 Add Configuration 按钮在扩展尚未因 `.biu` 文档激活时，也能在 suggestion 列表中提供现有 `Mobius` 补全入口，并复用 File/Package 选择与 JSONC 插入。
- 把 Add Configuration 带来的激活限制在“注册轻量补全能力”，不让它单独启动 Mobius 语言服务器。
- 保持 `add-vscode-launch-templates` 的模板定义、自动调试构建、JSON 补全、手动配置、CodeLLDB snippet 和既有语言服务器行为。

**Non-Goals:**

- 不保留可选的 Mobius initial 配置环境；不增加新的调试类型或 debugger contribution 来隔离 initial 配置。
- 不把 `Mobius: Debug File` / `Mobius: Debug Package` 变成 Add Configuration suggestion 中的两个顶层静态条目；本 change 仍通过现有 `Mobius` 入口进入 File/Package 选择器。
- 不新增 `contributes.debuggers`、CodeLLDB `configurationSnippets`、DAP、用户可见命令或 `launch.json` 专用 snippet 文件。
- 不增加 `onLanguage:jsonc` 或 `workspaceContains:**/*.biu` 激活；普通 Ctrl+Space 补全仍遵循现有激活前提，本 change 只覆盖显式 Add Configuration 命令路径。
- 不修改模板形状、自动调试构建、JSONC 插入、语言服务器功能或 CodeLLDB 自带 generic Launch 的行为。

## Decisions

### 1. 移除 Mobius 的 `lldb` initial 配置入口

删除 `MobiusDebugConfigurationProvider.provideDebugConfigurations`，并移除 `onDebugInitialConfigurations` 激活事件。创建初始 `launch.json` 时不再由本扩展激活或提供 File/Package 选择；VSCode 只会得到 CodeLLDB 的 `Launch`。File/Package 模板继续通过 JSON 补全和 Add Configuration 插入。

选择该方案而不是其他方式：

- 保留 picker 并增加“使用 CodeLLDB 默认配置”选项不能解决选中 Mobius 模板时的双配置问题：CodeLLDB 的 initial provider 仍会返回 `Launch`。
- 通过文件后处理删除 CodeLLDB 的 `Launch` 会侵入 CodeLLDB 的配置生成流程，并在用户编辑过程中产生竞态，不能采用。
- 新增独立 Mobius debugger 环境可以避免 CodeLLDB 环境触发 Mobius picker，但需要新增调试类型/contribution 并改变环境选择器；这超出当前“不新增调试类型、不干扰 CodeLLDB”的约束，且不符合用户选择的方向。

这是对 `add-vscode-launch-templates` 中“创建初始调试配置时提供 File/Package 选择”需求的移除；OpenSpec 的 MODIFIED requirement 不允许省略现有 scenario，因此本 change 以 REMOVED + ADDED requirement 替换旧发现需求，而不是局部修改。

### 2. 使用 `onCommand:debug.addConfiguration` 作为窄激活入口

在 `tools/vscode/package.json` 的 `activationEvents` 增加 `onCommand:debug.addConfiguration`。VSCode 命令服务在执行该已注册的内置命令前会等待对应 `onCommand:` 激活事件完成；扩展激活时注册现有 Mobius completion provider，随后命令触发的 suggestions 才能包含 `Mobius`。

选择该事件而不是其他方式：

- `onLanguage:jsonc` 会在打开任意 JSONC 文件时激活扩展，范围过宽，也与之前不为 `launch.json` 补全提前激活扩展的取舍冲突。
- `workspaceContains:**/*.biu` 会在打开任意 Mobius 工作区时激活，仍可能启动语言服务器。
- 向现有 `lldb` 类型再贡献 `configurationSnippets` 会受到 VSCode debugger contribution 合并规则限制，且可能丢失 CodeLLDB 的 snippets；新增只用于 snippet 的 debugger 类型又违反现有“不新增调试类型”的约束。
- 通过 JSON schema/validation 注入静态 snippet 不属于当前调试器补全路径，且与 VSCode 内置调试 schema 的覆盖/合并行为不稳定；本 change 不依赖该路径。

Add Configuration 仍会插入空行并触发普通 suggestion，所以不新增任何命令或菜单项。它被触发的效果和普通 JSON 补全共用同一 provider，避免第二套模板插入逻辑。

### 3. 复用现有 `Mobius` 补全项和 File/Package 选择器

Add Configuration suggestion 中只使用现有 `Mobius` completion item；选择后继续调用 `pickMobiusLaunchTemplate()`，再通过现有 `launchConfigurationInsertion()` 和内部命令应用 `WorkspaceEdit`。本 change 不把两个模板拆成两个顶层 completion item，也不新增静态 snippet 条目：这样可以保持与普通 JSON 补全共享的交互和取消语义，并避免修改已有 `launch.json` 插入行为。

在非 Mobius 工作区中，现有 `MobiusWorkspaceAvailability` 仍会使 completion provider 返回空；Add Configuration 的激活不会产生 Mobius 入口，也不会修改 CodeLLDB 的配置建议。

### 4. 把语言服务器启动改为按需

`extension.ts` 不再在每次激活时无条件调用 `lifecycle.start()`。激活结束时检查 `vscode.workspace.textDocuments` 是否包含 Mobius 文档（复用现有 `isMobiusDocument` 判定）：

- 若已有 `.biu` 文档，启动语言服务器；
- 若没有，注册 `vscode.workspace.onDidOpenTextDocument`，首个 Mobius 文档打开时启动；
- `Mobius: Restart Language Server` 继续调用 `lifecycle.restart()`，即使还没有 `.biu` 文档也可显式启动；
- `LanguageClientLifecycle.start()` 的幂等行为保留，避免多个打开事件重复创建客户端。

`onLanguage:mobius` 激活事件仍保留：用户直接打开 `.biu` 时它负责激活扩展，而激活结束时的文档检查会立即启动语言服务器。`onView:...`、`onDebugResolve:lldb` 和等待中的 Add Configuration 激活在只编辑配置时不再启动语言服务器；`onDebugInitialConfigurations` 会随 initial provider 一起移除。

### 5. 验证与发布路径

自动化验证集中在 manifest 激活事件、initial provider 移除和不新增 debugger/snippet 贡献；completion 插入、工作区可用性等既有纯逻辑测试继续复用。手工验证必须覆盖：从仅打开 `launch.json` 的冷启动执行 Add Configuration，确认 `Mobius` 出现且语言服务器未启动；新建 `launch.json` 选择 CodeLLDB 确认没有 Mobius 选择器和第二个启动配置；随后打开 `.biu`，确认语言服务器启动；确认 CodeLLDB snippets/generic Launch、非 Mobius 工作区、JSON 补全和模板启动构建保持原行为。最后用重新打包的 VSIX 在独立扩展目录重复流程。

## Risks / Trade-offs

- **[移除 initial 配置入口会减少发现路径]** → 初始 `launch.json` 创建不再出现 Mobius 选择；用户需要通过 Add Configuration 按钮或 JSON 补全添加模板。文档和初始创建后的引导说明必须清楚，且手工验证要覆盖这两个入口。
- **[依赖内置命令 ID]** → `debug.addConfiguration` 不是公开扩展 API；若未来 VSCode 改动该命令或 Add Configuration 实现，激活事件可能失效。目标版本固定为 VSCode 1.143.1，并在发布前验证；若失效，需要重新评估更宽的激活策略，而不是静默退化。
- **[Add Configuration 激活仍发生在非 Mobius 工作区]** → `onCommand` 不能带工作区条件。扩展会做轻量激活，但 completion provider 通过工作区检测返回空，语言服务器也因按需启动策略不启动；需在手工验证中确认没有额外 `biu ls`。
- **[按需启动改变非语言激活路径的时序]** → 仅因调试视图、调试配置解析或 Add Configuration 激活时，在打开首个 `.biu` 前不会有语言服务器诊断/语义高亮。（这是预期行为，但需要验证调试启动不依赖语言服务器是否已启动。）
- **[打开事件遗漏]** → 需要同时覆盖激活时已经打开的 `.biu` 文档和激活后新打开的文档；实现时复用 `isMobiusDocument`，并验证工作区恢复、手动打开文件和显式重启三种路径。
- **[Add Configuration suggestion 中的入口形态]** → 本 change 保持一个 `Mobius` 入口加 File/Package 选择器，而不是两个直接顶层项；文档必须清楚描述，避免用户误以为新增了两个 CodeLLDB/调试器 snippet。
- **[Requirement 替换而非局部修改]** → OpenSpec 不允许 MODIFIED 块删除已有 scenario，本 change 用 REMOVED + ADDED requirement 替换旧发现需求；评审时需确认 JSON 补全、取消、非 Mobius 工作区等保留场景都包含在新 requirement 中，避免归档后遗漏。

## Migration Plan

本 change 无数据或用户配置迁移。实施时移除 `provideDebugConfigurations` 和 `onDebugInitialConfigurations`，增加 `onCommand:debug.addConfiguration`，按需启动语言服务器，并更新 spec/文档/测试；回滚时恢复 initial provider/激活事件、移除 Add Configuration 激活事件并恢复无条件语言服务器启动逻辑。现有手动配置、模板配置、已插入的 Mobius 配置和扩展 API 不需要迁移。
