# Tasks

## 1. Python 只读桥接与扩展入口

- [x] 1.1 在 `tools/lldb/biu_lldb.py` 增加只读的 public `current_debugger` 访问入口，不改变现有 `biu` 命令和只读 ABI；验证：运行 `ctest -R lldb_plugin_test --output-on-failure`（或项目等价的 LLDB 测试）确认纯 LLDB 行为不变。
- [x] 1.2 重构 `tools/lldb/biu_codelldb_ui.py`：删除 `UiHost`、`run_ui_command`、`load_webview_html`、`cmd_ui`、`__lldb_init_module` 与 `CodeLldbRuntime.create_webview`，保留 `DebugUiBridge`、服务适配、进程状态与 stop 键逻辑，新增返回 bridge 状态的 `extension_message` 扩展入口；验证：模块导入不触发 `lldb`/`codelldb` 导入，且 Python UI 测试通过。
- [x] 1.3 更新 `test/vscode_debug_ui_test.py`：移除 webview host、资源、命令注册测试，保留 bridge 数据/生命周期测试，新增 `extension_message` 的 refresh、帧选择、展开/折叠、服务版本/错误和按 debugger 隔离测试；验证：`python3 test/vscode_debug_ui_test.py` 与 `ctest -R vscode_debug_ui_test --output-on-failure` 通过。
- [x] 1.4 删除 `tools/lldb/biu_codelldb_ui.html` 和 `biu_codelldb_ui.js` 源文件，确认 Python bridge 不再引用静态资源；验证：Python UI 测试通过，且源码中不存在对这两个文件的运行时读取。
- [x] 1.5 更新 `tools/lldb/README.md`：说明 `biu_codelldb_ui.py` 现为只读桥接模块、扩展通过 DAP `/py` 调用 `extension_message`，删除 webview、静态资源、`biu ui` 的旧说明；验证：核对 README 中不再有当前生效的 `biu ui`/CodeLLDB webview 使用步骤，且链接检查通过。

## 2. 扩展清单、provider 与资源清理

- [x] 2.1 更新 `tools/vscode/package.json`：增加 `views.debug` 的 `mobius.debug.languageView`（名称 `Mobius`，按会话 context key 显示）、`Mobius: Show Language View`、`Mobius: Refresh Language View` 命令、视图刷新菜单、`onView:*` 激活事件，并把 `mobius.debug.showLanguageView` 描述改为控制侧栏视图自动显示/聚焦；验证：manifest 单测断言 view/commands/activation/设置描述，且 `npm test` 通过。
- [x] 2.2 简化扩展桥接加载：从 `src/core/debug.ts` 删除 HTML/JS 常量与静态资源可读性检查，`injectMobiusUi` 注入桥接脚本并追加保证 DAP 状态 JSON 完整返回的 `settings set target.max-string-summary-length 100000`，且不再向 `postRunCommands` 添加 `biu ui`；`src/debugProvider.ts` 只校验并加载 `biu_codelldb_ui.py`，不再读取自动打开设置或要求静态资源；验证：更新 `tools/vscode/test/debug.test.ts` 后 `npm test` 通过，测试覆盖无 `biu ui` 注入、仅脚本资源检查与摘要长度设置幂等。
- [x] 2.3 更新 `tools/vscode/scripts/build.mjs` 和 `tools/vscode/.gitignore`，移除 HTML/JS 复制与忽略项，清理生成目录中旧资源；验证：`npm run build` 成功，`tools/vscode/resources/lldb` 只包含 `biu_lldb.py` 与 `biu_codelldb_ui.py`。
- [x] 2.4 更新 `tools/vscode/README.md` 的“调试入口”和设置说明：删除 `biu ui`/webview 自动打开描述，说明桥接脚本加载与侧栏视图设置语义（完整视图使用说明在 3.3 完成）；验证：README 中 provider/setting 段落不再声称注入 `biu ui` 或创建 webview。

## 3. 侧栏 TreeView、命令与文档

