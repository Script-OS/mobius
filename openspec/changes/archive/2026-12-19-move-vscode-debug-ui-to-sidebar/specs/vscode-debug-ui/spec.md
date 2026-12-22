# Spec Delta

## MODIFIED Requirements

### Requirement: CodeLLDB 语言调试面板加载

扩展 MUST 为 Mobius 调试会话在 VSCode 的 Run and Debug 侧栏提供标题为 `Mobius` 的原生 TreeView 语言调试视图，并在启用 `mobius.debug.showLanguageView` 时于会话启动后自动显示/聚焦；用户 MUST 能通过 VSCode 命令 `Mobius: Show Language View` 重新打开或聚焦。该视图 MUST 使用 VSCode 原生 TreeView 和主题，且 MUST NOT 替代或修改 CodeLLDB 原生 Variables/Scopes/Watch；非 Mobius 与纯 LLDB 会话 MUST 不受影响。

#### Scenario: 自动打开语言面板

- **WHEN** 用户启动一个启用了自动打开的 Mobius 调试会话
- **THEN** Run and Debug 侧栏显示并聚焦标题为 `Mobius` 的语言调试视图

#### Scenario: 重新打开与自动打开关闭

- **WHEN** 用户隐藏该视图，或关闭自动打开后执行 VSCode 命令 `Mobius: Show Language View`
- **THEN** 视图被显示或聚焦，且只有一个视图实例

#### Scenario: 原生侧栏呈现

- **WHEN** 用户在活动的 Mobius 调试会话中查看该视图
- **THEN** 视图位于 Run and Debug 侧栏，以 VSCode 原生 TreeView 和主题呈现，接近原生调试面板，且原生 Variables/Scopes/Watch 保持既有行为

#### Scenario: 非 Mobius 会话

- **WHEN** 用户启动没有 `mobius` 语言标记的 CodeLLDB 会话或纯 LLDB 会话
- **THEN** 不显示 Mobius 语言调试视图，也不会加载 Mobius UI 桥接模块
