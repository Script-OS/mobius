# Spec Delta

## Purpose

为 Mobius 调试提供可发现、可插入的 VSCode `launch.json` File/Package 模板，并在模板启动时自动完成带调试信息的构建与入口替换。

## ADDED Requirements

### Requirement: Mobius launch 模板的发现与插入

扩展 MUST 在包含 `.biu` 源文件或 `package.yaml` 的 Mobius 工作区为 `launch.json` 提供 `Mobius: Debug File` 与 `Mobius: Debug Package` 两套模板：创建初始调试配置时提供 File/Package 选择，并在 `configurations` 数组内提供 Mobius JSON 补全入口；扩展 MUST NOT 引入新的调试类型或修改 CodeLLDB 自带的配置条目。

#### Scenario: 初始配置选择

- **WHEN** 扩展在包含 Mobius 源文件的工作区已激活，用户创建初始调试配置并选择 Mobius 模板入口
- **THEN** 扩展提供 File/Package 选择，并将选中的 Mobius 模板配置加入生成的 `launch.json`

#### Scenario: launch.json JSON 补全插入

- **WHEN** 扩展已激活，用户在 `launch.json` 的 `configurations` 数组中触发补全并选择 Mobius 入口
- **THEN** 扩展提供 File/Package 选择，并将选中模板作为合法 JSONC 配置插入当前光标位置，保留已有配置和注释

#### Scenario: launch.json 非配置数组位置

- **WHEN** 扩展已激活，用户在 `launch.json` 的 `configurations` 数组之外触发补全
- **THEN** 扩展不提供 Mobius 模板补全

#### Scenario: 取消模板选择

- **WHEN** 用户在 File/Package 选择中取消操作
- **THEN** 扩展不插入或写入任何 Mobius 配置

#### Scenario: 非 Mobius 工作区

- **WHEN** 工作区不包含 Mobius 源文件，用户创建或编辑 `lldb` 调试配置
- **THEN** 扩展不提供 Mobius 模板，且不修改现有 `lldb` 配置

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
