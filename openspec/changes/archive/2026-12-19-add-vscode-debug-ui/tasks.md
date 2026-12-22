# Tasks

## 1. CodeLLDB UI module and bridge

- [x] 1.1 在 `tools/lldb/` 新增 `biu_codelldb_ui.py` 与静态 HTML/JS 资源：实现 `biu ui` 命令、webview 创建/聚焦/复用/释放及无外部依赖的页面骨架；用假 `Webview` 单测验证命令与生命周期。
- [x] 1.2 实现只读调试 bridge：检查 `biu_lldb.DEBUGGER_SERVICE_VERSION`，从服务读取语言帧、作用域、变量和子值，提供 `refresh`/`selectFrame`/`expand` 消息处理；用假服务单测验证数据转换与错误边界。
- [x] 1.3 将 LLDB/CodeLLDB 相关导入隔离到运行时适配层，使 UI 控制逻辑可在无 LLDB 的 Python 环境测试；运行新 Python UI 测试并确认不依赖真实调试器。

## 2. Frames, variables, value tree and refresh

- [x] 2.1 实现语言帧列表（源码位置、选中标记、隐藏运行期 C 帧）、外层帧选择、Locals/Closure 作用域和变量列表显示；添加对应 Python 单元测试，运行测试通过。
- [x] 2.2 实现变量值树按需展开：List/Dict/Set/Str、迭代器、函数/closure/class 对象、`type_spec` 的显示与子节点加载，合成叶子不可展开；添加对应测试，覆盖子值顺序和节点类型。
- [x] 2.3 实现 stop 生命周期：同一 stop 保持展开状态、stop 切换清空旧引用与展开状态、运行中/无 Mobius 帧/无目标/查询错误状态、手动刷新与错误恢复；添加假服务状态转换测试。
- [x] 2.4 新增 `test/vscode_debug_ui_test.py`（或等价纯 Python 测试）并在 Python 可用时注册 CTest `vscode_debug_ui_test`；运行对应 CTest 通过。

## 3. Extension integration and documentation

- [x] 3.1 扩展 `tools/vscode` 调试配置 provider：为 Mobius 配置加载随包 UI 脚本，按 `mobius.debug.showLanguageView` 默认在 `postRunCommands` 执行 `biu ui`；添加 Node 单测覆盖自动打开、关闭设置、非 Mobius 配置不受影响。
- [x] 3.2 将 `biu_codelldb_ui.py` 与静态资源纳入扩展构建/VSIX，验证打包后可从扩展安装路径加载；更新 `tools/vscode/README.md` 和 `tools/lldb/README.md` 的面板打开、设置与限制说明。
- [x] 3.3 更新 `docs/debugging.md`、`docs/debugging-codelldb.md` 与 `docs/PROJECT_OVERVIEW.md`，明确自定义 webview 与 CodeLLDB 原生 Variables/Scopes 的边界以及正常/异常 UI 状态。

## 4. Integration verification

- [x] 4.1 运行 Python UI 测试、扩展 `npm test`、`npm run build` 与 `npm run package`；确认 VSIX 包含 UI 脚本和静态资源，且测试覆盖运行中/无帧/错误/引用失效状态。
- [x] 4.2 在 VSCode 1.143.1 + CodeLLDB 1.12.1 中手工验证：断点后显示语言帧与嵌套结构、选择外层帧、查看 Locals/Closure、按需展开容器/函数/class/type_spec、继续运行后旧值清除、`biu ui` 重开、关闭自动打开、非 Mobius 会话无面板、原生面板保持原状。
- [x] 4.3 更新 `docs/PROJECT_OVERVIEW.md` 的测试计数/目录和工具说明，并核对 README 中的命令、设置名与打包路径。

## Workflow follow-up

- 实现完成后按项目流程审阅并归档；本 change 依赖 `add-vscode-language-support` 与 `add-vscode-debug-session`。
