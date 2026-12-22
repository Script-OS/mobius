# Tasks

## 1. 恢复 CodeLLDB 初始配置流程

- [x] 1.1 移除 `MobiusDebugConfigurationProvider.provideDebugConfigurations` 和 `onDebugInitialConfigurations` 激活事件，并清理仅为 initial 配置保留的 provider 参数/导入；在 `tools/vscode/test/manifest.test.ts` 移除旧的 initial 激活断言，改为断言不存在 `onDebugInitialConfigurations`、仍无 `debuggers` 贡献。验证：`npm run typecheck`、`npm test` 通过。
- [x] 1.2 更新 `tools/vscode/README.md`、`docs/debugging.md` 和 `docs/debugging-codelldb.md`，移除“创建初始 `launch.json` 时提供 File/Package 选择”的说明，明确选择 CodeLLDB 只生成 CodeLLDB 自己的配置，Mobius 模板通过 Add Configuration/JSON 补全添加。验证：文档与 1.1 行为一致，相对链接检查通过。
- [x] 1.3 在 VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证初始配置：在 Mobius 工作区新建 `launch.json` 并选择 CodeLLDB，确认不弹出 Mobius 选择器且只生成一个 CodeLLDB Launch；现有 Mobius 配置启动不受影响。验证：逐项记录结果。

## 2. Add Configuration 按钮冷启动

- [x] 2.1 在 `tools/vscode/package.json` 的 `activationEvents` 增加 `onCommand:debug.addConfiguration`；不新增 `onLanguage:jsonc`、`workspaceContains` 或 `debuggers` 贡献；在 `tools/vscode/test/manifest.test.ts` 断言新激活事件存在、无宽泛 JSON/workspace 激活且无 `debuggers` 贡献。验证：`npm test` 通过。
- [x] 2.2 更新 `tools/vscode/README.md`、`docs/debugging.md` 和 `docs/debugging-codelldb.md`，说明在 `launch.json` 中使用 Add Configuration 按钮会复用现有 `Mobius` 入口并进入 File/Package 选择。验证：文档与 2.1 行为一致，相对链接检查通过。
- [x] 2.3 在 VSCode 1.143.1 + CodeLLDB 1.12.1 冷启动验证 Add Configuration：扩展未激活且只打开 Mobius 工作区的 `launch.json`，触发 Add Configuration，确认 suggestions 出现 `Mobius`、File/Package 选择可插入；确认 CodeLLDB 自带 snippets 仍在，非 Mobius 工作区不出现 Mobius。验证：逐项记录结果。

## 3. 语言服务器按需启动

- [x] 3.1 在 `tools/vscode/src/extension.ts` 将语言服务器启动改为按需：激活时仅在已有 Mobius 文档时启动，否则监听 `onDidOpenTextDocument` 在首个 Mobius 文档打开时启动；复用 `isMobiusDocument`，保留 `Mobius: Restart Language Server` 的显式启动。验证：`npm run typecheck`、`npm test` 通过；VSCode 手工验证仅编辑 `launch.json`/Add Configuration 不启动 `biu ls`，打开 `.biu` 后启动，显式重启可启动。
- [x] 3.2 更新 `tools/vscode/README.md`、`docs/debugging.md` 和 `docs/debugging-codelldb.md` 的语言服务器启动说明（仅编辑 `launch.json` 不启动、打开 `.biu` 或显式重启时启动），并在 `docs/debugging-codelldb.md` 记录 3.1 的手工验证结果。验证：文档与 3.1 行为一致，相对链接检查通过。

## 4. 集成验证与发布

- [x] 4.1 运行 `npm run typecheck`、`npm test`、`npm run build`、`npm run package`；检查打包后 manifest 包含 `onCommand:debug.addConfiguration`、不包含 `onDebugInitialConfigurations` 且无 `debuggers` 贡献。验证：命令全部通过，VSIX 文件存在。
- [x] 4.2 在 VSCode 1.143.1 + CodeLLDB 1.12.1 做完整手工回归：新建 launch.json 选择 CodeLLDB 时无 Mobius 选择器且只有一个启动配置；冷启动 Add Configuration 显示 Mobius -> File/Package 插入；LSP 在仅编辑 `launch.json` 时不启动、打开 `.biu` 后启动、显式重启可启动；CodeLLDB snippets/generic Launch、初始配置、普通 JSON 补全、模板启动构建、非 Mobius 工作区保持原行为。验证：逐项记录结果，异常回到对应实现组修复。
- [x] 4.3 将最终 VSIX 安装到独立扩展目录并重复初始配置无 Mobius 流程、冷启动 Add Configuration、LSP 按需启动和既有模板流程冒烟。验证：打包产物可用。
- [x] 4.4 更新 `docs/PROJECT_OVERVIEW.md`、`docs/roadmap.md` 的概述、测试计数/文件大小和移除 initial provider/新增激活事件说明，反映 `enable-vscode-add-configuration-templates`。验证：测试计数与 `npm test` 一致，相对链接可解析。
- [x] 4.5 运行 `openspec validate enable-vscode-add-configuration-templates --type change --strict`、文档相对链接检查和 `git diff --check`。验证：全部通过。

## Workflow follow-up

- Archive this change after review and verification.
- Re-run tests, link checks, and VSIX smoke after any review fixes.
