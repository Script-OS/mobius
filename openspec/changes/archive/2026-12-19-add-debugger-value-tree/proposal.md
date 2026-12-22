# Proposal

## Why

`add-debugger-service` 已经建立了稳定的语言帧、作用域、变量和 user class 字段子值模型，但值树仍只覆盖用户 class 实例的数据成员。`builtin.List` / `builtin.Dict` / `builtin.Set`、`builtin.Str`、内部迭代器、函数/闭包/class 对象以及类型特化对象在结构化服务中仍是不可展开的摘要；泛型实参也没有出现在显示名中。这样，未来的 IDE/DAP 值视图仍无法呈现容器内容、closure 捕获、函数/类型对象结构和泛型类型实参，阶段 3 的“更完整的值树”仍是独立缺口。

## What Changes

- 扩展只读运行时调试 ABI，提供不依赖 DWARF 变量 DIE 的通用值子值读取：子值数量、名称、类型显示、值摘要和原始值指针；旧 `biu_debug_member_*` 接口继续保留。
- 扩展结构化调试服务的值树：
  - `builtin.List` / `builtin.Dict` / `builtin.Set` 按稳定顺序暴露元素/键值条目；
  - `builtin.Str` 暴露字符子值；
  - 内建迭代器暴露底层容器和当前位置；
  - 函数对象暴露定义点 closure（及绑定的 self）、closure 对象暴露捕获绑定和父 closure；
  - class 对象暴露 mixin 结构，类型特化对象暴露 raw 类型与类型实参；
  - 现有 user class 字段展开保持原有数据成员过滤规则。
- 值/类型显示保留类型特化实参（例如 `builtin.List<builtin.Int>`），并保持畸形或过深类型的安全降级。
- **BREAKING（仅文本显示）**：现有 `biu` 命令中类型特化值的 `type` 文本会增加泛型实参；变量名、可见变量集合、值摘要、成员枚举和错误语义不变。
- 扩展运行时、LLDB 插件、集成测试和调试文档；保持 stop 内引用生命周期、只读无 GC 与 CodeLLDB 加载兼容性。

本 change 不实现 Mobius 表达式求值/Watch、VSCode/DAP/CodeLLDB UI、原生 Variables/Scopes 注入、值写入、容器方法调用/用户代码执行或完整 DWARF 变量/类型 DI。

## Capabilities

### New Capabilities

- （无）

### Modified Capabilities

- `debugger-service`: 扩展值树子值模型（容器/字符串/迭代器、函数/闭包/class/类型特化、泛型实参），并调整 class 字段与现有命令兼容性要求。

## Impact

- 运行时：`src/biu_rt/debug.h` / `debug.c` 新增只读通用值子值 ABI；不分配 GC、不修改 `ctx->exception`、不改变默认构建产物。
- 插件：`tools/lldb/biu_lldb.py` 的引用表、`debug_children`、值/类型摘要与子值展开；`tools/lldb/README.md` 同步文档。
- 测试：`test/debug_inspection_test.cpp`（新 ABI、容器/字符串/迭代器/函数/类型结构、无副作用）和 `test/lldb_plugin_test.py`（服务值树、stop 引用生命周期、命令兼容性）。
- 文档：`docs/runtime/debug.md`、`docs/debugging.md`、`docs/debugging-codelldb.md`、`docs/PROJECT_OVERVIEW.md`。
- 归档前置：`add-debugger-service` 必须先归档，使其 delta 同步为 `debugger-service` 主 spec；本 change 的 spec delta 以该主 spec 为基线。`add-debugger-service` 当前仍为活动 change，因此本 change 的归档必须在它之后进行。
- 不影响语言语义、编译期调试 metadata schema、`biu run` JIT、函数/类运行时布局或现有命令的变量查找与错误路径。
