# Mobius for Visual Studio Code

这是 Mobius 语言的 Visual Studio Code 扩展源码。扩展显示名为 **Mobius**，语言 ID 为 `mobius`，关联 `.biu` 文件；编译器命令行程序名仍是 `biu`。

本包提供语言支持（语法高亮、语言配置、`biu ls` 语言服务器、构建/运行命令）、基于 CodeLLDB 的调试入口（LLDB 插件自动加载、`Mobius: Debug Current File`）以及 Run and Debug 侧栏中的原生 `Mobius` 语言调试视图（语言帧、Locals/Closure、按需展开的变量值树）。

## 功能与边界

### 语言支持

- 本地 TextMate 语法：`#` 注释、单/双引号字符串、整数/浮点、关键字、内建类型/值、装饰器、用户类型、运算符和标点。
- 语言配置：`#` 行注释、括号配对与自动闭合、冒号块缩进、`elif` / `else` / `except` / `finally` 回退缩进、基于缩进的折叠。
- 语言服务器：通过 stdio 启动 `biu ls`，使用其全文同步、编译诊断、整文档格式化和 full semantic tokens。
- 当前文件命令：`Mobius: Build Current File`、`Mobius: Run Current File`、`Mobius: Restart Language Server`。
- 设置：`mobius.compilerPath`，默认 `biu`。

### 调试入口

- 扩展 manifest 为 `mobius` 语言贡献 `breakpoints` 语言类型，因此**无需先启动调试**即可在 `.biu` 编辑器的行号槽或使用 `F9` 设置/取消源码断点；启动 `Mobius: Debug Current File` 或手动 `lldb` launch 配置时这些断点会被使用。
- 为 CodeLLDB 的 `lldb` 调试类型注册配置 provider：`sourceLanguages` 包含 `mobius` 时自动向 `initCommands` 追加随包分发的 `resources/lldb/biu_lldb.py` 与 `resources/lldb/biu_codelldb_ui.py`，并在未显式配置时设置 `expressions: "python"`；保留用户已有的 `initCommands`、`postRunCommands` 和显式 `expressions`，非 Mobius 配置不变。
- 同一 provider 加载随包 `resources/lldb/biu_codelldb_ui.py` 只读桥接脚本，但不再向 `postRunCommands` 追加 `biu ui`；`mobius.debug.showLanguageView` 由扩展的侧栏视图管理器在会话启动时读取。
- Mobius 配置的 `initCommands` 还会追加 `settings set target.max-string-summary-length 100000`，保证桥接状态 JSON 能完整通过 DAP evaluate 返回；该设置只作用于 Mobius 调试会话。
- `Mobius: Debug Current File`：保存当前 `.biu` 文件，使用配置的 `biu` 执行 `biu build <file> -g -o <debug-output>`，确认 CodeLLDB 与 LLDB 插件可用，然后启动 CodeLLDB 的 `lldb` launch 会话。
- 调试构建写入扩展 storage（优先工作区 `storageUri`，没有工作区时回退 `globalStorageUri`）下的 `debug/<路径哈希>/<文件名>`，不覆盖普通构建输出；每次调试前重新构建。
- 设置 `mobius.lldb.pluginPath` 可以覆盖随包 LLDB 插件；只读桥接脚本始终随扩展分发，不再分发 HTML/JS 静态资源。

当前不实现原生 CodeLLDB Variables/Scopes/Watch 注入、自定义 DAP 适配器、Mobius 表达式求值、JIT 调试或 attach/remote 调试。独立的 `Mobius` 侧栏语言视图由随包只读桥接 `biu_codelldb_ui.py` 提供数据，不替代原生面板。

`biu ls` 当前不提供补全、悬停、跳转或代码操作，扩展也不伪造这些能力。语言服务器首版只支持单个工作区根；多根工作区会使用第一个根。诊断与格式化结果来自既有编译器和 `biu ls`，扩展不实现额外的编译语义。

## 环境要求

