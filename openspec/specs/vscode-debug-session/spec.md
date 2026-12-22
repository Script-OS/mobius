# vscode-debug-session Specification

## Purpose

为 Mobius VSCode 扩展提供基于 CodeLLDB 的调试入口：识别 Mobius 调试配置、自动加载既有 LLDB 插件、为当前 `.biu` 文件执行带调试信息的构建并启动调试会话。

## Requirements

### Requirement: Mobius 调试配置与插件加载

扩展 MUST 对声明 `sourceLanguages` 包含 `mobius` 的 CodeLLDB `lldb` 调试配置自动注入 `biu_lldb.py` 的加载命令，并 MUST 保留用户已有的 `initCommands`、`postRunCommands` 和显式 `expressions`；不属于 Mobius 的配置 MUST 保持不变。

#### Scenario: 手动 Mobius 调试配置

- **WHEN** 用户用 `type: lldb`、`sourceLanguages: ["mobius"]` 和自定义 `initCommands` 启动调试
- **THEN** 会话保留自定义初始化命令，并在目标运行前加载 `biu_lldb.py`，使 `biu` 命令和 Python 调试服务可用

#### Scenario: 非 Mobius 配置

- **WHEN** 用户启动一个未声明 Mobius 的 CodeLLDB 调试配置
- **THEN** 扩展不向该配置注入 Mobius 插件命令或修改其表达式设置

#### Scenario: 显式表达式求值器

- **WHEN** Mobius 调试配置显式设置了 `expressions`（例如 `native`）
- **THEN** 扩展保留该设置，不因自动加载插件而覆盖用户选择

### Requirement: 调试插件资源定位

扩展 MUST 随安装包分发 `biu_lldb.py` 并从扩展安装目录解析其绝对路径；`mobius.lldb.pluginPath` 设置 MUST 可以覆盖默认插件路径；插件路径缺失或不可读时 MUST 给出可操作错误。

#### Scenario: 使用随包插件

- **WHEN** 用户未设置插件覆盖路径并启动 Mobius 调试
- **THEN** 扩展使用安装包内的 `biu_lldb.py` 绝对路径加载插件，不依赖工作区源码树中存在 `tools/lldb`

#### Scenario: 覆盖插件路径

- **WHEN** 用户把 `mobius.lldb.pluginPath` 指向另一个 `biu_lldb.py`
- **THEN** 扩展使用该路径加载插件

#### Scenario: 插件路径无效

- **WHEN** 配置的插件路径不存在或不可读
- **THEN** 调试启动或解析给出包含路径和修复提示的错误，不静默使用未知插件或崩溃

### Requirement: 一键调试当前文件

扩展 MUST 提供 `Mobius: Debug Current File` 命令。命令 MUST 保存当前 `.biu` 文件，使用配置的 `biu` 执行带 `-g` 的专用调试构建，确认 CodeLLDB 可用，然后启动 CodeLLDB 的 launch 会话；任一步失败 MUST 停止在启动前并报告错误。

#### Scenario: 调试当前文件成功

- **WHEN** 用户在已打开 `.biu` 文件且安装了 CodeLLDB 的工作区执行调试命令
- **THEN** 扩展保存文件、完成 `-g` 构建，并使用生成的调试可执行文件启动 CodeLLDB 会话

#### Scenario: 构建失败

- **WHEN** `biu build -g` 因编译错误或输出失败返回非零
- **THEN** 扩展显示构建错误且不启动调试会话

#### Scenario: 缺少 CodeLLDB 或当前文件无效

- **WHEN** CodeLLDB 未安装，或当前文档不是 `.biu` 文件、无法保存
- **THEN** 命令给出明确错误，不尝试启动调试会话

### Requirement: 调试构建隔离

`Mobius: Debug Current File` 的调试构建 MUST 使用与普通构建不同的输出文件，不得覆盖同一入口的默认非调试构建产物；每次调试前 MUST 重新构建以反映当前源码。

#### Scenario: 调试不覆盖普通构建

- **WHEN** 用户先用正常构建生成一个可执行文件，再运行调试命令
- **THEN** 调试构建写入独立输出，普通构建文件保持原样，调试会话启动的是 `-g` 构建产物

#### Scenario: 调试前重新构建

- **WHEN** 用户修改 `.biu` 源码后再次执行调试命令
- **THEN** 扩展重新执行 `-g` 构建，调试会话使用与最新源码一致的可执行文件

### Requirement: 调试会话中的语言调试能力

在 Mobius 调试会话停在 Mobius 函数断点时，`biu_lldb.py` 提供的 `biu frames` / `biu vars` / `biu print` / `biu members` 与 Python `debug_frames` / `debug_scopes` / `debug_variables` / `debug_children` 服务 MUST 可用，并与现有纯 LLDB 插件行为一致。

#### Scenario: 断点处使用语言能力

- **WHEN** 用户用 `Mobius: Debug Current File` 启动调试并停在 `.biu` 函数内
- **THEN** 用户可以调用 `biu frames` 或 Python 调试服务获得 Mobius 语言帧、作用域和变量，而不需要手工执行 `command script import`

### Requirement: CodeLLDB 可选依赖

CodeLLDB MUST 是调试功能的可选运行时依赖，而不是语言支持的安装依赖；未安装 CodeLLDB 时语言支持仍可用，调试入口 MUST 报告缺失状态与安装/修复指引。

#### Scenario: 未安装 CodeLLDB

- **WHEN** 用户只使用 Mobius 语言支持而没有安装 CodeLLDB
- **THEN** 语法、语言服务器和构建/运行命令继续工作，执行调试命令时显示清晰的缺失提示

#### Scenario: 安装后重试

- **WHEN** 用户安装 CodeLLDB 后再次执行 Mobius 调试命令
- **THEN** 扩展可以正常检测并使用 CodeLLDB 启动会话
