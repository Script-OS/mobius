# 调试支持演进路线（LLDB + 原生 build 产物 + Python 插件）

> 状态：**阶段 1、阶段 2 已实现；阶段 3 进行中**。阶段 1 已归档 OpenSpec change [add-build-debug-info](../openspec/changes/archive/2026-12-17-add-build-debug-info/proposal.md)；阶段 2 由 [add-lldb-variable-inspection](../openspec/changes/archive/2026-12-18-add-lldb-variable-inspection/proposal.md) 实现，成员扩展由 [add-lldb-member-inspection](../openspec/changes/archive/2026-12-18-add-lldb-member-inspection/proposal.md) 实现；阶段 3 的首个插件侧基础 change `add-debugger-service` 提供结构化 Python 调试服务并完成 CodeLLDB 1.12.1 评估，值树扩展 `add-debugger-value-tree` 在同一服务上增加通用只读值树与泛型实参显示。后续工作按 [debugging-codelldb.md](debugging-codelldb.md) 拆分为多个独立 change；VSCode 语言支持由 `add-vscode-language-support` 实现，VSCode 调试入口/CodeLLDB 插件加载由 `add-vscode-debug-session` 实现，语言调试视图最初由 `add-vscode-debug-ui` 以 CodeLLDB webview 实现，并由 `move-vscode-debug-ui-to-sidebar` 迁移为 Run and Debug 侧栏原生 TreeView（见 [tools/vscode/README.md](../tools/vscode/README.md)）。
> 目标不是自研一个调试器，而是让标准 LLDB 调试 `biu build` 产物，并用 LLDB Python 扩展补足语言层变量查看。

## 1. 路线目标与边界

调试能力按三个渐进阶段建设：

| 阶段 | 目标 | 主要交付 | 不在范围内 |
|---|---|---|---|
| 阶段 1 | 源码行断点与调用栈 | **已实现**：原生 build 产物中的 DWARF 行表、`biu build -g/--debug-info` | 变量 DIE、LLDB 插件、`run` JIT 调试 |
| 阶段 2 | 最小运行时变量查看 | **已实现**：调试 metadata、运行时只读 ABI、LLDB Python `biu vars` / `biu print` / `biu frames`、基础值格式化 | 原生 `frame variable`、完整表达式求值、DAP |
| 阶段 3 | 完整调试体验 | **进行中**：`add-debugger-service` 提供结构化 Python 调试服务并完成 CodeLLDB 1.12.1 评估；`add-debugger-value-tree` 扩展 List/Dict/Set/Str/迭代器/函数/closure/class/type_spec 值树与泛型实参显示；后续拆分为 Mobius 表达式求值、UI/DAP 适配等独立 change | 自研调试协议与进程控制 |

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
- 阶段 2 实现了 `biu build -g` 的调试检查 metadata（函数/作用域/帧槽位/debug 槽，[compile.md](compile.md) §11.7）、运行时只读 `biu_debug_*` ABI 与调试帧栈（[runtime/debug.md](runtime/debug.md)），以及 `tools/lldb/biu_lldb.py` 插件（`biu frames` / `biu vars` / `biu print` / `biu members`）。

### 2.2 关键缺口

- DWARF 仍没有变量 DIE、类型 DIE、`DILexicalBlock` 作用域树；LLDB 原生 `frame variable` 不会显示 Mobius 变量。阶段 2 的变量查看通过独立 metadata + 运行时 ABI + 插件命令实现，而不是 DWARF。
- 插件不是完整表达式求值器，不能求值任意 Mobius 表达式、修改变量或调用函数；变量查看对象是当前选中的 Mobius 帧。
- 成员查看只覆盖**用户 class 实例的数据成员（字段）**：不展开实例方法、class 对象类成员、module 成员、内建 class 实例内部槽位，也不支持多级成员路径。
- 阶段 2 的 closure 链按函数/模块级绑定展示，不承诺嵌套 closure 的完整逐块活跃性；builtin 默认导出变量不进入变量列表。
- CodeLLDB 1.12.1 评估确认：原生 Variables/Scopes/Watch 消费 LLDB 原生变量/表达式，不会显示 Mobius 帧、closure 或 `var_desc` 中的变量；原生调用栈也不会自动过滤运行期 C 帧。目前需要消费插件结构化服务，见 [debugging-codelldb.md](debugging-codelldb.md)。
- 调试检查 ABI 的当前上下文按单线程模型使用进程级状态；`biu run` 的 JIT 路径不启用阶段 2 的 metadata/帧登记（JIT 调试仍不在本路线中）。