- Visual Studio Code `^1.140.0`。
- 语言功能和构建/运行命令需要可执行的 `biu`；路径可通过 `mobius.compilerPath` 设置。
- 调试功能需要安装并启用 CodeLLDB（`vadimcn.vscode-lldb`；当前验证版本 1.12.1）。
- **CodeLLDB 是可选运行时依赖**，不写入扩展依赖声明。未安装 CodeLLDB 时，语言识别、语法高亮、语言服务器和构建/运行命令仍可使用；执行调试命令时会出现清晰错误。

## 安装与开发

在 `tools/vscode` 下执行：

```bash
npm install
npm run build
npm test
```

- `npm run build` 先做 TypeScript 类型检查，再用 esbuild 生成 `dist/extension.js`，并把 `tools/lldb/biu_lldb.py` 和 `biu_codelldb_ui.py` 复制到 `resources/lldb/`。
- `npm test` 编译并运行 Node 测试，覆盖语言贡献、grammar/language configuration、编译器路径/shell 引用、LSP 生命周期、CodeLLDB 配置注入、插件路径与桥接脚本、调试构建参数与输出隔离等。
- 仓库根的 `test/vscode_debug_ui_test.py` 是纯 Python bridge 测试，不依赖 LLDB/CodeLLDB；Python 3 可用时由 CTest 注册为 `vscode_debug_ui_test`。
- `npm run package` 生成 VSIX（使用 `vsce package --no-dependencies --allow-missing-repository`；当前尚未填写正式仓库元数据）。

在本地用仓库的 `build/biu` 试验：

```bash
code --extensionDevelopmentPath="$PWD"
```

也可以把生成的 VSIX 安装到 VSCode。发布标识和 Marketplace 发布流程不在当前范围内；当前 `publisher` 是占位值。`resources/lldb/biu_lldb.py` 和 `biu_codelldb_ui.py` 是构建生成物，不提交到源码树；源码树中的唯一来源是 `tools/lldb/` 下的对应文件。

## 设置

```json
{
  "mobius.compilerPath": "biu",
  "mobius.lldb.pluginPath": "",
  "mobius.debug.showLanguageView": true
}
```

- `mobius.compilerPath`：绝对路径直接使用；含路径分隔符的相对路径按当前工作区根解析；否则作为 PATH 中的命令名。修改后在当前有 Mobius 文档打开时自动重启语言服务器；没有时不会自动启动。
- `mobius.lldb.pluginPath`：留空时使用扩展内置的 `resources/lldb/biu_lldb.py`；绝对路径直接使用；相对路径按当前工作区根解析（没有工作区时按当前文件所在目录）。插件路径不存在或不可读时，调试启动前会显示包含路径的错误。
- `mobius.debug.showLanguageView`：默认 `true`，启动 Mobius 调试会话时自动显示并聚焦 Run and Debug 侧栏中的 `Mobius` 视图；设为 `false` 后仍加载桥接脚本，可用 `Mobius: Show Language View` 命令或从 Run and Debug 侧栏打开。

编译器找不到时，扩展会显示当前使用路径并提示检查 `mobius.compilerPath`，可通过错误提示中的“打开设置”操作定位设置项；调试插件缺失时会定位到 `mobius.lldb.pluginPath`。随包桥接脚本缺失时，调试启动前会显示包含路径的错误。

## 语言服务器

扩展按需连接 `biu ls`：激活时如果已有 `.biu` 文档会立即启动，否则等待首个 `.biu` 文档打开时启动。仅打开或编辑 `launch.json`（包括使用 Add Configuration）不会启动语言服务器。语言服务器使用标准输入/输出，工作目录为工作区根；客户端文档选择器绑定文件 scheme 和 `mobius` 语言 ID。`biu ls` 不接受参数，客户端不追加额外参数。

