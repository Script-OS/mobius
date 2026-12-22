# Proposal

## Why

同一 `runtime_ctx` 内的 builtin 模块是类型锚点（`Any` / `Int` 等）和全部 builtin 对象身份的基础。当前启动阶段会构造一个 builtin module 并写入 `ctx->builtins`，但没有把这个实例登记进 `moduleCache`；后续 `import builtin` / `from builtin import ...` 缓存未命中时会再次构造 builtin module、重新执行 builtin init，并覆盖 `ctx->builtins`。因此同一个 `ctx` 中可能并存两个 builtin 实例，函数/类在定义点保存的类型锚点与 import 后得到的内容不再具有同一身份。模块 closure 快照修复之后，这成为“先定义函数，再 import builtin”程序仍然失败的剩余根因。

## What Changes

- 将 `ctx->builtins` 定义为当前 `runtime_ctx` 唯一权威的 builtin module 指针。已有合法 builtin 时，根模块的 `biu_import(ctx, NULL, "builtin", ...)` MUST 直接返回该实例，不创建新的 module 对象，也不重新执行 builtin init。
- 尚未建立 builtin 的上下文仍保持首次 import 的既有构造路径：创建并初始化一次 builtin，设置 `ctx->builtins`，之后所有 import 复用同一实例。非 builtin 模块的 import / moduleCache 语义不变。
- 在 `moduleCache` 可用时，把 canonical builtin 同步到根名 `builtin` 的缓存条目，确保缓存查询不会观察到第二个 builtin 实例；缓存不可用时仍必须返回 `ctx->builtins`，不能降级为新建对象。
- 若 `ctx->builtins` 非空但指向的对象不是合法 builtin module，则 builtin import MUST 报错，不得静默创建新实例来替代损坏的锚点。
- 增加运行期、JIT、原生 `biu build` 与 `biu run` 回归测试，覆盖后置 builtin import 的类型锚点稳定性、单实例/只初始化一次、缓存同步和错误路径；同步更新 builtin、import、moduleCache 与运行时文档。

本 change 不修改 builtin 的内容集合/布局、类型系统判定规则、语言语法、`builtin` 保留名策略或普通用户模块的导入缓存行为。

## Capabilities

### New Capabilities
- `builtin-module-identity`: 规定每个 `runtime_ctx` 只有一个 canonical builtin module，以及 builtin import、`ctx->builtins` 锚点和 moduleCache 之间的一致性。

### Modified Capabilities
- （无）

## Impact

- 运行时：`src/biu_rt/ops.c` / `ops.h` 的 builtin import 分支与契约说明，`src/biu_rt/module_cache.h` 的缓存身份约束；不改动 builtin 内容构造本身。
- 编译器与代码生成：无需改变生成语法或符号；`import builtin` / `from builtin import ...` 生成的既有 `biu_import` 调用将解析到同一 builtin 实例。
- 测试：`test/ops_test.cpp`、`test/import_test.cpp`、`test/def_test.cpp`、`test/cli_test.cpp` 等需新增/收紧 builtin 单实例与后置 import 回归；既有 import、builtin、moduleCache、JIT 与原生测试必须保持通过。
- 文档：`docs/runtime/runtime.md`、`docs/runtime/call.md`、`docs/builtin.md`、`docs/grammar/import.md` 及 `docs/roadmap.md` 等需同步 canonical builtin 与缓存同步语义。