## 3. 阶段 1：行级构建调试信息（已实现）

**目标**：`biu build -g` 生成的 ELF 能被 LLDB/GDB 按 `.biu` 源码行设置断点，并显示函数调用栈。

**实现状态**：`biu build -g` / `--debug-info` 已生成含用户 `.biu` `.debug_line` 的 ELF；自动化测试见 [cli_test.cpp](../test/cli_test.cpp) 的 `Cli.BuildDebugInfo*` 与 [compile_manager_test.cpp](../test/compile_manager_test.cpp) 的 `CompileManager.DebugInfoOptIn`。已用 GDB 与当前环境的 `lldb-20` 对调试构建产物在 `.biu` 源码行设置断点、查看调用栈并单步到下一源码行。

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

阶段 1 的具体行为契约见 `openspec/changes/archive/2026-12-17-add-build-debug-info/specs/build-output/spec.md`，设计见同 change 的 `design.md`，实施步骤见 `tasks.md`。

## 4. 阶段 2：最小运行时变量查看（已实现）

**目标**：在 LLDB 中暂停时，按名字查看当前作用域和调用栈中的 Mobius 变量，并正确展示基本运行时值。

**实现状态**：`add-lldb-variable-inspection` 已实现编译期调试检查 metadata、运行时只读 ABI、`tools/lldb/biu_lldb.py` 插件和 LLDB 集成测试；`add-lldb-member-inspection` 进一步增加用户 class 实例数据成员读取（`biu members` / `biu print p.x`）。设计细节：

- [compile.md](compile.md) §11.7：`biu build -g` 的 metadata schema、聚合与 `biu_debug_metadata` 嵌入；调试构建为带帧函数追加 debug 槽（保存 callee）；
- [runtime/debug.md](runtime/debug.md)：当前上下文登记、调试帧栈、只读 `biu_debug_*` ABI、`var_desc` 名称/类型/格式化约定；
- [tools/lldb/README.md](../tools/lldb/README.md)：插件加载、命令和错误说明。

**交付能力**：

- `biu build -g` 的 ELF 自包含函数/作用域/帧槽位/debug 槽 metadata；默认构建不包含；
- 运行时通过只读 ABI 读取当前/父帧、自身 closure、定义点 closure（module init 入口预分配完整模块 closure，调试槽仍实时解析当前 module closure）、closure 链与 `var_desc`，并读取用户 class 实例的数据成员；格式化 `None`、任意精度 `builtin.Int` 十进制、带转义的 `builtin.Str`，其他值回退到类型/地址摘要；
- LLDB 插件命令：
  - `biu frames`：当前线程的语言层调用帧（过滤运行期 C 帧）；
  - `biu vars`：当前选中的 Mobius 帧在暂停源码位置的可见帧变量和 closure 链绑定；
  - `biu print <name>`：按 Mobius 词法遮蔽顺序解析并显示一个变量，或按 `p.x` 读取用户 class 实例的数据成员；
  - `biu members <name>`：枚举用户 class 实例的数据成员；
- 支持在 LLDB 中选择外层 Mobius 帧后查看该帧变量；同名变量按内层优先显示不重复的可见绑定。

**使用**：

```text
$ biu build demo.biu -g -o demo
$ lldb-20 ./demo
(lldb) command script import /path/to/tools/lldb/biu_lldb.py
(lldb) breakpoint set --file demo.biu --line 8
(lldb) run
(lldb) biu frames
(lldb) biu vars
(lldb) biu print captured
```

先用 `biu frames` 确认可用帧；要检查外层帧，先选中它再执行 `biu vars` / `biu print`。插件只依赖稳定的 LLDB Python API（当前验证使用 `lldb-20`），不安装共享库，也不会自动修改目标或断点。

