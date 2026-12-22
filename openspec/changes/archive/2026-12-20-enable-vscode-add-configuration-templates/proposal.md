# Proposal

## Why

当前 Mobius launch 模板实现有两个入口问题：

1. `launch.json` 中的 **Add Configuration** 按钮会调用 VSCode 内置的 `debug.addConfiguration` 命令，并依赖该命令插入配置行后触发的 JSON suggestion。若用户只打开了 `launch.json`、尚未打开 `.biu` 文件，扩展不会因这个命令激活，suggestion 中就不会出现 `Mobius` 条目，用户无法从 Add Configuration 触达两个模板。
2. 该实现把 Mobius initial 配置 provider 注册在 CodeLLDB 的 `lldb` 类型上。VSCode 会合并所有 `lldb` initial providers：CodeLLDB 总是返回它自己的 `Launch`，我们的 provider 又返回选中的 File/Package 模板，因此新建 `launch.json` 选择 CodeLLDB 时会强制弹出 Mobius 选择，并在选中后同时生成两个启动配置。VSCode 没有 API 能在保留我们的 initial 模板时排除 CodeLLDB 的 initial 配置，因此需要移除这条会干扰 CodeLLDB 初始流程的入口。

模板定义、启动前自动调试构建和 JSON 补全本身仍可复用；修复方向是让新建 `launch.json` 时的 CodeLLDB 流程保持原样，把 Mobius 模板发现集中到 Add Configuration 按钮和 JSON 补全。

## What Changes

- 为 VSCode 内置 `debug.addConfiguration` 命令增加扩展激活事件，使 Add Configuration 按钮/命令在插入配置行并触发 suggestion 之前完成扩展激活和现有 Mobius JSON 补全 provider 的注册。
- 移除 Mobius `lldb` 配置 provider 的 `provideDebugConfigurations` initial 配置入口，并移除仅为它服务的 `onDebugInitialConfigurations` 激活事件；新建 `launch.json` 选择 CodeLLDB 时只生成 CodeLLDB 自带的 initial 配置，不再显示 Mobius 选择器或追加 Mobius 配置。
- Add Configuration 的 suggestion 复用现有 `Mobius` 补全项与 File/Package 选择器；不新增调试类型、CodeLLDB `debuggers`/snippet 贡献或用户可见命令。
- 为避免仅编辑 `launch.json` 就启动 `biu ls`，将 Mobius 语言服务器改为按需启动：仅在已有或新打开 `.biu`（Mobius）文档时启动；显式执行 `Mobius: Restart Language Server` 仍可启动/重启。
- 保留 `launch.json` JSON 补全插入、File/Package 模板启动前自动调试构建及非 Mobius 工作区隔离；不再保留“创建初始调试配置时提供 File/Package 选择”的行为。
- 增加激活事件、移除 initial 配置入口和按需启动相关的自动化/手工验证，更新已归档的 capability 需求、扩展文档并重新打包 VSIX。

## Capabilities

### New Capabilities

- 无。

### Modified Capabilities

- `vscode-debug-configuration`: 使用 REMOVED + ADDED requirements 替换已归档的 launch 模板发现需求：移除创建初始 `launch.json` 时强制/追加 Mobius 配置的行为，保留 JSON 补全；新增 Add Configuration 冷启动入口和仅编辑 `launch.json` 时不启动 Mobius 语言服务器的需求。

## Impact

- 依赖：本 change 建立在已归档的 `add-vscode-launch-templates` 所实现的 `Mobius: Debug File` / `Mobius: Debug Package` 模板、JSON 补全和自动调试构建之上；主 spec `vscode-debug-configuration` 已存在，本 change 以 REMOVED/ADDED requirements 更新它。
- 受影响代码：`tools/vscode/package.json` 的激活事件、`tools/vscode/src/debugProvider.ts` 的 initial provider 方法、`tools/vscode/src/extension.ts` 的 provider 注册参数和语言服务器启动条件/文档打开监听；可能调整 manifest/provider 测试。不修改 JSONC 插入、模板定义或调试构建实现。
- 受影响文档：`tools/vscode/README.md`、`docs/debugging-codelldb.md`、`docs/debugging.md`、`docs/PROJECT_OVERVIEW.md`、`docs/roadmap.md`。
- 用户可见行为：新建 `launch.json` 选择 CodeLLDB 时只得到 CodeLLDB 自己的配置，不再被强制选择 Mobius 模板或得到重复配置；Mobius File/Package 模板通过 Add Configuration 按钮和 JSON 补全添加；仅打开 `launch.json` 时不启动语言服务器；打开 `.biu` 后语言服务器按既有行为启动。
- 不修改编译器、运行时、`biu` CLI、LLDB 插件/桥接脚本、CodeLLDB 自带配置条目或自定义 DAP；不新增调试类型或用户可见命令。
