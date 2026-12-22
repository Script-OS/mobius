# Proposal

## Why

当前 `launch.json` 补全只提供一个聚合的 `Mobius` 条目，用户选择后还要再经过一次 File/Package 选择器才能插入模板。两套模板的名称和配置都是固定的，Add Configuration 与普通 JSON 补全都属于同一补全流程，直接平铺两个条目可以少一次交互，也让用户在选择前就能看到具体模板。

Add Configuration 按钮与普通 `launch.json` 补全共用同一个 completion provider，VSCode API 没有可靠信号区分 suggestions 是由按钮还是由手动补全触发；本 change 因此明确统一两条入口的行为，避免实现依赖不可靠的触发来源猜测。

## What Changes

- 将 `launch.json` 补全中的单个 `Mobius` 聚合条目替换为两个可直接插入的条目：`Mobius: Debug File` 与 `Mobius: Debug Package`。
- 选择任一模板条目后直接进入现有 JSONC 插入流程并写入对应配置，不再显示 File/Package 选择器；移除聚合条目和独立的模板选择器交互。
- 该平铺行为同时适用于 Add Configuration 按钮触发的 suggestions 与普通 `launch.json` 补全（Ctrl+Space），两条入口不复用“先选 Mobius 再选模板”的两级交互。
- 保留现有工作区检测、模板配置内容、插入命令的文档位置校验、Add Configuration 激活事件、语言服务器按需启动，以及不新增调试类型、不修改 CodeLLDB 自带 snippet/dynamic provider 的约束。
- 更新相关测试、扩展文档与调试文档，并同步项目总览/路线图中的行为描述。
- 本 change 不改变用户配置、模板字段或已插入的 `launch.json` 配置。

## Capabilities

### New Capabilities

- 无。

### Modified Capabilities

- `vscode-debug-configuration`: 将 launch 模板的补全行为从“聚合 Mobius 条目 + File/Package 选择器”修改为“直接提供两个模板条目并立即插入”；Add Configuration 与普通 JSON 补全的 suggestions 要求同步调整。

## Impact

- 受影响代码：`tools/vscode/src/launchTemplates.ts` 的 completion provider、内部插入命令与模板选择逻辑，`tools/vscode/src/core/launchTemplates.ts` 的模板选择辅助逻辑，以及相关测试。
- 更新文档：`tools/vscode/README.md`、`docs/debugging.md`、`docs/debugging-codelldb.md`、`docs/PROJECT_OVERVIEW.md`、`docs/roadmap.md`。
- 不修改 `tools/vscode/package.json` 的激活事件或 CodeLLDB 配置贡献；不新增依赖、调试类型、CodeLLDB snippet 或用户可见命令。
- 用户可见行为：Add Configuration 和普通 `launch.json` 补全都会直接显示 `Mobius: Debug File` / `Mobius: Debug Package`；选中后直接插入，不再出现 File/Package 选择器。