**验证**：

- 编译器：`CompileManager.DebugInspectionMetadata`（入口/依赖、嵌套作用域、默认关闭）与 `Cli.BuildDebugInspectionMetadata`（ELF 符号对照）；
- 运行时：`test/debug_inspection_test.cpp` 的 `DebugInspection.*` 七个用例（上下文、帧/closures、module closure 实时解析、预分配模块 closure、实例成员、成员值指针、格式化、无副作用）；
- LLDB 端到端：`test/lldb_plugin_test.py`（CTest `lldb_plugin_test`）覆盖命令加载、局部/闭包/模块变量（含预分配模块 closure、初始化前空槽隐藏与函数帧中的后置模块绑定）、类实例成员（继承/`None`/函数值/方法排除/错误路径）、遮蔽、非活动作用域、外层所选帧、依赖 module metadata、默认构建/无进程/非 Mobius 帧错误路径，以及结构化 Python 服务的语言帧/作用域/变量/选中帧/嵌套 class 展开/旧引用失效；
- CodeLLDB 手工验证：1.12.1 + VSCode 1.143.1 的 `initCommands` 加载、源码断点、`biu` 命令、Python 服务调用和原生 Variables/Scopes 限制记录在 [debugging-codelldb.md](debugging-codelldb.md)。

阶段 2 仍然**不承诺**：

- LLDB 原生 `frame variable` 自动显示 Mobius 变量；
- 完整 Mobius 表达式求值、修改变量或调用函数；
- 实例方法、class 对象类成员、module 成员、内建 class 内部槽位、多级成员路径（`p.child.x`）或成员写入；
- 完整类型/泛型/闭包变量（特别是嵌套 block 的逐行 closure 活跃性）和 builtin 默认导出变量的全部边界；
- `run` JIT 中的相同能力；DAP/IDE 集成属于阶段 3。

## 5. 阶段 3：完整调试体验（进行中，多 change）

**目标**：让 Mobius 调试体验接近原生语言：原生变量面板、作用域、单步进入/跳过、表达式求值和 IDE 集成。

**已完成的第一步**：`add-debugger-service` 在 LLDB 插件中增加传输中立的 Python 调试服务（`debug_frames` / `debug_scopes` / `debug_variables` / `debug_children`、独立服务版本和 stop 内引用生命周期），新增只读成员值指针 ABI，并让现有 `biu` 命令复用同一服务。它还完成了 CodeLLDB 1.12.1 + VSCode 1.143.1 的 `initCommands` 加载与限制评估，记录在 [debugging-codelldb.md](debugging-codelldb.md)：CodeLLDB 可以作为执行控制/DAP 宿主，但其原生 Variables/Scopes/Watch 不会显示 Mobius 变量。

**值树扩展**：`add-debugger-value-tree` 在同一服务上增加通用只读子值 ABI 与值树，覆盖 List/Dict/Set/Str、内建迭代器、函数/closure、class 对象和 type_spec；类型/值显示保留泛型实参，读取仍保持 stop 引用生命周期、只读无 GC 与 CodeLLDB 加载兼容性。`biu members` / `biu print p.x` 继续走 class-only 成员路径，结构化服务可提供更完整的子值树。

