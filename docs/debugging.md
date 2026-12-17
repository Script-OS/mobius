# 调试支持演进路线（LLDB + 原生 build 产物 + Python 插件）

> 状态：**阶段 1 已实现**（`biu build -g` / `--debug-info`），由 OpenSpec change [add-build-debug-info](../openspec/changes/add-build-debug-info/proposal.md) 记录；阶段 2、3 尚未创建 change。  
> 目标不是自研一个调试器，而是让标准 LLDB 调试 `biu build` 产物，并用 LLDB Python 扩展补足语言层变量查看。

## 1. 路线目标与边界

调试能力按三个渐进阶段建设：

| 阶段 | 目标 | 主要交付 | 不在范围内 |
|---|---|---|---|
| 阶段 1 | 源码行断点与调用栈 | **已实现**：原生 build 产物中的 DWARF 行表、`biu build -g/--debug-info` | 变量 DIE、LLDB 插件、`run` JIT 调试 |
| 阶段 2 | 最小运行时变量查看 | 调试元数据/ABI、LLDB Python 命令与值格式化 | 原生 `frame variable`、完整表达式求值、DAP |
| 阶段 3 | 完整调试体验 | LLDB 原生变量/作用域/类型支持或语言插件、表达式求值、IDE/DAP 集成 | 自研调试协议与进程控制 |

整体选择：

- **调试对象优先是 `biu build` 的原生 ELF**，不是 `biu run` 的 MLIR JIT；
- **执行控制交给 LLDB**（断点、暂停、单步、调用栈、线程、信号）；
- **语言相关补足优先用 LLDB Python 插件**，而不是自研 debugger 或 C++ language plugin；
- **先打通标准 DWARF 行表，再增加自定义调试 ABI 和变量查看**。

## 2. 当前基础与缺口

### 2.1 已有基础

- 编译器为 `$IR` 指令生成 `FileLineColLoc`，为函数生成 `DISubprogramAttr`，并使用 `DIEmissionKind::LineTablesOnly`；文档见 [compile.md](compile.md) §11。
- `generateIR` 默认生成调试信息，函数和指令带源码位置；已有 `[DebugInfo]` 测试覆盖到 LLVM IR 的 `!dbg`/`!DILocation`。
- `biu build` 已有完整原生链路：MLIR → LLVM → PIC 对象 → `cc` 链接 `libbiu_rt.so`，见 [compile.md](compile.md) §7/§8。
- 运行时变量实际保存为帧/闭包槽中的 `var_desc`（名字、类型约束、值），见 [runtime/layout.md](runtime/layout.md)；这为阶段 2 的变量查看提供了数据基础。

### 2.2 关键缺口

- 阶段 1 前：`CompileManager::compile` 用默认 MLIR 打印选项保存 `CompileResult::mlir`，Location/DI 元数据不进入文本，原生后端重新解析后无法生成 `.debug_line`；当前 `biu build -g` 已通过保留调试文本并在原生后端 materialize `llvm.func` 调试作用域补齐这条路径（[compile.md](compile.md) §11）。
- 阶段 1 后：默认 `biu build` 仍不生成 `.debug_line`；LLDB/GDB 调试应使用 `-g` / `--debug-info` 构建。
- 没有变量 DIE、类型 DIE、`DILexicalBlock` 作用域树，也没有“源码位置 → 帧/闭包槽位”的调试映射。
- 运行时没有供调试器读取当前帧、枚举 `var_desc` 的调试 ABI；值本身是 GC 管理的 tagged pointer。
- `run` 的 JIT 路径没有为本路线提供行表/变量能力；本路线不把它作为第一阶段目标。

## 3. 阶段 1：行级构建调试信息（已实现）

**目标**：`biu build -g` 生成的 ELF 能被 LLDB/GDB 按 `.biu` 源码行设置断点，并显示函数调用栈。

**实现状态**：`biu build -g` / `--debug-info` 已生成含用户 `.biu` `.debug_line` 的 ELF；自动化测试见 [cli_test.cpp](../test/cli_test.cpp) 的 `Cli.BuildDebugInfo*` 与 [compile_manager_test.cpp](../test/compile_manager_test.cpp) 的 `CompileManager.DebugInfoOptIn`。已用 GDB 对调试构建产物在 `.biu` 源码行设置断点、查看 `bt` 并单步到下一源码行；当前环境未安装 LLDB，LLDB 等价检查待在可用环境执行。

范围：

- 新增 `biu build -g` / `--debug-info` 选项；
- 编译阶段保留 MLIR Location/DI 文本，原生后端保证 `llvm.func` 调试作用域进入最终对象和 ELF；
- 产物包含覆盖入口及可达用户 module 的标准 DWARF 行表；
- 默认构建、`biu run`、运行期行为和现有输出约定不变；
- 自动化验证行表，另做 GDB/LLDB 手工断点 smoke。

非目标：

- 变量/类型/作用域 DIE；
- LLDB Python 插件；
- `run` 的 JIT 调试；
- 启动 C 或 `libbiu_rt.so` 的源码级行表；
- 提供 DAP 或 IDE 插件。

**退出条件**：