- 诊断随未保存文档的当前文本更新。
- `Format Document` 使用服务器返回的整文档格式化结果。
- 语义高亮使用服务器提供的 full semantic tokens。
- 服务器输出进入 **Mobius Language Server** 输出通道。
- 启动失败、不可执行文件或服务器异常退出会在通知中显示错误；修正设置后，在当前有 Mobius 文档打开时会自动重启，或者执行 `Mobius: Restart Language Server`（没有 `.biu` 文档时也可显式启动）。
- 语言服务器首版只支持单个工作区根；当前实现固定使用第一个工作区文件夹。多根工作区会记录一条输出通道提示。

## 构建与运行

两个命令都要求当前编辑器文档是文件系统中的 `.biu` 文件，并在执行前保存文档。

- **Mobius: Build Current File**：以工作区根（无工作区时为文件目录）为工作目录运行 `biu build <file>`。stdout/stderr 写入 **Mobius** 输出通道；非零退出码或启动失败会显示错误。
- **Mobius: Run Current File**：创建名为 **Mobius Run** 的集成终端，以工作目录运行 `biu run <file>`，程序使用终端的标准输入/输出。命令参数按当前平台的安全 shell 引用方式拼接。

当前文档不是 `.biu` 文件、无法保存、无法定位编译器或构建失败时，命令显示错误，不把失败报告为成功。

## 调试（CodeLLDB）

调试入口复用 CodeLLDB 的执行控制与 DAP 宿主能力，不实现自定义调试类型或 DAP 适配器。插件使用既有纯 LLDB 插件 `tools/lldb/biu_lldb.py`，并以随包副本加载；可选语言视图使用 `tools/lldb/biu_codelldb_ui.py` 只读桥接和扩展侧栏原生 TreeView，不再包含 webview 静态资源。

### 一键调试当前文件

1. 在 VSCode 中打开一个 `.biu` 文件并设置源码断点。
2. 执行 `Mobius: Debug Current File`。
3. 扩展会先保存当前文件，检查 CodeLLDB、调试插件和 `biu` 编译器，然后执行带 `-g` 的专用调试构建，最后启动 CodeLLDB 的 `lldb` launch 会话。
4. 调试会话启动后，provider 加载随包桥接脚本；`mobius.debug.showLanguageView` 开启时扩展自动在 Run and Debug 侧栏显示并聚焦标题为 `Mobius` 的语言调试视图。
5. 调试构建产物位于扩展 storage 的 `debug/<哈希>/` 目录，不覆盖普通构建产物；每次执行都会重新构建。

任一步骤失败都会在启动前得到错误提示：缺少 CodeLLDB、插件路径无效、当前文件不是 `.biu`、保存失败、编译器缺失或 `biu build -g` 失败都不会启动调试会话。编译输出与完整错误文本进入 **Mobius** 输出通道。

### launch.json 调试模板

