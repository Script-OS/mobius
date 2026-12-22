# Proposal

## Why

阶段 1 已经让 `biu build -g` 产出可被 LLDB 按 `.biu` 源码行命中的 DWARF 行表，但 LLDB 仍无法查看 Mobius 变量：当前 `frame variable` 只能得到“no variable information”。变量实际存储在运行时帧/闭包的 `var_desc` 中，而不是 DWARF local variable DIE 中。

阶段 2 需要在不引入完整 DWARF 变量/类型 DI、也不自研调试器的前提下，把编译期函数/作用域/槽位信息与运行期变量状态连接起来，通过 LLDB Python 插件提供最小的变量和调用栈查看能力。

## What Changes

- `biu build -g` 的调试构建嵌入带版本号的调试检查元数据：生成函数、词法作用域与帧变量槽位的映射，以及定位定义点 closure 所需的 debug 槽信息；默认构建和既有运行行为不变。
- 调试构建在函数入口把 `callee` 登记到帧的隐藏 debug 槽，运行时据此实时解析定义点 closure（module 帧读取当前模块 closure）；运行时提供只读调试读取口，用于获取当前/父帧、帧 closure、变量 `var_desc`、变量名/类型/值以及基础类型格式化。
- 新增 `tools/lldb/biu_lldb.py` LLDB Python 插件，注册 `biu vars`、`biu print <name>`、`biu frames` 命令；命令针对当前选中的 Mobius 帧工作，支持在调用栈中选择外层帧查看其变量。
- `biu vars`/`biu print` 展示当前作用域的帧变量和帧 closure 链上可达的用户绑定，支持 `None`、`builtin.Int`、`builtin.Str` 的基础格式化；类型无法解析的值安全回退。
- 添加编译器、运行时和 LLDB 集成测试，并更新调试、编译和项目概览文档。

本阶段不提供 LLDB 原生 `frame variable`、完整表达式求值、`biu run` 的 JIT 调试、DAP/IDE 调试集成、builtin 默认导出变量解析或变量/类型/作用域的完整 DWARF DI。

## Capabilities

### New Capabilities

- `debug-inspection`: 定义调试构建的变量/调用栈查看能力，包括调试元数据、运行时只读检查口和 LLDB Python 插件命令。

### Modified Capabilities

- （无）

## Impact

影响编译期调试元数据收集与原生构建链接、`biu_rt` 调试读取接口/帧调试槽、新的 LLDB Python 插件、运行时与编译器测试及调试文档。不改变语言语义、默认构建产物、`biu run` 的 JIT 执行或既有的行表行为。
