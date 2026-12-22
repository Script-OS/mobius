# debug-inspection Specification

## Purpose

定义对 `biu build -g` 产物进行 LLDB 变量与调用栈查看的最小调试能力：编译期提供函数/源码作用域到帧槽位的元数据，运行时提供只读帧与变量读取口，LLDB Python 插件提供 `biu vars`、`biu print`、`biu frames` 命令。

## Requirements

### Requirement: 调试检查元数据

`biu build -g` MUST 在最终 ELF 中嵌入带版本号的调试检查元数据，覆盖入口及全部可达用户 module 中每个带 Mobius 帧的生成函数，并给出源码作用域到帧变量槽位以及定位该帧定义点 closure 所需的信息。元数据 MUST 可从可执行文件本身发现，不依赖额外旁文件；默认构建 MUST 不改变。

#### Scenario: 调试构建可发现元数据

- **WHEN** 以 `biu build -g` 构建可执行的 `.biu` 程序并用 LLDB 加载
- **THEN** 插件能够发现该可执行文件的版本化调试元数据，`biu vars` 可据此解析当前函数的帧变量作用域

#### Scenario: 依赖与嵌套作用域

- **WHEN** 入口 module 通过 `import` 引入用户依赖 module，且函数包含嵌套控制流作用域
- **THEN** 最终 ELF 的元数据包含两个 module 的函数，并覆盖入口函数和内层作用域的帧变量槽位

#### Scenario: 默认构建不包含调试检查元数据

- **WHEN** 执行不带 `-g` 的 `biu build`
- **THEN** 可执行文件不包含调试检查元数据，插件命令给出清晰错误而不是显示变量

### Requirement: 运行时只读调试读取

调试构建期间，运行时 MUST 提供可被 LLDB 调用的只读调试读取口，用于获取当前/父 Mobius 帧、帧 closure、定义点 closure、closure 父链、闭包变量槽、帧变量槽与变量 `var_desc`。读取操作 MUST NOT 修改语言层状态、异常、GC 可达性或程序输出。

#### Scenario: 读取当前帧和变量

- **WHEN** 调试构建程序停在 Mobius 函数的断点处，插件调用运行时读取口
- **THEN** 读取口返回当前帧、定义点 closure 和请求的变量描述，且不改变目标程序状态

#### Scenario: 没有活动 Mobius 帧

- **WHEN** 程序未暂停、尚未进入 Mobius 帧或当前没有活动运行时上下文
- **THEN** 读取口安全返回空结果，插件给出错误而不崩溃

### Requirement: LLDB 插件命令

项目 MUST 提供可通过 LLDB Python `command script import` 加载的插件，注册 `biu vars`、`biu print <name>` 和 `biu frames` 命令。无活动进程、未暂停、无调试元数据、元数据版本不受支持或所选帧不是 Mobius 帧时，命令 MUST 给出清晰错误，且不得崩溃或改变目标程序状态。

#### Scenario: 加载和注册命令

- **WHEN** 在 LLDB 中导入插件
- **THEN** `biu vars`、`biu print` 和 `biu frames` 命令可用，且不会自动修改当前目标或断点

#### Scenario: 不支持的目标

- **WHEN** 对未用 `-g` 构建的程序或没有活动进程的 LLDB 会话执行插件命令
- **THEN** 命令输出清晰错误，LLDB/目标程序不受影响

### Requirement: 当前帧变量查看

`biu vars` MUST 作用于当前选中的 Mobius 帧，列出该帧当前源码位置可见的词法作用域帧变量，以及该帧 closure 链上可读的用户绑定；每项 MUST 显示变量名、类型（可解析时）和值。非活动作用域变量、未初始化槽位和 builtin 默认导出变量 MUST 不出现在列表中；多个作用域同名时 MUST 按 Mobius 的遮蔽规则解释。

#### Scenario: 局部变量、参数与嵌套作用域

- **WHEN** 程序停在函数体或嵌套控制流块内的可执行源码行，执行 `biu vars`
- **THEN** 输出只包含当前活动作用域及其外层作用域的帧变量，包括参数、局部 `let`/`const` 和循环变量，且显示名称、类型与值

#### Scenario: 遮蔽与非活动作用域