**VSCode 语言支持、调试入口与语言调试视图**：`add-vscode-language-support` 提供 `tools/vscode` 扩展（语言 ID `mobius`、`.biu`、TextMate grammar/language configuration、`biu ls` 客户端、`mobius.compilerPath`、构建/运行/重启命令），语言支持保持 CodeLLDB 可选。`add-vscode-debug-session` 在同一扩展中增加 CodeLLDB `lldb` 配置 provider（`sourceLanguages` 含 `mobius` 时自动注入随包 `biu_lldb.py`、默认 `expressions: python`、保留用户 `initCommands`/`postRunCommands`/显式 `expressions`，非 Mobius 配置不变）、`mobius.lldb.pluginPath`、随包插件资源与 `Mobius: Debug Current File`（保存、`-g` 专用构建到扩展 storage、启动调试会话）。`add-vscode-debug-ui` 最初用 CodeLLDB webview 提供语言视图；`move-vscode-debug-ui-to-sidebar` 已将其迁移为 Run and Debug 侧栏中的原生 TreeView `Mobius`：语言帧（隐藏运行期 C 帧）、Locals/Closure、外层帧选择、按需值树、stop/continue 生命周期、运行/无帧/服务错误状态和 `mobius.debug.showLanguageView` 自动显示/聚焦开关；扩展通过 DAP 显式 `/py` 调用只读桥接 `biu_codelldb_ui.py`，不再提供 `biu ui` 命令或编辑器区 webview。该视图只读，复用现有结构化服务，不影响 CodeLLDB 原生 Variables/Scopes/Watch，不实现自定义 DAP 或 Mobius 表达式求值。`enable-vscode-add-configuration-templates` 将语言服务器改为按需启动：仅打开或编辑 `launch.json`（含 Add Configuration）不会启动 `biu ls`；已有或打开 `.biu` 时启动，`Mobius: Restart Language Server` 可在没有 `.biu` 时显式启动/重启。

**调试 launch 模板**：`add-vscode-launch-templates` 增加 `Mobius: Debug File` / `Mobius: Debug Package` 两套 `launch.json` 模板。新建 `launch.json` 选择 CodeLLDB 时只生成 CodeLLDB 自己的启动配置；扩展不再提供 Mobius initial 模板选择或追加 Mobius 配置。Mobius 模板通过 Add Configuration 按钮或 `launch.json` JSON 补全添加；两种入口的 suggestions 都直接显示 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个条目，选择后直接插入合法 JSONC 配置，不再显示 File/Package 选择器，也不再提供聚合的 `Mobius` 条目。Add Configuration 按钮触发同一 JSON suggestion，扩展通过 `onCommand:debug.addConfiguration` 激活，未激活时也可使用；普通 Ctrl+Space 补全仍需扩展已激活，未新增 `onLanguage:jsonc` 或 `workspaceContains` 宽泛激活。扩展不覆盖 CodeLLDB 的 `lldb` snippets/dynamic provider，也不新增调试类型。模板的 `program` 在启动前表示构建入口，provider 在变量替换后执行 `-g` 调试构建并把 `program` 替换为扩展 storage 产物；指向已有可执行文件的手动配置不重建。详见 [tools/vscode/README.md](../tools/vscode/README.md) 与 [debugging-codelldb.md](debugging-codelldb.md)。

**后续独立 change**：

1. **Mobius 表达式求值**：解析并求值变量引用、成员路径、字面量、运算符和函数调用，供 Watch/Evaluate、条件断点或语言专用输入框使用；不能复用 CodeLLDB 的 C++/Python 求值器；
2. **原生面板注入/自定义 DAP（可选后续）**：当前已由 Run and Debug 侧栏原生 TreeView 提供 `Mobius` 语言视图；若进一步要求 Mobius 数据进入 CodeLLDB 原生 Variables/Scopes/Watch，仍需原生变量物化/完整 DWARF DI，自定义 DAP 适配器也仍可作为独立后续方向；
3. **可选的原生栈过滤/线程扩展**：界面层消费语言帧或自有栈视图，避免直接显示运行期 C 帧。

阶段 3 是独立的大工程，已拆分为上述多个 change，不再按“单个完整调试器 change”规划；每个 change 都应有独立 proposal、spec、验证和归档。

## 6. 关键决策

