# vscode-debug-ui Specification

## Purpose

为 Mobius 调试会话提供独立的 CodeLLDB 语言调试视图：加载随扩展分发的 Python UI 模块，展示语言帧、作用域、变量与通用值树，并在 stop 生命周期内保持数据刷新与引用安全。

## Requirements

### Requirement: CodeLLDB 语言调试面板加载

扩展 MUST 为 Mobius 调试会话在 VSCode 的 Run and Debug 侧栏提供标题为 `Mobius` 的原生 TreeView 语言调试视图，并在启用 `mobius.debug.showLanguageView` 时于会话启动后自动显示/聚焦；用户 MUST 能通过 VSCode 命令 `Mobius: Show Language View` 重新打开或聚焦。该视图 MUST 使用 VSCode 原生 TreeView 和主题，且 MUST NOT 替代或修改 CodeLLDB 原生 Variables/Scopes/Watch；非 Mobius 与纯 LLDB 会话 MUST 不受影响。

#### Scenario: 自动打开语言面板

- **WHEN** 用户启动一个启用了自动打开的 Mobius 调试会话
- **THEN** Run and Debug 侧栏显示并聚焦标题为 `Mobius` 的语言调试视图

#### Scenario: 重新打开与自动打开关闭

- **WHEN** 用户隐藏该视图，或关闭自动打开后执行 VSCode 命令 `Mobius: Show Language View`
- **THEN** 视图被显示或聚焦，且只有一个视图实例

#### Scenario: 原生侧栏呈现

- **WHEN** 用户在活动的 Mobius 调试会话中查看该视图
- **THEN** 视图位于 Run and Debug 侧栏，以 VSCode 原生 TreeView 和主题呈现，接近原生调试面板，且原生 Variables/Scopes/Watch 保持既有行为

#### Scenario: 非 Mobius 会话

- **WHEN** 用户启动没有 `mobius` 语言标记的 CodeLLDB 会话或纯 LLDB 会话
- **THEN** 不显示 Mobius 语言调试视图，也不会加载 Mobius UI 桥接模块

### Requirement: 语言帧、作用域与变量浏览

UI MUST 按服务返回顺序显示 Mobius 语言帧的名称、源码位置和当前选中标记，MUST 隐藏运行期 C 帧，并 MUST 为选中的语言帧显示 Locals/Closure 作用域及变量名、类型和值；选择外层语言帧时 MUST 能查看该帧的作用域和变量。

#### Scenario: 语言帧列表

- **WHEN** 调试停在包含多个嵌套 Mobius 函数的调用栈中
- **THEN** 面板列出这些 Mobius 帧及其源码位置，且不显示 `biu_call` 等运行期 C 帧

#### Scenario: 选择外层帧

- **WHEN** 用户在面板中选择一个外层 Mobius 帧
- **THEN** 面板显示该帧的 Locals/Closure 作用域和变量，而不是始终显示最内层帧

#### Scenario: 作用域与变量摘要

- **WHEN** 当前选中帧存在局部变量和 closure 绑定
- **THEN** 面板按作用域显示变量名、类型、值摘要，并标记可继续展开的值

### Requirement: 值树按需展开

UI MUST 通过结构化调试服务的只读子值接口按需展开变量值树；展开节点时 MUST 支持内置容器、字符串、迭代器、函数、closure、class 对象和类型特化对象等通用值树子值，并保持服务规定的顺序。合成展示叶子 MUST 不可展开，UI MUST 不预先构建完整值树。

#### Scenario: 展开容器与字符串

- **WHEN** 用户展开一个 List、Dict、Set 或字符串值
- **THEN** 面板按服务顺序显示元素、键值对或 Unicode 字符子值，并允许继续展开其中可展开的子值

#### Scenario: 展开函数与类型对象

- **WHEN** 用户展开函数、closure、class 对象或类型特化对象
- **THEN** 面板显示对应的 closure/self、捕获绑定、mixin、raw/typeArg 等结构子值

#### Scenario: 合成叶子与按需加载

- **WHEN** 用户查看字符串字符、class mixin 或 type_spec 的 raw/typeArg 子值，或尚未展开某个变量
- **THEN** 合成叶子不显示可展开引用，未展开的节点不会被 UI 预先请求完整子树

### Requirement: stop 生命周期与状态刷新

UI MUST 在 debug stop 切换后自动刷新当前帧/作用域并清除上一 stop 的展开状态与失效引用；目标运行中、没有 Mobius 语言帧或服务查询失败时 MUST 显示明确状态，并允许用户重试或手动刷新。

#### Scenario: 停止与继续运行

- **WHEN** 用户在断点处查看面板后继续运行，随后在新的 Mobius 断点再次停止
- **THEN** 面板运行期间显示明确的非暂停状态，新 stop 后自动显示新的帧、作用域和值，旧值不再可见

#### Scenario: 无 Mobius 帧或查询失败

- **WHEN** 当前停点没有 Mobius 语言帧，或调试服务返回错误
- **THEN** 面板显示安全的状态/错误信息，不崩溃，并可通过重试或手动刷新恢复

### Requirement: 只读服务与原生面板边界

UI MUST 只调用现有结构化调试服务的只读查询，MUST NOT 求值 Mobius 表达式、写入变量或执行用户代码；服务不可用、版本不匹配或查询失败时 MUST 显示可操作错误。CodeLLDB 原生 Variables/Scopes/Watch 的行为 MUST 保持不变，纯 `biu_lldb` 在纯 LLDB 下的行为 MUST 不因 UI 模块而改变。

#### Scenario: 服务不可用或版本不匹配

- **WHEN** UI 无法加载所需调试服务，或服务版本不符合预期
- **THEN** 面板显示可操作错误并停止继续查询，不触发崩溃或静默显示旧数据

#### Scenario: 原生面板边界

- **WHEN** 用户在 Mobius 调试会话中查看 CodeLLDB 原生 Variables/Scopes 面板并同时打开 Mobius 面板
- **THEN** 原生面板保持 CodeLLDB 既有行为，Mobius 数据只出现在独立语言面板中
