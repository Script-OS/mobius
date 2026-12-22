# Proposal

## Why

阶段 2 的 `biu frames` / `biu vars` / `biu print` / `biu members` 已经能读取 Mobius 的帧、closure、词法作用域、变量和用户 class 字段，但输出是面向 LLDB CLI 的文本。阶段 3 的最终目标是 VSCode 集成；任何调试适配器、CodeLLDB 扩展视图或自定义 DAP 层都需要一个稳定的语言层模型，直接解析文本无法可靠地表达作用域、可展开值和句柄生命周期。

本机 CodeLLDB 1.12.1 的能力评估结果是：它可以承担 launch/attach、断点、单步、原生调用栈、DAP 传输和 LLDB Python 插件加载，并可通过 Python 表达式与 `codelldb` API 扩展调试侧视图；但 CodeLLDB 的原生 Variables/Scopes/Watch 由 LLDB 原生变量和表达式驱动，不会显示 Mobius 帧/closure/`var_desc` 中的变量，也没有公开的“向 DAP 注入语言变量”接口。因此直接使用 CodeLLDB 是可行的**执行控制与宿主方案**，但前提是 LLDB 插件先提供结构化调试服务。本 change 是阶段 3 的第一个插件侧基础 change，不实现 VSCode/CodeLLDB UI、DAP 适配器或 Mobius 表达式求值。

## What Changes

- 在 `tools/lldb/biu_lldb.py` 增加结构化调试服务，直接返回语言帧、作用域、变量、类型/值摘要和值引用，供 LLDB Python、CodeLLDB Python 环境或未来的调试适配层调用，而不是要求消费者解析 `biu` 命令文本。
- 服务按当前选中的 LLDB 线程/帧工作，并提供语言帧到运行时 Mobius 帧的映射；作用域和变量保持 Mobius 的词法遮蔽、closure 链和选中外层帧语义。
- 支持用户 class 实例的递归字段展开：值为用户 class 数据成员时提供子值引用，方法和隐式 `__init__` 仍被过滤，内建 class 实例不开放内部槽；引用只在当前调试 stop 内有效，继续运行后失效并返回清晰错误。
- 在运行时只读调试 ABI 中增加获取成员值原始指针的接口，以支持嵌套 class 字段展开；保持不分配 GC、不改变 `ctx->exception`、不修改语言状态。
- 现有 `biu` 命令改为复用同一调试服务，命令输出和行为保持兼容。
- 增加 CodeLLDB 加载方式与验证记录，并更新阶段 3 路线文档，明确 CodeLLDB 原生 Variables/Evaluate 的限制、本 change 提供的插件能力，以及后续仍需的表达式求值、容器值展开、原生 DI、CodeLLDB webview 或自定义 DAP/VSCode 适配层。

本 change 不实现：VSCode 扩展、DAP 服务器/适配器、CodeLLDB webview 或自定义视图、CodeLLDB 原生 Variables/Scopes 注入、完整 DWARF 变量/类型 DI、Mobius 表达式求值/Watch/Evaluate、List/Dict/Set 等容器值展开、`run` JIT 调试。

## Capabilities

### New Capabilities

- `debugger-service`: 定义 LLDB 插件提供给调试适配器/IDE 集成的结构化语言调试服务，包括语言帧、作用域、变量、值引用、class 字段展开、stop 内句柄生命周期和无副作用读取约束。

### Modified Capabilities

- （无）

## Impact

影响 LLDB Python 插件的公开 Python 服务接口与现有命令实现、运行时只读调试 ABI（新增成员值指针读取口）、运行时/LLDB 集成测试及调试文档。不改变语言语义、编译期调试 metadata schema、默认构建产物、`biu run` 的 JIT 路径或既有 `biu` 命令输出。
