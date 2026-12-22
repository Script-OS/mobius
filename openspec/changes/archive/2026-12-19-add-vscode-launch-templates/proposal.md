# Proposal

## Why

Mobius 调试已有 `Mobius: Debug Current File` 和自动注入的 CodeLLDB 配置 provider，但在 `launch.json` 中调试单个 `.biu` 文件或 package 仍需要用户手写 `type: "lldb"`、`sourceLanguages: ["mobius"]`、目标路径并自行准备 `biu build -g` 产物；VSCode 的初始调试配置流程也不会提供 Mobius 专用模板。Python 等扩展通过 File/Module 等调试模板降低这一步的门槛。

VSCode 的 `lldb` 调试类型由 CodeLLDB 拥有，直接向该类型的 Add Configuration snippet 列表注入条目可能覆盖或干扰 CodeLLDB 的条目。因此需要在不新增调试类型、不替换 CodeLLDB 的前提下，通过扩展的配置 provider 和 `launch.json` JSON 补全提供 `Mobius: Debug File` / `Mobius: Debug Package` 两套模板，并让模板在启动时自动触发带调试信息的构建。

## What Changes

- 提供两套 Mobius `launch.json` 模板：
  - `Mobius: Debug File`：以 `${file}` 为构建入口，用于当前活动的 `.biu` 文件；
  - `Mobius: Debug Package`：以 `${workspaceFolder}` 为构建入口，用于当前工作区根目录的目录 module。
  - 两套模板都使用 `type: "lldb"`、`request: "launch"`、`sourceLanguages: ["mobius"]` 和 `${workspaceFolder}` 工作目录，不引入自定义调试类型或 CodeLLDB 配置字段。
- 创建初始 `launch.json` 时，由 provider 提供 File/Package 模板选择；在 `launch.json` 的 `configurations` 数组中增加 Mobius JSON 补全入口，选择后显示同一组 File/Package 模板并插入当前文件。
- 模板在启动前使用 `program` 表示 Mobius 构建入口（`.biu` 文件或目录 module）；provider 在变量替换后、CodeLLDB 启动前执行 `biu build <入口> -g -o <扩展 storage 调试输出>`，成功后将 `program` 替换为生成的可执行文件。File 模板以当前文件为入口；Package 模板以当前工作区根目录为入口，要求该目录包含同名 `.biu` 实现。
- 构建失败时在 Mobius 输出通道给出错误并中止调试启动，不启动旧产物；已经指向可执行文件的手动 Mobius 配置不触发构建，非 Mobius 的 `lldb` 配置保持原行为。
- 说明边界：不新增用户可见命令、自定义 DAP 或调试类型，也不修改 CodeLLDB 自有的 Add Configuration snippets；模板通过 provider 初始配置与 `launch.json` JSON 补全提供。因为 `lldb` 类型由 CodeLLDB 共享，初始创建流程仍可能同时包含 CodeLLDB 自带的 initial config。
- 增加 Node 测试、VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证、扩展/调试文档和 VSIX 验证。

## Capabilities

### New Capabilities

- `vscode-debug-configuration`: Mobius 调试 `launch.json` 模板的发现与插入、File/Package 入口语义，以及模板启动前的自动调试构建。

### Modified Capabilities

- 无。

## Impact

- 受影响代码：`tools/vscode/package.json` 的激活事件、`src/debugProvider.ts` 的配置 provider、`src/extension.ts`、`src/commands.ts` 中可复用的调试构建逻辑，以及新增的模板/入口识别/JSON 补全模块和对应测试；JSON 插入可能需要声明并打包轻量的 JSONC 解析依赖。
- 受影响文档：`tools/vscode/README.md`、`docs/debugging-codelldb.md`、`docs/debugging.md`、`docs/PROJECT_OVERVIEW.md`、`docs/roadmap.md`。
- 用户可见行为：创建 `launch.json` 时出现 Mobius File/Package 模板，可在 `launch.json` 中通过 JSON 补全插入；启动模板时自动进行 `-g` 调试构建并把构建产物交给 CodeLLDB。现有 `Mobius: Debug Current File`、手动可执行文件配置、非 Mobius 配置、CodeLLDB 原生面板和侧栏语言视图保留原行为。
- 不修改编译器、运行时或 `biu` CLI；不新增 CodeLLDB 安装依赖，也不实现 attach、远程调试、Mobius 表达式求值或自定义 DAP。