1. `biu build -g` 产物含 `.debug_line`，`readelf --debug-dump=decodedline` 能看到 `.biu` 源文件与预期行号；
2. 调试器可在 `.biu` 的可执行源码行断下，并显示对应函数/调用栈；
3. 默认构建不依赖调试信息，产物运行语义与退出码不变；
4. 全量测试和 `openspec validate --strict` 通过。

阶段 1 的具体行为契约见 `openspec/changes/add-build-debug-info/specs/build-output/spec.md`，设计见同 change 的 `design.md`，实施步骤见 `tasks.md`。

## 4. 阶段 2：最小运行时变量查看

**目标**：在 LLDB 中暂停时，能按名字查看当前作用域和调用栈中的 Mobius 变量，并正确展示基本运行时值。

建议范围：

- 编译期生成“函数/源码位置 → 作用域 → 槽位 → 变量名/类型”的最小调试元数据；
- 调试模式下运行时提供当前 `runtime_ctx` / 当前帧/闭包链的读取入口，或提供线程局部调试指针；
- LLDB Python 插件：
  - `biu vars`：列出当前帧/作用域变量；
  - `biu print <name>`：按变量名查看值；
  - `biu frames`：查看语言层调用帧；
  - 为 `builtin.Int`、`builtin.Str`、GC tagged pointer 等注册基础 pretty-printer；
- 仍然以 LLDB 的行表和断点控制为主，插件只补充语言语义。

阶段 2 的关键前置条件是阶段 1 的行表和当前断点位置已经稳定。它**不承诺**：

- LLDB 原生 `frame variable` 自动显示 Mobius 变量；
- 完整 Mobius 表达式求值；
- 完整类型/泛型/闭包变量的所有边界情况；
- `run` JIT 中的相同能力。

阶段 2 适合在实现前单独调用 OpenSpec propose；不要在阶段 1 的 change 中提前引入变量 ABI 和插件行为。

## 5. 阶段 3：完整调试体验

**目标**：让 Mobius 调试体验接近原生语言：原生变量面板、作用域、单步进入/跳过、表达式求值和 IDE 集成。

可能的技术路线（实现前需要再次评估）：

- 生成完整的变量/类型/词法块 DWARF DI，配合 LLDB 原生变量和表达式能力；或
- 保留自定义方式，提供 LLDB language plugin / DAP 适配器，并把 Mobius 表达式解释器接入调试器；
- 若变量布局与 DWARF 可表达性冲突，可能需要调试专用代码生成模式，或评估独立的调试执行后端。

阶段 3 是独立的大工程，应拆成多个 change；不应把“完整 debugger”与阶段 1 的行表打包。

## 6. 关键决策

1. **先 build，后 run**：原生 ELF 的调试加载、断点和栈展开是标准路径；JIT 的调试注册、临时代码生命周期和地址映射是独立复杂度。
2. **先用 LLDB，Python 插件优先**：LLDB 负责执行控制，Python 插件负责语言值展示和自定义命令；C++ language plugin 留到需要原生表达式/变量支持时再评估。
3. **标准行表优先于自定义协议**：阶段 1 不发明调试协议，直接产出 LLDB/GDB 可读的 DWARF 行表。
4. **阶段隔离**：阶段 1 不引入变量 ABI，阶段 2 不承诺原生 `frame variable`，阶段 3 再决定完整 DI/语言插件方案。
5. **默认构建不承担调试负担**：调试信息由显式构建选项启用；运行期不依赖调试器或调试库。

## 7. 验证策略

- **阶段 1 自动化**：ELF 行表存在性、源文件/行号映射、依赖 module 行表、默认构建不生成调试信息的回归、调试构建运行等价。
- **阶段 1 手工**：GDB（当前环境可用）和 LLDB（安装后）按 `.biu:line` 下断点、单步、查看 `bt`；确认不是 `biu` 编译器进程被调试。
- **阶段 2 自动化**：LLDB Python 插件命令输出、变量元数据解析、基本值格式化；避免把特定 LLDB Python 版本细节固化到编译器测试。
- **阶段 3 自动化**：以行为测试（变量/表达式/断点语义）为主，而不只断言生成的 DI 结构。

当前环境 PATH 中未发现 `lldb`（有 GDB）。阶段 1 可以用 GDB 和 `readelf` 验证标准行表；LLDB 端到端验收需要先安装可用的 LLDB。此环境差异不改变路线：调试信息格式和行为仍以 LLDB 为目标，GDB/标准 ELF 检查作为可重复的替代验证。

## 8. 风险与待决问题

- **行表可能只有部分源码行有对应指令**：验收断点选择明确的执行语句，不要求注释/空行可断。
- **变量查看可能迫使运行期 ABI 改变**：阶段 2 先做只读调试读取，尽量不影响正常执行布局；若必须新增调试指针，采用 opt-in 调试模式并增加并发/GC 约束测试。
- **LLDB 版本差异**：插件只依赖稳定的 LLDB Python API 子集；具体版本支持在阶段 2 实施前确认。
- **未来若要完整 DWARF 变量 DI**：需要重新评估 GC 栈帧和槽位地址稳定性，阶段 3 前应单独做设计。
