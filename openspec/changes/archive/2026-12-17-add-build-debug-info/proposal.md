# Proposal

## Why

当前编译器已经在 `$IR` 和 MLIR 层生成源码位置与函数级调试元数据，但 `CompileResult::mlir` 以默认打印选项保存，随后原生后端从文本重新解析，位置和 `DISubprogram` 元数据在进入对象文件前丢失。结果是 `biu build` 的产物没有 DWARF 行表，LLDB 无法按 `.biu` 源码行设置断点，只能看地址和汇编。

调试支持的第一阶段需要先把这条路打通：让开发者可以用 LLDB 调试原生 `build` 产物，按 `.biu` 源码行停下来并查看调用栈。该阶段不实现变量查看或 LLDB 插件；这些能力依赖本阶段先建立的行表基础。

## What Changes

- `biu build` 增加 `-g` / `--debug-info` 选项，显式请求行级构建调试信息。
- 编译管理在调试构建时保留并传递 MLIR 的位置与函数级调试元数据，原生后端确保这些元数据经过 MLIR→LLVM→对象文件最终落到 ELF 的 DWARF 行表。
- 调试构建的 ELF MUST 能被 GDB/LLDB 按 `.biu` 源文件、行号设置断点，并能显示对应的函数与调用栈。
- 未提供 `-g` / `--debug-info` 时保持当前默认构建行为；`biu run` 的 JIT 路径不在本次改动范围内。
- 本阶段只交付行表，不生成变量 DIE、词法作用域树、类型 DI，也不包含 LLDB Python 插件。
- 增加构建产物行表验证测试，并更新 CLI、编译器和调试演进路线文档。

## Capabilities

### New Capabilities

- （无）

### Modified Capabilities

- `build-output`: 增加可选的 `-g` / `--debug-info` 构建模式，以及原生可执行文件中的 DWARF 行级调试信息要求；默认构建语义保持不变。

## Impact

影响 `biu build` CLI 选项、`CompileManager` 的调试元数据保留、原生对象/可执行文件生成管线、构建相关测试与文档。不修改语言语义、运行期 ABI、入口启动行为或 `biu run` 的 JIT 执行方式。
