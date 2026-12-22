# Design

## Context

`biu build` 目前由 `CompileManager` 编译各 module，`compile()` 调用 `generateIR(...)` 后把 MLIR module 以默认打印选项存入 `CompileResult::mlir`；原生后端 `emitNativeObject` 再从该文本解析 module，依次经过 SCF→CF、CF→LLVM、Func→LLVM、ConvertToLLVM，最后翻译为 LLVM IR、生成 PIC 对象并由 `cc` 链接。

`generateIR` 默认已经为指令生成 `FileLineColLoc`、为函数生成 `DISubprogramAttr`（`DIEmissionKind::LineTablesOnly`），但 `moduleOp->print(os)` 默认不输出 Location 与 DI 元数据。原生后端重新解析的是被打印出来的文本，因此当前 `biu build` 的 `.o` 和最终 ELF 都没有 `.debug_line`，LLDB/GDB 只能看到符号和地址，不能按 `.biu` 源码行下断点。已有 DebugInfo 测试验证的是直接对 `generateIR` 结果调用 `translateModuleToLLVMIR` 的路径，没有覆盖“打印成文本 → 原生后端重新解析 → 降级/链接”的完整路径。

本次只解决原生 build 产物的行表；运行期变量结构、闭包、GC 值和 `run` 的 JIT 路径都不是本阶段的数据来源。

## Goals / Non-Goals

**Goals:**

- 让 `biu build -g` / `--debug-info` 生成带标准 DWARF 行表的原生 ELF，使 LLDB/GDB 可按用户 `.biu` 源文件行号设置断点并查看函数调用栈。
- 保持默认 `biu build`、`biu run`、语言语义、运行期 ABI 和现有构建输出约定不变。
- 用可自动验证的行表检查和至少一次真实调试器 smoke 验证整条链路。

**Non-Goals:**

- 不生成变量 DIE、类型 DIE、`DILexicalBlock` 或 DWARF 表达式；这些属于后续变量查看阶段。
- 不开发 LLDB Python 插件、不实现自定义 debugger、不提供 DAP/IDE 调试协议。
- 不改变 `biu run` 的 MLIR ExecutionEngine JIT 调试行为。
- 不要求为生成的启动 C 文件或 `libbiu_rt.so` 提供源码级行表；本阶段的行表目标仅是用户 `.biu` module。
- 不把所有本地依赖（如 LLDB）引入构建系统的硬依赖。

## Decisions

### 1. 行表调试信息作为显式 opt-in 构建选项

`biu build` 增加 `-g` / `--debug-info`，由 `cmdBuild` 传入 `CompileManager`。未提供时仍按当前方式打印 MLIR、生成对象和链接，不要求也不验证调试信息。选择 opt-in 而不是默认开启，是为了避免默认发布物增加体积、避免改变当前默认构建产物的内容契约，并让调试能力可独立验证。

备选方案：默认总是输出调试信息。实现更少一个参数，但会改变所有 build 产物的内容、增加体积，也与后续按需调试模式的演进不匹配。

### 2. 在编译阶段保留 MLIR 调试文本，而不是在原生后端重建

`CompileManager` 增加只读的调试信息开关；开启时，`compile()` 用 `mlir::OpPrintingFlags::enableDebugInfo()` 打印 `generateIR` 的结果，使 `CompileResult::mlir` 中的文本带上 Location 和 DI 元数据。`NativeModule::mlir` 继续复用这一文本，原生后端无需认识 AST 或调试开关。

这比把 `CompileResult` 改成保存原始 `ModuleOp`、或把 `AST` 重传给原生后端更小，也不改变现有 `CompileResult::mlir` 的文本接口。代价是调试构建的 MLIR 文本更大；这只发生在显式 `-g` 构建。

### 3. 原生降级显式保证 `llvm.func` 的调试作用域

`emitNativeObject` 在现有 `convert-to-llvm` 之后、仅在调试构建（`-g` / `--debug-info`）时增加 `LLVM::DIScopeForLLVMFuncOpPass`，把函数级 `DISubprogram` 作用域保留/重新 materialize 到 `llvm.func`，再执行 `translateModuleToLLVMIR` 和目标代码生成。该 pass 是 MLIR 的标准调试管线步骤，可避免 `func.func → llvm.func` 转换路径中丢失函数调试作用域而生成空行表。

实测该 pass 会为解析到的 MLIR 位置合成调试作用域：即使默认 `CompileResult::mlir`不含用户 DI，若无条件运行，默认构建也会得到以 `compiled.mlir` 为文件名的 `.debug_line`，违反默认构建保持既有行为。因此 `emitNativeObject` / `linkNativeExecutable` 接收 `CompileManager` 的调试开关，只有调试构建才运行此 pass；默认构建仍按原管线和无行表输出。

备选方案：只改 MLIR 打印选项，赌现有转换管线会保留全部元数据。已有测试没有覆盖完整 native 管线，不能接受这种未经证明的假设。

### 4. 调试构建只保留行级信息

本阶段继续使用 `DIEmissionKind::LineTablesOnly`，不生成变量、类型或作用域 DIE。`FileLineColLoc` 的源文件名、行号和列号已经提供了本次验收所需的行表输入；把变量信息留到后续阶段可以避免在这一个 change 同时改动运行时 ABI 和代码生成模型。

### 5. 不修改 `run` 的 JIT 路径

`run` 继续使用默认 `CompileManager` 构造方式，不读 `-g`，也不会把调试 MLIR 文本或 JIT 调试注册作为本阶段要求。JIT 的调试加载和临时代码生命周期是独立的后续工作；先让标准 ELF 的 build 产物可调试，减少变量。

### 6. 验证分两层

- 自动化：用 `readelf`/ELF 检查调试构建产物存在 `.debug_line` 且包含用户 `.biu` 源文件与行号；同时覆盖默认构建、依赖 module、运行等价和构建失败路径。
- 手工 smoke：用当前可用的 GDB 设置 `.biu:line` 断点并确认停下和调用栈；目标环境安装 LLDB 后执行等价检查。验证对象是 `biu build -g` 生成的 ELF，不是 `biu` 编译器进程本身。

## Risks / Trade-offs

- **调试元数据仍可能在 MLIR 打印或 LLVM 转换中丢失** → 在编译结果文本、LLVM IR 和最终 ELF 三处设置回归断言，且将 `DIScopeForLLVMFuncOpPass` 作为显式管线步骤。
- **行表只覆盖有实际代码的源码行** → 验收断点选在执行语句/函数入口等确定会生成指令的行，不要求注释、空行或纯语法节点可作为断点。
- **调试构建文本和产物变大** → 保持 opt-in；默认构建路径不开启。
- **外部调试器并非所有环境都有** → 自动化核心只依赖 ELF/行表检查；GDB/LLDB smoke 作为阶段验收步骤，不把特定调试器变成编译器运行期依赖。
- **后续变量查看需要新的调试 ABI** → 本阶段不承诺变量 DIE；路线文档将变量查看明确分为阶段 2，避免把行表实现误当成完整 debugger。