扩展提供 `Mobius: Debug File` 与 `Mobius: Debug Package` 两套 `launch.json` 模板，使用 CodeLLDB 已有的 `lldb` 字段，不需要用户填写 `initCommands` 或 `expressions`；provider 会按现有规则注入 LLDB 插件、桥接脚本并补全默认表达式求值器。

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Mobius: Debug File",
      "type": "lldb",
      "request": "launch",
      "program": "${file}",
      "cwd": "${workspaceFolder}",
      "sourceLanguages": ["mobius"]
    },
    {
      "name": "Mobius: Debug Package",
      "type": "lldb",
      "request": "launch",
      "program": "${workspaceFolder}",
      "cwd": "${workspaceFolder}",
      "sourceLanguages": ["mobius"]
    }
  ]
}
```

模板中的 `program` 表示 Mobius 调试构建入口，不是最终可执行文件：File 模板使用当前活动的 `.biu` 文件，Package 模板使用当前工作区根目录的目录 module。Package 入口目录必须包含同名 `.biu` 实现（例如目录 `pkg/` 需要 `pkg/pkg.biu`）；只有 `package.yaml` 的包根不能直接作为构建入口。启动时 provider 会先执行带 `-g` 的构建，再把 `program` 替换为扩展 storage 中的调试产物。构建使用配置的 `mobius.compilerPath`；入口 `.biu` 文档已打开时会在构建前保存（Package 入口保存其同名实现文件，若已打开）。入口不存在、Package 缺少同名实现、编译器不可用或构建失败时，扩展会在启动前显示错误并中止，不会使用旧产物。若手动 Mobius 配置的 `program` 已经指向已有可执行文件，provider 不触发构建，按普通 `lldb` 配置交给 CodeLLDB。

创建初始 `launch.json` 时，选择 CodeLLDB 只生成 CodeLLDB 自己的启动配置；扩展不再提供 Mobius File/Package 初始选择或追加 Mobius 配置。

Mobius 模板通过以下补全条目直接添加（Add Configuration 与普通 `launch.json` 补全行为一致）：

- 在 `launch.json` 的 `configurations` 数组中触发补全，会直接出现 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个条目。补全在扩展已激活时可用（例如打开 `.biu` 文件）。
- 使用 `launch.json` 的 **Add Configuration** 按钮。该按钮触发同一 JSON suggestion；扩展通过 `onCommand:debug.addConfiguration` 激活，因此即使此前只打开 `launch.json`、没有打开 `.biu` 文件，suggestions 中也会直接出现这两个模板条目。

选择任一模板条目后扩展会直接把对应模板作为合法 JSONC 配置插入当前数组，不再显示 File/Package 选择器；取消选择不会修改文件。补全列表不再提供聚合的 `Mobius` 条目。扩展未新增 `onLanguage:jsonc` 或 `workspaceContains` 宽泛激活，不新增用户可见命令，也不修改 CodeLLDB 的 `lldb` snippets/dynamic provider。

### 手动 launch.json 配置

如果使用手动调试配置，必须声明 `type: "lldb"` 和 `sourceLanguages: ["mobius"]`；扩展 provider 会自动加载插件与桥接脚本并补全默认配置。`program` 需要是 `biu build -g` 的产物（`Mobius: Debug Current File` 会自动完成这一步）。

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Mobius (CodeLLDB)",
      "type": "lldb",
      "request": "launch",
      "program": "${workspaceFolder}/demo",
      "cwd": "${workspaceFolder}",
      "sourceLanguages": ["mobius"],
      "initCommands": ["settings set target.process.stop-on-exec false"]
    }
  ]
}
```

扩展会保留上述 `initCommands`，依次追加插件导入、桥接脚本导入和字符串摘要长度设置命令，并原样保留用户的 `postRunCommands`，不会追加 `biu ui`。如果配置显式写了 `expressions`（例如 `native`），该值保持不变，否则默认设为 `python`。`mobius.debug.showLanguageView` 由扩展的侧栏视图管理器在调试会话启动时读取。没有 `sourceLanguages: ["mobius"]` 的 CodeLLDB 配置不会被修改。

### 调试资源与覆盖

- 随包插件：`resources/lldb/biu_lldb.py`，由 `npm run build` 从 `tools/lldb/biu_lldb.py` 复制，并随 VSIX 分发。运行时不依赖工作区中存在 `tools/lldb`。
- 随包桥接：`resources/lldb/biu_codelldb_ui.py`，由同一构建流程复制，并随 VSIX 分发。
- 开发或高级用户可通过 `mobius.lldb.pluginPath` 覆盖 LLDB 插件路径；默认值留空。桥接脚本路径固定使用随包副本。
- 插件缺失或不可读时，错误信息包含路径并可通过“打开设置”定位到 `mobius.lldb.pluginPath`；桥接脚本缺失时启动前显示包含路径的错误。

### 语言调试视图（Mobius）

