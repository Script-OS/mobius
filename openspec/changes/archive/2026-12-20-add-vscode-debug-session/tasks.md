# Tasks

## 1. Plugin resource and path resolution

- [x] 1.1 在 `tools/vscode` 构建/打包流程中把 `tools/lldb/biu_lldb.py` 复制进扩展资源目录并纳入 VSIX；运行 `npm run build`/`npm run package` 后检查包内存在该资源。
- [x] 1.2 实现随包插件路径与 `mobius.lldb.pluginPath` 覆盖解析、路径存在性检查及 LLDB 命令安全引用；添加路径/空格/缺失文件单元测试，运行 `npm test` 通过。
- [x] 1.3 在 `tools/vscode/README.md` 记录插件资源分发、覆盖设置和调试加载前置；按文档中的路径与格式核对资源位置。

## 2. CodeLLDB configuration provider

- [x] 2.1 为 `lldb` 调试类型注册配置 provider：识别 `sourceLanguages` 含 `mobius` 的配置、幂等追加 `biu_lldb.py` 的 `command script import`、保留用户 `initCommands`/`postRunCommands`/显式 `expressions`、不改动非 Mobius 配置；添加单元测试并运行 `npm test` 通过。
- [x] 2.2 增加 `onDebugResolve:lldb`/调试命令激活事件并验证 provider 在配置解析前注册；在 README 给出带 `sourceLanguages: ["mobius"]` 的 launch.json 示例。
- [x] 2.3 添加配置注入回归测试，覆盖已有插件导入不重复、用户初始化命令保留、显式 `expressions` 保留和非 Mobius 配置原样返回，运行 `npm test` 通过。

## 3. Debug current file command

- [x] 3.1 实现 `Mobius: Debug Current File`：保存当前 `.biu`、调用共享 `biu` 构建层执行 `-g` 构建并写入扩展 storage 下的独立输出、检查 CodeLLDB 可用性、启动 `lldb` launch 会话；添加构建参数/输出路径/失败分支单元测试，运行 `npm test` 通过。
- [x] 3.2 确保调试构建不覆盖普通构建产物并在每次启动前重建；添加 storage 路径、平台可执行后缀、缺失 CodeLLDB、无效当前文件和构建失败测试，运行 `npm test` 通过。
- [x] 3.3 在 `tools/vscode/README.md` 记录一键调试、调试构建隔离、CodeLLDB 可选依赖和错误语义；准备 VSCode 1.143.1 + CodeLLDB 1.12.1 手工程序与验证清单。

## 4. Integration verification

- [x] 4.1 运行 `npm run build`、`npm test`、`npm run package`，确认 VSIX 包含 `biu_lldb.py` 资源且不包含开发/测试临时文件。
- [x] 4.2 在 VSCode 1.143.1 + CodeLLDB 1.12.1 中验证：一键调试停在 `.biu` 断点、`biu frames`/`biu vars` 与 Python 调试服务可用、普通构建产物未被覆盖、非 Mobius 调试配置未加载插件、编译失败不启动、插件路径无效给出错误。
- [x] 4.3 更新 `docs/debugging.md`、`docs/debugging-codelldb.md`、`docs/PROJECT_OVERVIEW.md` 的阶段 3/调试入口说明，核对 README 的命令、设置和路径与实现一致。

## Workflow follow-up

- 实现完成后按项目流程审阅并归档；本 change 依赖 `add-vscode-language-support` 的扩展骨架与共享构建层。
- 后续 `add-vscode-debug-ui` 依赖本 change 的调试配置 provider 与插件加载路径。
