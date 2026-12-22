# Tasks

## 1. 模板定义与入口语义

- [x] 1.1 新增 Mobius launch 模板定义与配置构造纯函数，生成 `Mobius: Debug File` / `Mobius: Debug Package` 的标准 `lldb` 配置（`type`、`request`、`name`、`program`、`cwd`、`sourceLanguages`）；在 `tools/vscode/test/launchTemplates.test.ts` 断言两套配置完整形状。验证：`npm test` 通过且覆盖 `${file}` / `${workspaceFolder}` 入口。
- [x] 1.2 实现调试入口识别纯逻辑：判定 `.biu` 文件、目录 module、已有可执行文件和缺失/无效入口，检查目录入口 `<dir>/<dir>.biu` 实现，并保持非 Mobius 配置不被识别；新增测试覆盖全部分支（使用临时目录或依赖注入）。验证：`npm test` 通过且分支覆盖完整。
- [x] 1.3 在 `tools/vscode/README.md` 增加 File/Package 模板字段与 `program` 入口语义（构建前替换为调试产物、手动可执行文件不构建），说明 Package 入口必须是带同名实现的目录 module。验证：文档字段与 1.1/1.2 实现一致，相对链接可解析。

## 2. 调试构建与 provider 接入

- [x] 2.1 从 `Mobius: Debug Current File` 提取共享调试构建 helper（编译器解析、入口保存、storage 输出路径、`biu build <entry> -g -o`、输出通道），并让命令复用；新增/调整纯函数测试。验证：`npm run typecheck`、`npm test` 通过，原命令的构建参数与输出规则不变。
- [x] 2.2 在 `MobiusDebugConfigurationProvider` 实现 `resolveDebugConfigurationWithSubstitutedVariables`：对 Mobius 配置的 `.biu`/目录入口调用共享 helper，成功时替换 `program`，失败时输出 `Mobius` 输出并返回 undefined；在 `extension.ts` 传入构建输出通道。把决策/失败逻辑抽为可测试函数，断言构建成功替换、失败中止、手动可执行文件不构建。验证：`npm test`、`npm run typecheck` 通过；provider 实际启动路径由 4.2 手工覆盖。
- [x] 2.3 更新 `tools/vscode/README.md` 和 `docs/debugging-codelldb.md`，说明模板启动自动构建、入口文档保存、Package 入口限制、错误中止和手动可执行文件配置不受影响。验证：文档与实际构建/错误行为一致，相对链接检查通过。

## 3. 模板发现与 JSON 补全

- [x] 3.1 实现 Mobius 工作区检测 helper（workspace folder 内 `.biu` 或 `package.yaml`，限制查找结果并缓存），在非 Mobius 工作区返回不可用；新增基于依赖注入/假数据的测试覆盖有 `.biu`、仅有 package.yaml、无 Mobius 源和 folder 切换场景。验证：`npm test` 通过。
- [x] 3.2 在 provider 实现 `provideDebugConfigurations` 与共享 File/Package 快速选择，创建初始配置时返回选中模板；在 `package.json` 增加 `onDebugInitialConfigurations` 激活事件，保持无 `debuggers` 贡献；在 manifest 测试检查激活事件与 `provideDebugConfigurations` 相关接线。验证：`npm test`、`npm run typecheck` 通过；初始配置 UI 由 4.2 手工验证。
- [x] 3.3 声明 `jsonc-parser` 直接依赖并实现 launch.json 插入纯逻辑：定位 `configurations` 数组、判断光标是否在数组内、在空数组/已有配置/注释/尾逗号场景生成合法 JSONC，保留已有内容；新增测试覆盖各插入位置与解析失败。验证：`npm test` 通过，`npm run build` 成功打包依赖。
- [x] 3.4 注册 `json`/`jsonc` completion provider 与内部插入命令：仅对 `launch.json` 的 `configurations` 数组提供 Mobius 项，选择后复用 File/Package 选择器并应用 `WorkspaceEdit`，取消不编辑，文档/位置失效时报错；补充纯逻辑与命令行为测试。验证：`npm test`、`npm run typecheck` 通过；补全 UI 在 4.2 手工验证。
- [x] 3.5 更新 `tools/vscode/README.md` 和 `docs/debugging.md`，说明初始配置与 JSON 补全入口、扩展激活前提、不覆盖 CodeLLDB 自带的 lldb snippets/dynamic provider，以及初始配置可能出现 CodeLLDB generic Launch 的已知限制。验证：相对链接检查通过，文档与 3.2/3.4 行为一致。

## 4. 集成验证与发布

- [x] 4.1 运行 `npm run typecheck`、`npm test`、`npm run build`、`npm run package`，确认新增 Node 测试通过、VSIX 构建成功且依赖被 esbuild 打包；检查打包后 manifest 含 `onDebugInitialConfigurations` 且无新增 `debuggers` 贡献。验证：命令全部通过，VSIX 文件存在。
- [x] 4.2 在 VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证：创建初始 launch.json 时选择 File/Package；File 启动自动保存并构建当前 `.biu`、命中断点；Package 启动构建目录 module；JSON 补全插入/取消/保留已有配置；构建失败、编译器缺失和无效 Package 入口中止且不使用旧产物；手动可执行文件配置不重建；非 Mobius 配置/原生面板/侧栏视图/`Mobius: Debug Current File` 保持原行为；确认 CodeLLDB 自带初始配置可并存。验证：逐项记录结果，异常回到对应实现组修复。
- [x] 4.3 更新 `docs/PROJECT_OVERVIEW.md` 和 `docs/roadmap.md` 的概述、目录树、测试计数和文件大小/资源说明，反映模板模块、JSON 补全、激活事件与新测试。验证：文档中的路径与 `npm test` 实际计数一致，相对链接可解析。
- [x] 4.4 将最终 VSIX 解包到独立扩展目录并重复一次初始模板、JSON 补全、模板启动构建和手动启动冒烟；运行 `openspec validate add-vscode-launch-templates --type change --strict`、文档相对链接检查和 `git diff --check`。验证：打包产物可用、变更严格校验通过、无空白错误。

## Workflow follow-up

- Archive the change after review and verification; ensure the archived main spec contains the new `vscode-debug-configuration` capability.
- Re-run the changed docs link check and VSIX verification after any review fixes.
