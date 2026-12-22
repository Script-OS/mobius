# vscode-debug-configuration Specification

## Purpose

为 Mobius 调试提供可发现、可插入的 VSCode `launch.json` File/Package 模板，并在模板启动时自动完成带调试信息的构建与入口替换。

## Requirements

### Requirement: Mobius launch 模板的补全入口与初始配置边界

扩展 MUST 在包含 `.biu` 源文件或 `package.yaml` 的 Mobius 工作区为 `launch.json` 直接提供 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个 JSON 补全条目，选择后 MUST 直接插入对应模板而不显示模板选择器；创建初始调试配置并选择 CodeLLDB 时 MUST NOT 强制选择 Mobius 模板或自动追加 Mobius 配置。扩展 MUST NOT 引入新的调试类型或修改 CodeLLDB 自带的配置条目。

#### Scenario: launch.json JSON 补全插入

- **WHEN** 扩展已激活，用户在 `launch.json` 的 `configurations` 数组中触发补全并选择 `Mobius: Debug File` 或 `Mobius: Debug Package`
- **THEN** 扩展不再显示模板选择器，直接将对应模板作为合法 JSONC 配置插入当前光标位置，保留已有配置和注释

#### Scenario: launch.json 非配置数组位置

- **WHEN** 扩展已激活，用户在 `launch.json` 的 `configurations` 数组之外触发补全
- **THEN** 扩展不提供 Mobius 模板补全

#### Scenario: 取消模板选择

- **WHEN** 用户在完成选择前关闭补全列表或通过 Esc 取消，不选择任何模板条目
- **THEN** 扩展不插入或写入任何 Mobius 配置

#### Scenario: 非 Mobius 工作区

- **WHEN** 工作区不包含 Mobius 源文件，用户创建或编辑 `lldb` 调试配置
- **THEN** 扩展不提供 Mobius 模板，且不修改现有 `lldb` 配置

#### Scenario: 创建初始配置不追加 Mobius

- **WHEN** 扩展在 Mobius 工作区中创建初始 `launch.json` 并选择 CodeLLDB
- **THEN** 仅生成 CodeLLDB 自带的初始配置，扩展不显示 Mobius 模板选择，也不追加 Mobius 配置

### Requirement: Add Configuration 按钮可触达 Mobius 模板

在包含 `.biu` 源文件或 `package.yaml` 的 Mobius 工作区中，用户使用 VSCode 的 Add Configuration 按钮或在 `.vscode/launch.json` 中执行该命令时，扩展 MUST 在命令触发的配置建议出现前完成激活，并让 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个模板补全条目直接出现在 suggestions 中，即使此前没有打开 `.biu` 文档。选择任一条目后 MUST 直接复用现有 JSONC 插入流程写入对应配置，不显示 File/Package 选择器。

#### Scenario: 冷启动 Add Configuration

- **WHEN** 扩展此前未激活，Mobius 工作区中存在 `.vscode/launch.json`，且当前没有打开的 `.biu` 文档，用户触发 Add Configuration
- **THEN** 扩展在配置建议显示前激活，建议列表中直接出现 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个模板条目

#### Scenario: 从 Add Configuration 选择模板

- **WHEN** Add Configuration 的建议列表已显示，用户选择 `Mobius: Debug File` 或 `Mobius: Debug Package`
- **THEN** 扩展按现有 JSONC 插入流程直接写入对应配置，不显示 File/Package 选择器；取消选择不修改文件

#### Scenario: 非 Mobius 工作区

- **WHEN** 工作区不包含 `.biu` 或 `package.yaml`，用户通过 Add Configuration 编辑 `launch.json`
- **THEN** 扩展不提供 Mobius 模板条目，也不修改 CodeLLDB 自带的配置建议

#### Scenario: CodeLLDB 条目保持并存

- **WHEN** 已安装 CodeLLDB 的 Mobius 工作区中用户触发 Add Configuration
- **THEN** CodeLLDB 自有配置建议仍然出现，扩展不新增调试类型或 CodeLLDB snippet 贡献

### Requirement: 仅编辑 launch.json 不启动 Mobius 语言服务器

当扩展仅因 Add Configuration、调试配置解析、调试视图或其他非 Mobius 文档原因激活，且当前没有打开 `.biu` 文档时，扩展 MUST NOT 自动启动 Mobius 语言服务器。已有 `.biu` 文档时激活、随后打开 `.biu` 文档，或显式执行 `Mobius: Restart Language Server` 时，语言服务器 MUST 正常启动。

#### Scenario: 冷启动仅编辑 launch.json

