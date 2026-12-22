# Proposal

## Why

阶段 2 的 LLDB 插件已经能查看帧/closure 中的词法变量，但 class 实例的成员变量（字段）仍不可见：`biu vars`/`biu print` 对 `Point` 实例只返回对象类型和地址摘要，`biu print p.x` 也不能解析成员。实例字段其实已是运行期 class 成员索引表和实例 body 槽的一部分，缺的是只读的调试读取口和插件命令。

## What Changes

- 在 `biu_rt` 的只读调试 ABI 上增加 class 实例数据成员读取：从实例的 `type` 解析出 class 的合并成员索引表，枚举/按名定位数据成员（排除方法和隐式的空 `__init__`），读取成员名、类型约束、归一化后的值和变量原始值指针。
- LLDB 插件注册 `biu members <name>`，列出当前选中 Mobius 帧中某个 class 实例变量的数据成员；扩展 `biu print <name>`，支持 `p.x` 形式读取一个数据成员。
- 成员读取保持只读、零 GC 分配、不改变 `ctx->exception`；对非 class 实例、缺失成员、非法索引等情况给出清晰错误。
- 增加运行时 C++ 测试、LLDB 集成测试，并更新调试插件、运行时调试接口和路线图文档。

本 change 建立在 `add-lldb-variable-inspection` 已实现的调试元数据、只读读取口和 LLDB 插件上；不改变编译期 metadata、默认构建、语言语义或已有 `biu vars`/`biu frames` 行为。

## Capabilities

### New Capabilities

- `debug-member-inspection`: 对 class 实例数据成员（字段）的只读 LLDB 查看能力，包括运行时成员读取 ABI、`biu print <name>.<member>` 与 `biu members <name>` 命令。

### Modified Capabilities

- （无）

## Impact

影响 `src/biu_rt/debug.h/.c` 的只读调试 ABI、`tools/lldb/biu_lldb.py` 的命令注册与变量解析、运行时/LLDB 测试及调试文档。不新增编译器 metadata，不改 class/对象布局，不修改目标程序状态。

本轮不包含：实例方法读取、class 对象上的类成员（classmethod / 嵌套类型）、module 成员枚举、成员链式路径（如 `p.child.x`）、表达式求值、变量写入，以及泛型类实例成员约束的完整类型实参消解。