- 扩展在 Run and Debug 侧栏贡献标题为 `Mobius` 的原生 TreeView；只在活动的 Mobius 调试会话中显示。视图使用 VSCode 原生树控件和主题，不使用自定义 webview/HTML。
- 视图显示语言帧列表（源码位置与当前选中标记）和选中帧的 `Locals` / `Closure` 作用域及变量；选择外层语言帧可查看该帧的作用域与变量。视图选择不改变 LLDB 当前选中帧，`biu` 命令仍作用于 LLDB 选中帧。
- 变量值树按需展开，覆盖 List/Dict/Set/Str、迭代器、函数/closure、class 对象、class 实例和 `type_spec`；合成展示叶子没有展开按钮。展开状态在同一个 stop 内保留，新 stop 清空旧引用与展开状态。
- 扩展通过 `DebugAdapterTracker` 跟踪 stop/continue：stop 后使用 CodeLLDB DAP `evaluate`（显式 `/py` 前缀）调用桥接，continue 后显示运行状态。目标运行中、无 Mobius 帧、无目标/进程、服务版本不匹配或查询失败时视图显示明确状态/错误，不静默保留旧值；可通过视图标题刷新按钮或 `Mobius: Refresh Language View` 重试。
- `mobius.debug.showLanguageView` 默认开启，控制会话启动时是否自动显示并聚焦视图。关闭后视图仍在 Run and Debug 侧栏中，可通过 `Mobius: Show Language View` 或侧栏打开/聚焦；隐藏视图后也可用该命令重新显示。
- 该视图只读，不执行 Mobius 表达式求值、不写变量、不注入 CodeLLDB 原生 Variables/Scopes/Watch，也不是自定义 DAP 适配器。`biu_lldb.py` 的纯 LLDB 行为不变；`biu ui` 命令和编辑器区 `Mobius` webview 已移除。

### 调试器命令与 Python 服务

在 Mobius 函数断点处，Debug Console 可以使用现有 `biu` 命令：

```text
biu frames
biu vars
biu print captured
biu members <obj>
```

语言调试视图通过 Run and Debug 侧栏或 `Mobius: Show Language View` 打开；旧 `biu ui` 命令已移除。

默认 `expressions: "python"` 时，也可以用 `?` 前缀调用插件模块的 Python 服务（CodeLLDB 默认 console mode 为命令模式）：

```text
?__import__('biu_lldb').DEBUGGER_SERVICE_VERSION
?__import__('json').dumps(__import__('biu_lldb').debug_frames())
```

CodeLLDB 原生 Variables/Scopes/Watch 仍不会显示 Mobius 变量；语言帧、作用域、变量和通用值树由 `biu` 命令、Python 服务以及独立的 `Mobius` 侧栏语言视图提供。

### 限制

- 不实现 Mobius 表达式求值、Watch/Evaluate、条件断点表达式或变量写入；原生 `frame variable` 也不显示 Mobius 变量。
- 不实现原生 CodeLLDB Variables/Scopes/Watch 注入或自定义 DAP 适配器；语言视图是独立的 Run and Debug 侧栏原生 TreeView。
- 不实现 attach、remote 或 `biu run` 的 JIT 调试。
- CodeLLDB 是调试功能的可选依赖；语言功能不依赖它。

## 手工验证清单

### 语言支持

在有 `build/biu` 的环境中：

1. 打开一个 `.biu` 文件，确认状态栏语言为 Mobius，注释、字符串、数字、关键字、内建类型和装饰器有高亮。
2. 在未保存文档中制造和修复语法/语义错误，确认诊断随内存文本出现和清除。
3. 执行 `Format Document`，确认通过 `biu ls` 应用格式化。
4. 修改 `mobius.compilerPath` 为无效路径，确认语言服务器报错且编辑器仍可操作；恢复为 `build/biu` 或有效 `biu` 路径后确认重启。
5. 用临时 `.biu` 项目执行构建和运行，确认输出、终端 I/O、构建失败和无活动文件/非 `.biu` 文档的错误提示。
6. 确认 VSCode 未安装 CodeLLDB 时语言识别、语法高亮、语言服务器和构建/运行命令仍可用。

### 调试入口

使用 VSCode 1.143.1 + CodeLLDB 1.12.1 和与 `test/lldb_plugin_test.py` 同类的程序：

```text
let g: Any = 1
let big: Any = 123456789012345678901234567890
let nothing: Any = None
def outer(n: Any) -> Any:
    let captured: Any = n
    def inner() -> Any:
        let local_text: Any = "hi"
        return captured
    return inner()
outer(g)
```