- **WHEN** 扩展因 Add Configuration 激活，当前只打开 `launch.json` 而没有 `.biu` 文档
- **THEN** Mobius 语言服务器不会启动

#### Scenario: 打开 .biu 后启动

- **WHEN** 扩展已因 Add Configuration 激活，用户随后打开 `.biu` 文档；或扩展激活时已有打开的 `.biu` 文档
- **THEN** Mobius 语言服务器启动，既有语言功能保持可用

#### Scenario: 显式重启语言服务器

- **WHEN** 没有打开的 `.biu` 文档，用户执行 `Mobius: Restart Language Server`
- **THEN** Mobius 语言服务器按命令要求启动或重启

### Requirement: File 与 Package 模板配置

File 模板 MUST 使用 `${file}` 作为入口，Package 模板 MUST 使用 `${workspaceFolder}` 作为入口；两者 MUST 生成名称为 `Mobius: Debug File` / `Mobius: Debug Package`、`type: "lldb"`、`request: "launch"`、`sourceLanguages: ["mobius"]`、`cwd: "${workspaceFolder}"` 且 `program` 指向上述入口的配置。

#### Scenario: File 模板

- **WHEN** 用户选择 `Mobius: Debug File`
- **THEN** 生成的配置使用 `program: "${file}"`、`cwd: "${workspaceFolder}"`、`type: "lldb"`、`request: "launch"` 和 `sourceLanguages: ["mobius"]`

#### Scenario: Package 模板

- **WHEN** 用户选择 `Mobius: Debug Package`
- **THEN** 生成的配置使用 `program: "${workspaceFolder}"`、`cwd: "${workspaceFolder}"`、`type: "lldb"`、`request: "launch"` 和 `sourceLanguages: ["mobius"]`

### Requirement: 模板启动前的自动调试构建

当 Mobius 配置的 `program` 是 `.biu` 文件或目录 module 时，扩展 MUST 在 CodeLLDB 启动前执行带 `-g` 的 `biu build` 并替换 `program` 为生成的调试可执行文件；入口 `.biu` 文档已打开时 MUST 在构建前保存；构建输出 MUST 位于扩展 storage 的调试目录且不污染工作区。

#### Scenario: File 模板启动

- **WHEN** 当前活动文件是 `.biu` 文件，用户启动 `Mobius: Debug File` 或指向该 `.biu` 文件的 Mobius `lldb` 配置
- **THEN** 扩展保存入口文档、执行带调试信息的构建，并用构建产物启动 CodeLLDB

#### Scenario: Package 模板启动

- **WHEN** 当前工作区根目录是带同名 `.biu` 实现的目录 module，用户启动 `Mobius: Debug Package`
- **THEN** 扩展构建该目录 module，并用构建产物启动 CodeLLDB

#### Scenario: 手动可执行文件配置

- **WHEN** 用户启动 `program` 指向已有可执行文件的 Mobius `lldb` 配置
- **THEN** 扩展不触发构建，保留原有 `program` 交给 CodeLLDB

### Requirement: 构建失败与无效入口

构建失败、`mobius.compilerPath` 无法解析、`.biu` 入口不存在，或 Package 入口目录不是可构建的目录 module 时，扩展 MUST 显示可操作错误并中止调试启动，MUST NOT 使用旧调试产物。

#### Scenario: 构建或编译器失败

- **WHEN** `biu build` 以非零状态失败或配置的编译器不可用
- **THEN** 扩展在 Mobius 输出通道显示错误并中止调试启动

#### Scenario: 无效入口

- **WHEN** `.biu` 入口不存在，或 Package 模板的当前工作区根目录缺少同名 `.biu` 实现
- **THEN** 扩展报告入口无效并中止调试启动

### Requirement: 既有行为边界

扩展 MUST NOT 修改现有 `Mobius: Debug Current File`、非 Mobius `lldb` 配置、CodeLLDB 原生 Variables/Scopes/Watch 或侧栏语言视图的行为；不实现自定义 DAP、调试类型或 Mobius 表达式求值。

#### Scenario: 非 Mobius lldb 配置

- **WHEN** 用户启动没有 `mobius` 语言标记的 `lldb` 配置
- **THEN** 扩展不触发 Mobius 构建、不替换其 `program`，CodeLLDB 行为保持不变

#### Scenario: 现有调试入口与原生面板

- **WHEN** 用户执行 `Mobius: Debug Current File`、查看 CodeLLDB 原生面板或使用 `Mobius` 侧栏语言视图
- **THEN** 既有命令、原生面板和语言视图行为保持不变
