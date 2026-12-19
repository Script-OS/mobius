# Mobius for Visual Studio Code

这是 Mobius 语言的 Visual Studio Code 扩展源码。扩展显示名为 **Mobius**，语言 ID 为 `mobius`，关联 `.biu` 文件；编译器命令行程序名仍是 `biu`。

本包当前只实现语言支持：语法高亮、语言配置、`biu ls` 语言服务器、`biu build` / `biu run` 命令和编译器路径设置。调试启动与 Mobius 调试面板由后续 change 扩展。

## 功能与边界

- 本地 TextMate 语法：`#` 注释、单/双引号字符串、整数/浮点、关键字、内建类型/值、装饰器、用户类型、运算符和标点。
- 语言配置：`#` 行注释、括号配对与自动闭合、冒号块缩进、`elif` / `else` / `except` / `finally` 回退缩进、基于缩进的折叠。
- 语言服务器：通过 stdio 启动 `biu ls`，使用其全文同步、编译诊断、整文档格式化和 full semantic tokens。
- 当前文件命令：`Mobius: Build Current File`、`Mobius: Run Current File`、`Mobius: Restart Language Server`。
- 设置：`mobius.compilerPath`，默认 `biu`。

`biu ls` 当前不提供补全、悬停、跳转或代码操作，扩展也不伪造这些能力。语言服务器首版只支持单个工作区根；多根工作区会使用第一个根。诊断与格式化结果来自既有编译器和 `biu ls`，扩展不实现额外的编译语义。

## 环境要求

- Visual Studio Code `^1.140.0`。
- 语言功能和构建/运行命令需要可执行的 `biu`；路径可通过 `mobius.compilerPath` 设置。
- **不要求安装 CodeLLDB**。本 change 的语言支持不注册调试 provider，也不声明对 CodeLLDB 的扩展依赖。

## 安装与开发

在 `tools/vscode` 下执行：

```bash
npm install
npm run build
npm test
```

- `npm run build` 先做 TypeScript 类型检查，再用 esbuild 生成 `dist/extension.js`。
- `npm test` 编译并运行 Node 测试，覆盖扩展身份/语言贡献、grammar/language configuration、编译器路径和 shell 引用、可执行文件探测、语言服务器启动配置和客户端生命周期。
- `npm run package` 生成 VSIX（使用 `vsce package --no-dependencies --allow-missing-repository`；当前尚未填写正式仓库元数据）。

在本地用仓库的 `build/biu` 试验：

```bash
code --extensionDevelopmentPath="$PWD"
```

也可以把生成的 VSIX 安装到 VSCode。发布标识和 Marketplace 发布流程不在本 change 范围内；当前 `publisher` 是占位值。

## 设置

```json
{
  "mobius.compilerPath": "biu"
}
```

取值规则：

- 绝对路径直接使用。
- 含路径分隔符的相对路径按当前工作区根解析；没有工作区时，语言服务器按活动文件目录解析，构建/运行命令按当前文件所在目录解析。
- 不含路径分隔符的值作为 PATH 中的命令名（例如 `biu`）。

修改 `mobius.compilerPath` 后，语言服务器会自动重启；也可以执行 `Mobius: Restart Language Server`。编译器找不到时，扩展会显示当前使用路径并提示检查该设置，可通过错误提示中的“打开设置”操作定位设置项。

## 语言服务器

扩展在激活时为 `.biu` 文件连接 `biu ls`。语言服务器使用标准输入/输出，工作目录为工作区根；客户端文档选择器绑定文件 scheme 和 `mobius` 语言 ID。

- 诊断随未保存文档的当前文本更新。
- `Format Document` 使用服务器返回的整文档格式化结果。
- 语义高亮使用服务器提供的 full semantic tokens。
- 服务器输出进入 **Mobius Language Server** 输出通道。
- 启动失败、不可执行文件或服务器异常退出会在通知中显示错误；修正设置后会自动重启，或者执行重启命令。
- 语言服务器首版只支持单个工作区根；当前实现固定使用第一个工作区文件夹。多根工作区会记录一条输出通道提示。

## 构建与运行

两个命令都要求当前编辑器文档是文件系统中的 `.biu` 文件，并在执行前保存文档。

- **Mobius: Build Current File**：以工作区根（无工作区时为文件目录）为工作目录运行 `biu build <file>`。stdout/stderr 写入 **Mobius** 输出通道；非零退出码或启动失败会显示错误。
- **Mobius: Run Current File**：创建名为 **Mobius Run** 的集成终端，以工作目录运行 `biu run <file>`，程序使用终端的标准输入/输出。命令参数按当前平台的安全 shell 引用方式拼接。

当前文档不是 `.biu` 文件、无法保存、无法定位编译器或构建失败时，命令显示错误，不把失败报告为成功。

## 手工验证清单

在有 `build/biu` 的环境中：

1. 打开一个 `.biu` 文件，确认状态栏语言为 Mobius，注释、字符串、数字、关键字、内建类型和装饰器有高亮。
2. 在未保存文档中制造和修复语法/语义错误，确认诊断随内存文本出现和清除。
3. 执行 `Format Document`，确认通过 `biu ls` 应用格式化。
4. 修改 `mobius.compilerPath` 为无效路径，确认语言服务器报错且编辑器仍可操作；恢复为 `build/biu` 或有效 `biu` 路径后确认重启。
5. 用临时 `.biu` 项目执行构建和运行，确认输出、终端 I/O、构建失败和无活动/非 `.biu` 文档的错误提示。
6. 确认 VSCode 未安装 CodeLLDB 时语言识别、语法高亮、语言服务器和构建/运行命令仍可用。

## 相关文档

仓库文档：`docs/cli.md` §9（CLI 与 `biu ls`）、`docs/debugging.md`（调试路线图）、`docs/PROJECT_OVERVIEW.md`（项目总览）。这些文档位于扩展包之外，不随 VSIX 分发。