1. 在启动调试前，用编辑器的行号槽或 `F9` 在程序第 8 行（`return captured`）设置源码断点；先执行一次普通构建生成普通输出，再执行 `Mobius: Debug Current File`。
2. 确认调试会话停止在断点，且普通构建输出未被覆盖；调试会话使用扩展 storage 中的独立输出。
3. 在 Debug Console 执行 `biu frames`、`biu vars`、`biu print captured` / `biu print local_text`，确认语言帧、作用域和变量来自 Mobius 调试点。
4. 执行 `?__import__('biu_lldb').DEBUGGER_SERVICE_VERSION` 和 `?__import__('json').dumps(__import__('biu_lldb').debug_frames())`，确认 Python 服务可用。
5. 修改源码后再次执行调试命令，确认重新进行 `-g` 构建；构造编译错误，确认命令报错且不启动调试会话。
6. 使用没有 `sourceLanguages: ["mobius"]` 的 CodeLLDB 配置，确认不会加载 `biu_lldb` 插件，也不显示 `Mobius` 侧栏视图。
7. 将 `mobius.lldb.pluginPath` 指向不存在的文件，确认启动前显示含路径的错误；留空或指向有效文件后确认恢复。
8. 在未安装 CodeLLDB 时执行调试命令，确认给出安装/启用指引；安装后重试可以启动。

### 语言调试视图（Mobius）

使用 VSCode 1.143.1 + CodeLLDB 1.12.1，以及 `test/lldb_plugin_test.py` 中值树测试同类的程序（List/Dict/Set/Str/迭代器/函数/class/`type_spec`）：

1. 在嵌套 Mobius 调用（`inner` → `outer` → module init）中设断点并启动会话；确认侧栏切换到 Run and Debug，`Mobius` 视图自动显示并获得焦点，语言帧按内到外排列，且不显示 `biu_call` 等运行期 C 帧。
2. 选择外层语言帧，确认视图显示该帧的 `Locals` / `Closure` 与变量，而不是固定显示最内层帧；确认原生 Variables/Scopes 面板保持 CodeLLDB 原有显示（原生栈仍可含 C 帧）。
3. 按需展开 List/Dict/Set/Str、迭代器、函数/closure、class 对象/实例和 `type_spec`，确认子值顺序、类型与摘要正确；字符串字符、class mixin、`type_spec` raw/typeArg 等合成叶子没有展开按钮或引用。
4. 继续运行到下一个断点，确认视图显示非暂停状态；新 stop 后旧展开状态与旧值被清除并显示新帧/作用域。
5. 隐藏 `Mobius` 视图后执行 `Mobius: Show Language View`，确认视图重新显示并聚焦；不会创建重复视图。
6. 将 `mobius.debug.showLanguageView` 设为 `false` 并重新启动会话，确认视图不会自动获得焦点；通过 `Mobius: Show Language View` 可显示/聚焦。
7. 使用非 Mobius CodeLLDB 配置启动会话，确认不显示 `Mobius` 视图；在 Mobius 会话的 Debug Console 执行 `biu ui` 会得到未知子命令错误。
8. 若桥接服务不可用、版本不匹配或查询失败，确认视图显示可操作错误且不以旧值冒充新状态；使用刷新命令或修正后重试可恢复。
9. 使用保留显式 `expressions: "native"` 的手动 Mobius launch 配置启动会话，确认视图仍能通过 `/py` 读取语言帧、作用域和变量。

## 相关文档

仓库文档：`docs/cli.md` §9（CLI 与 `biu ls`）、`docs/debugging.md`（调试路线图）、`docs/debugging-codelldb.md`（CodeLLDB 评估与命令验证）、`docs/PROJECT_OVERVIEW.md`（项目总览），以及 `tools/lldb/README.md`（LLDB 插件与 UI 模块）。这些文档位于扩展包之外，不随 VSIX 分发。