1. **先 build，后 run**：原生 ELF 的调试加载、断点和栈展开是标准路径；JIT 的调试注册、临时代码生命周期和地址映射是独立复杂度。
2. **先用 LLDB，Python 插件优先**：LLDB 负责执行控制，Python 插件负责语言值展示和自定义命令；C++ language plugin 留到需要原生表达式/变量支持时再评估。
3. **标准行表优先于自定义协议**：阶段 1 不发明调试协议，直接产出 LLDB/GDB 可读的 DWARF 行表。
4. **阶段隔离**：阶段 1 不引入变量 ABI，阶段 2 不承诺原生 `frame variable`，阶段 3 再决定完整 DI/语言插件方案。
5. **默认构建不承担调试负担**：调试信息由显式构建选项启用；运行期不依赖调试器或调试库。
6. **阶段 2 的自定义调试契约不依赖 DWARF 变量 DI**：编译器 metadata 只记录函数/作用域/槽位；变量身份、类型和值来自运行期 `var_desc`，metadata 自包含嵌入 ELF（不依赖 sidecar）。这样不必编造与 GC 帧布局不一致的 DWARF variable DIE，也避免在编译期复制类型渲染。
7. **父帧回溯由调试帧栈提供**：运行期 `frame[0]` 是「调用方 → 更内层」方向的下一帧，当前帧不保存父指针；调试构建在帧入口登记、出口弹出 `(ctx, frame)` 调试帧栈。它只在 `-g` 构建由生成代码登记，栈中帧仍由底部 pin 帧的 next 链保持 GC 可达。额外 debug 槽（保存 callee）同样只存在于调试构建。

## 7. 验证策略

- **阶段 1 自动化**：ELF 行表存在性、源文件/行号映射、依赖 module 行表、默认构建不生成调试信息的回归、调试构建运行等价。
- **阶段 1 手工**：GDB 和当前环境可用的 `lldb-20` 按 `.biu:line` 下断点、单步、查看 `bt`；确认不是 `biu` 编译器进程被调试。
- **阶段 2 自动化**：`CompileManager.DebugInspectionMetadata`、`Cli.BuildDebugInspectionMetadata` 检查 metadata 解析/嵌入；`DebugInspection.*` 检查运行时 ABI/格式化/GC 无分配；`lldb_plugin_test`（CTest）驱动 `lldb-20` 覆盖命令、变量/闭包/作用域/外层帧/依赖与错误路径。
- **阶段 3 自动化**：以行为测试（变量/表达式/断点语义）为主，而不只断言生成的 DI 结构。

当前环境可用 `/usr/bin/lldb-20`（以及 `lldb-dap-20`）；阶段 2 集成测试通过 `find_program` 发现 LLDB，找不到时由 CMake 跳过测试注册。没有 LLDB 时，编译器的 metadata/符号测试与运行时的 C++ 测试仍可独立运行。

## 8. 风险与待决问题

- **行表可能只有部分源码行有对应指令**：验收断点选择明确的执行语句，不要求注释/空行可断。
- **变量查看对运行期布局的影响已受控**：阶段 2 的额外 debug 槽（保存 callee）、调试帧栈和调试登记调用只在 `-g` 构建出现；默认构建不改帧布局、不产生 metadata、不生成额外调用。调试读取口保持纯查询；插件调用读取口不改变程序语义。
- **当前上下文/调试帧栈是单线程模型**：当前运行期使用进程级上下文指针。未来运行期支持多线程时，应改为线程局部/按线程隔离的调试状态，并补充并发测试。
- **帧映射依赖调试帧登记与 LLDB 栈顺序一致**：生成函数在入口登记调试帧；若在帧登记前暂停、或使用与当前构建不匹配的 metadata，插件会报映射错误。阶段 3 若需要更强定位，可引入显式运行时帧 ID。
- **closure 变量的逐行活跃性仍不完整**：阶段 2 的帧局部变量按源码作用域过滤，closure 链变量按函数/模块级绑定展示；嵌套 block 内捕获变量的逐行存活时间留待后续语义/调试能力完善。
- **LLDB 版本差异**：插件只依赖稳定的 LLDB Python API 子集，当前以 `lldb-20` 做集成测试；不同 LLDB 版本需要扩展测试矩阵。
- **CodeLLDB 原生 Variables/Scopes/Watch 不显示 Mobius 变量**：1.12.1 验证中原生 Local/Static/Global 作用域为空，原生调用栈仍含运行期 C 帧；界面层必须消费插件结构化服务或另行实现原生变量物化/完整 DI，见 [debugging-codelldb.md](debugging-codelldb.md)。
- **未来若要完整 DWARF 变量 DI**：需要重新评估 GC 栈帧和槽位地址稳定性，并作为独立 change 设计。