- [x] 3.1 新增纯逻辑模块（如 `src/core/debugView.ts`）：实现 DAP `/py` 表达式构造、带引号 JSON 响应的解析与校验、Mobius 会话识别、bridge 状态到 TreeView 节点/会话 generation 的映射，并新增 `tools/vscode/test/debugView.test.ts`；验证：`npm test` 覆盖表达式转义、响应解析、帧/作用域/选中标记、运行/错误状态与节点展开属性。
- [x] 3.2 实现 VSCode 侧栏集成（如 `src/debugView.ts`）：注册 `mobius.debug.languageView` TreeView、显示/聚焦/刷新命令、活动 Mobius 会话跟踪与 context key、DAP `stopped`/`continued` tracker、自动打开设置、串行 bridge 调用与 generation 丢弃、帧选择、按需展开/折叠及状态/错误节点，并在 `src/extension.ts` 注册；验证：`npm run typecheck` 通过，纯逻辑由 3.1 测试覆盖，视图交互在 4.2/4.3 手工验证。
- [x] 3.3 更新 `tools/vscode/README.md` 的语言调试视图章节和 `docs/debugging-codelldb.md`、`docs/debugging.md`、`docs/cli.md`：说明 Run and Debug 侧栏原生 TreeView、自动打开/手动命令、`biu ui` 与编辑器 webview 已移除、显式 `expressions: native` 仍通过 `/py` 支持，以及新的手动验证步骤；验证：相对链接检查通过，且这些文档不再描述当前生效的 `biu ui`/webview 视图。
- [x] 3.4 更新 `docs/PROJECT_OVERVIEW.md` 和 `docs/roadmap.md` 的概述、目录树、测试计数与文件大小表：反映删除 HTML/JS、新增视图模块与测试、新的 VSCode 命令和侧栏视图状态；验证：文档中的文件路径和测试计数与实际 `npm test`、Python UI 测试及源码文件一致。

## 4. 集成验证与发布

- [x] 4.1 运行 `npm run typecheck`、`npm test`、`python3 test/vscode_debug_ui_test.py`、`ctest -R vscode_debug_ui_test --output-on-failure`、`npm run build` 和 `npm run package`；验证：全部通过，VSIX 包含 `biu_lldb.py` 与 `biu_codelldb_ui.py`、不包含 HTML/JS 资源，且包内 manifest 包含视图/命令贡献。
- [x] 4.2 在 VSCode 1.143.1 + CodeLLDB 1.12.1 中用开发扩展手工验证：Run and Debug 侧栏出现原生 `Mobius` 视图；自动打开/聚焦；显示语言帧与源码位置、选中标记、Locals/Closure、外层帧选择；按需展开 List/Dict/Set/Str/迭代器/函数/class/type_spec；继续运行后显示运行状态并在新 stop 清空旧展开/旧引用；无 Mobius 帧/查询错误/服务版本错误显示状态并可刷新恢复。
- [x] 4.3 手工验证边界和迁移：关闭 `mobius.debug.showLanguageView` 后不自动聚焦但可通过 `Mobius: Show Language View` 打开/聚焦；隐藏视图后可重新聚焦；非 Mobius 与纯 LLDB 会话不显示该视图；CodeLLDB 原生 Variables/Scopes/Watch 与原生调用栈行为不变；`biu ui` 命令和编辑器 webview 不再出现；手动 launch 配置保留 `expressions: native` 时视图仍可通过 `/py` 工作。
- [x] 4.4 从最终 `mobius-language-*.vsix` 解包安装到独立扩展目录，重复一次视图出现、数据读取和手动打开/刷新冒烟验证；验证：打包产物而非开发目录也能正常显示侧栏视图。
- [x] 4.5 运行 `openspec validate --strict`、文档相对链接检查和 `git diff --check`；验证：change 严格校验通过，文档链接全部可解析，无空白错误。

## Workflow follow-up

- 实现和审阅完成后按项目流程归档本 change。
- 本 change 基于已归档的 `add-vscode-debug-ui`；实现时保持与 `add-vscode-debug-session` 的调试入口和 `add-vscode-language-support` 的语言贡献兼容。
