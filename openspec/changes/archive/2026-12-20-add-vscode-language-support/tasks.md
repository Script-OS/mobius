# Tasks

## 1. Extension scaffold and language contributions

- [x] 1.1 在 `tools/vscode/` 初始化 TypeScript 扩展包：`Mobius` displayName、`mobius` 语言 ID、`.biu` 关联、命令/设置贡献、npm 构建/测试/打包脚本；运行 `npm install` 与 `npm run build`，确认生成可加载的扩展入口。
- [x] 1.2 增加 Mobius TextMate grammar 与 language configuration（注释、字符串、数字、关键字、内建类型/值、装饰器、运算符、括号/缩进/折叠）；增加代表性语法与配置测试，运行 `npm test` 通过。
- [x] 1.3 编写 `tools/vscode/README.md` 的安装、开发、命令与语言支持边界，运行文档中的构建/开发命令确认可用；确认扩展在缺少 CodeLLDB 时仍能加载语言功能。
- [x] 1.4 为扩展身份、语言贡献和 grammar/language-configuration 添加自动化检查，确认 `npm test` 覆盖 `Mobius` 名称、`mobius` ID、`.biu` 关联与代表性 token。

## 2. LSP client and compiler path

- [x] 2.1 实现 `mobius.compilerPath` 解析（默认 `biu`、绝对路径、工作区相对路径、PATH 命令）与工作区/文件目录选择；添加路径解析单元测试并运行 `npm test` 通过。
- [x] 2.2 实现 `biu ls` stdio LSP 客户端、文档选择器、输出通道、启动/退出错误处理、配置变更重启与 `Mobius: Restart Language Server` 命令；添加服务器选项/生命周期单元测试并运行 `npm test` 通过。
- [x] 2.3 在 `tools/vscode/README.md` 记录编译器路径、LSP 能力与限制，并增加 VSCode 1.143.1 + `build/biu` 的未保存诊断、格式化、semantic tokens 手工验证清单；按清单验证通过。
- [x] 2.4 在 `docs/roadmap.md` 和 `docs/PROJECT_OVERVIEW.md` 登记 VSCode 扩展与 `biu ls` 客户端关系，确认阶段 3 仍按独立 change 描述。

## 3. Build and run commands

- [x] 3.1 实现共享的 `biu` 调用层及 `Mobius: Build Current File` / `Mobius: Run Current File`：保存当前文档、工作目录选择、构建输出捕获、运行终端与平台安全参数引用；添加命令参数/路径/错误路径单元测试并运行 `npm test` 通过。
- [x] 3.2 在 `tools/vscode/README.md` 记录构建/运行命令与失败语义；使用临时 `.biu` 项目在 VSCode 中验证构建成功、编译失败、无活动文件和缺失编译器路径。
- [x] 3.3 增加构建/运行纯逻辑的回归测试（含含空格路径、无工作区文件、保存失败和缺失可执行文件），运行 `npm test` 通过。

## 4. Integration verification

- [x] 4.1 运行 `npm run build`、`npm test`、`npm run package`，检查生成的 VSIX 包含扩展入口、grammar、language configuration，且不包含开发依赖/测试临时产物。
- [x] 4.2 在 VSCode 1.143.1 中加载扩展，按 README 冒烟验证 `.biu` 识别、语法高亮、未保存诊断、格式化、semantic tokens、构建/运行、编译器路径修改与服务器重启。
- [x] 4.3 更新 `docs/PROJECT_OVERVIEW.md` 的目录结构、扩展工具条目和验证说明，并核对 README 中的命令、设置名与实际文件一致。

## Workflow follow-up

- 实现完成后按项目流程审阅并归档；后续 `add-vscode-debug-session` 与 `add-vscode-debug-ui` 依赖本 change 建立的扩展包和共享调用层。
