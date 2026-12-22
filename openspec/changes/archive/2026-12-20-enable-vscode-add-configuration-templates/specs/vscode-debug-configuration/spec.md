# Spec Delta

## REMOVED Requirements

### Requirement: Mobius launch 模板的发现与插入

**Reason**: 创建初始 `launch.json` 时由 Mobius initial provider 追加模板会与 CodeLLDB 的 initial provider 结果合并，导致强制选择 Mobius 模板并生成重复启动配置；初始配置选择行为被移除。

**Migration**: 新建 `launch.json` 时遵循 CodeLLDB 原流程；Mobius File/Package 模板改用 Add Configuration 按钮或 `launch.json` JSON 补全插入。

## ADDED Requirements

### Requirement: Mobius launch 模板的补全入口与初始配置边界

扩展 MUST 在包含 `.biu` 源文件或 `package.yaml` 的 Mobius 工作区为 `launch.json` 提供 `Mobius: Debug File` 与 `Mobius: Debug Package` 两套模板的 JSON 补全入口；创建初始调试配置并选择 CodeLLDB 时 MUST NOT 强制选择 Mobius 模板或自动追加 Mobius 配置。扩展 MUST NOT 引入新的调试类型或修改 CodeLLDB 自带的配置条目。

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

#### Scenario: 创建初始配置不追加 Mobius

- **WHEN** 扩展在 Mobius 工作区中创建初始 `launch.json` 并选择 CodeLLDB
- **THEN** 仅生成 CodeLLDB 自带的初始配置，扩展不显示 Mobius 模板选择，也不追加 Mobius 配置

### Requirement: Add Configuration 按钮可触达 Mobius 模板

在包含 `.biu` 源文件或 `package.yaml` 的 Mobius 工作区中，用户使用 VSCode 的 Add Configuration 按钮或在 `.vscode/launch.json` 中执行该命令时，扩展 MUST 在命令触发的配置建议出现前完成激活，并让现有 Mobius `launch.json` 补全入口出现在 suggestions 中，即使此前没有打开 `.biu` 文档。suggestion MUST 复用现有 `Mobius` 补全项；选择后 MUST 显示 File/Package 选择并复用现有 JSONC 插入流程。

#### Scenario: 冷启动 Add Configuration

- **WHEN** 扩展此前未激活，Mobius 工作区中存在 `.vscode/launch.json`，且当前没有打开的 `.biu` 文档，用户触发 Add Configuration
- **THEN** 扩展在配置建议显示前激活，建议列表中出现现有的 `Mobius` 入口

#### Scenario: 从 Add Configuration 选择模板

- **WHEN** Add Configuration 的建议列表已显示，用户选择 `Mobius` 入口
- **THEN** 扩展显示 File/Package 选择器；选择模板后按现有 JSONC 插入流程写入配置，取消选择不修改文件

#### Scenario: 非 Mobius 工作区

- **WHEN** 工作区不包含 `.biu` 或 `package.yaml`，用户通过 Add Configuration 编辑 `launch.json`
- **THEN** 扩展不提供 Mobius 入口，也不修改 CodeLLDB 自带的配置建议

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