- **WHEN** 内外层作用域存在同名变量，或程序已离开某个嵌套块
- **THEN** 同名变量按内层优先解析，已离开作用域的变量不出现在结果中

#### Scenario: 闭包与模块绑定

- **WHEN** 当前帧拥有 closure，或闭包链包含模块级用户变量
- **THEN** 输出包含可达 closure 链中的用户绑定，且不包含 builtin 默认导出变量

#### Scenario: module init 中的后续模块变量

- **WHEN** 程序停在 module init 中已经执行模块级 `let` / `const` / `import` 之后
- **THEN** `biu vars` / `biu print` 可见当前模块 closure 中已定义的绑定，而不是 module init 入口时的空 closure 快照

#### Scenario: 选中外层 Mobius 帧

- **WHEN** 用户在 LLDB 中选择调用栈上的外层 Mobius 帧后执行 `biu vars`
- **THEN** 输出反映该选中帧的词法作用域和变量，而不是固定显示最内层帧

### Requirement: 按名查看变量

`biu print <name>` MUST 在选中的 Mobius 帧中按 Mobius 词法顺序解析变量：先按作用域遮蔽规则查找激活帧变量，再沿 closure 链由内向外查找；找到后 MUST 显示变量值和类型（可解析时）。名字不存在或槽位不可读时 MUST 返回清晰错误，且不影响程序继续执行。

#### Scenario: 按名查找与遮蔽

- **WHEN** 当前帧中存在同名变量或被闭包捕获的变量时执行 `biu print <name>`
- **THEN** 命令显示按词法遮蔽规则解析到的变量的值与类型

#### Scenario: 名字不存在

- **WHEN** 执行 `biu print` 请求不存在或不可读的变量
- **THEN** 命令输出清晰错误，目标程序仍可继续执行

### Requirement: Mobius 调用栈帧

`biu frames` MUST 列出当前线程中带调试元数据的 Mobius 函数帧，由内向外显示函数名和可得的 `.biu` 源码位置；运行期 C 帧和调试器辅助帧 MUST 不出现在结果中。插件 MUST 能把 LLDB 选中的 Mobius 帧对应到该帧的运行时变量状态，供 `biu vars` 和 `biu print` 使用。

#### Scenario: 嵌套调用栈

- **WHEN** 调试构建程序在内层函数中暂停，且调用栈包含多个 Mobius 函数
- **THEN** `biu frames` 按由内向外顺序显示这些 Mobius 帧及其源文件/行号

#### Scenario: 过滤运行期 C 帧

- **WHEN** 调用栈包含 `biu_call`、`biu_invoke` 等运行期 C 函数帧
- **THEN** 这些帧不出现在 `biu frames` 的结果中

### Requirement: 基础值格式化

`biu vars` 和 `biu print` MUST 将 `None` 显示为 `None`，将 `builtin.Int` 按十进制（含超出机器字长的值）显示，将 `builtin.Str` 显示为带引号且正确转义的 UTF-8 文本，并归一化值槽中的 GC/字段标签。其他值 MUST 使用带类型名或对象地址的安全 fallback，不得崩溃或泄露未处理的标签位。

#### Scenario: 基本值格式

- **WHEN** 变量分别是 `None`、小于和大于机器字长的 `builtin.Int`、包含转义与 Unicode 的 `builtin.Str`
- **THEN** 插件显示 `None`、正确十进制整数和带引号转义字符串

#### Scenario: 其他运行时值

- **WHEN** 变量是 List、Dict、类实例或其他未专门支持的值
- **THEN** 插件仍显示安全的类型/地址摘要，命令不崩溃

### Requirement: 调试检查不改变运行语义

调试检查元数据、保存 callee 的 debug 槽和调试读取口 MUST NOT 改变程序的入口初始化行为、标准输出、标准错误、退出码或未捕获异常处理。默认构建 MUST 不包含调试检查元数据，也 MUST 不额外分配 debug 槽。

#### Scenario: 调试构建运行等价

- **WHEN** 调试构建产物在没有调试器或插件的情况下运行
- **THEN** 它保持与默认构建相同的语言层输出和退出码

#### Scenario: 检查后继续运行

- **WHEN** 插件执行变量/帧读取后恢复目标程序运行
- **THEN** 程序产生与未执行检查时相同的结果和退出状态
