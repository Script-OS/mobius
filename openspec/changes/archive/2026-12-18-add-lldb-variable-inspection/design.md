# Design

## Context

阶段 1 已让 `biu build -g` 的 ELF 带 `.biu` 源码行表，LLDB 可以停在源码行并查看调用栈；`debug-inspection` 的动机见 proposal.md。

变量并不在 DWARF local variable 中：运行时帧槽和 closure 中存放 `var_desc`（名字、类型约束、值），类型/值由运行期类型系统维护。当前帧的 `frame[BIU_FRAME_CLOSURE]` 只有在函数拥有自己的 closure 时才非空；没有自身 closure 的函数，其定义点 closure 只存在于被调用时的 `callee` 中，而普通帧本身不保存 `callee`（调试构建额外登记，见 §4）。因此仅靠当前帧布局无法稳定读取模块级/外层闭包变量。

现有 `LexicalScope` 在生成期知道每个函数引用的 frame/closure 槽位，但不会输出给外部。当前仓库已支持 `lldb-20`，也支持从普通 Python/Lldb 脚本中调用导出的运行时符号；调试构建的路由仍是 `biu build -g` 的原生 ELF，不是 `biu run` 的 JIT。

## Goals / Non-Goals

**Goals:**

- 为 `-g` 调试构建提供函数、源码作用域、帧变量槽位与 debug 槽（保存 callee）的版本化元数据，并嵌入可执行文件。
- 让运行时以只读方式暴露当前/父帧、闭合链和 `var_desc`，支持按名/按作用域查看变量及基础值格式化。
- 提供可加载的 LLDB Python 插件，实现 `biu vars`、`biu print <name>`、`biu frames`，并能处理选中的外层 Mobius 帧。
- 为 metadata、runtime 和 LLDB 插件建立自动化与手工验证。

**Non-Goals:**

- 不生成 DWARF 变量/类型/词法块 DIE，不追求 LLDB 原生 `frame variable`。
- 不实现 Mobius 表达式求值、调用函数/修改变量、DAP/IDE 协议。
- 不调试 `biu run` 的 JIT；不提供 builtin 默认导出变量解析。
- 不承诺所有嵌套 closure 的精确逐行活跃性；帧局部变量按词法作用域筛选，closure 链按函数/模块绑定展示。
- 不要求启动 C 文件或 `libbiu_rt.so` 自身提供源码级行表；调试插槽/读取口不改变正常执行路径的语义。
- 不注册依赖原生变量类型的 LLDB `SBTypeSummary`/native formatter；变量值格式化通过插件命令和运行时只读读取口完成。原生 `frame variable` 与原生类型/表达式支持属于阶段 3。

## Decisions

### 1. 只在调试构建加入 metadata 和额外帧槽

复用 `CompileManager` 的 `emitDebugInfo` 开关。开启时，代码生成使用一个可选的调试 metadata collector，并在每个带帧函数中增加一个隐藏的 debug 帧槽（保存 callee）；关闭时既不收集 metadata，也不改变帧布局或生成调用。这样默认构建和 `biu run` 不变。

备选方案：始终增加 debug 槽。会改变所有构建的帧容量、运行期开销和生成代码，不符合“debug opt-in”的既有策略。

### 2. metadata 只存“函数/作用域/槽位”，变量身份来自 var_desc

metadata 以版本化 JSON 表示，至少包含：

- 每个带 Mobius 帧的生成函数：链接符号、`debugClosureSlot`（帧槽位偏移）、若干作用域。
- 每个作用域：父作用域、源码起止位置、该作用域绑定的帧变量槽位列表。

变量名、类型和值由运行时 `var_desc` 提供，不在 metadata 中复制。这样不需要在编译期渲染类型表达式，也避免同一变量在编译期/运行期出现两份类型文本；metadata 只负责把源码位置和运行期槽位连起来。

备选方案：把变量名/源类型字符串也写入 metadata。会增加编译期收集面积，且类型约束的语义仍以运行期对象为准；本轮不采用。

### 3. metadata 以可执行文件内的字符串符号嵌入

`CompileManager` 在调试编译时收集每模块 metadata，`CompileResult` 携带它，`NativeModule` 传给原生后端。链接阶段将所有可达 module 的 metadata 聚合成一个带版本号的 JSON 文档，生成一个 C 字符串对象（符号名 `biu_debug_metadata`）并随启动/模块对象一起链接到 ELF。

LLDB 插件通过目标符号解析找到该符号，再用 LLDB 的进程内存读取 API 读取 NUL 结尾的 JSON。metadata 因此自包含在可执行文件内，不要求 sidecar 文件，也不会因移动可执行文件而失配。

备选方案：旁路 JSON 文件更容易实现，但引入第二个需要同步移动/清理的产物；自定义 ELF section 需要额外的对象文件生成与读取路径。本阶段选字符串符号。

### 4. 用额外帧槽保存 callee 以解析定义点 closure

调试构建中，每个帧在现有全部帧变量和隐藏求值槽之后追加一个隐藏槽，保存该帧的 **callee**（函数/类/模块/函数描述对象等 GC 对象）。生成函数入口在 `biu_frame_enter` 之后调用一个只读路径上的 debug 登记函数，把 callee 写入该槽。插件读取定义点 closure 时再通过 `biu_callee_closure(ctx, callee)` 实时解析。

不保存 closure 快照的原因：module init 帧的 callee 是 module 对象，模块级每个 `let` / `const` / `import` 都会重建并替换 `module.body[1]`。入口时缓存 closure 会看不到后续定义的模块变量；保存 callee 则每次读取当前模块 closure。普通函数/类/函数描述对象的 closure 在定义点后稳定，实时解析结果与快照一致。这个槽位于 frame tuple 中，会被 GC 正常遍历，不需要把裸指针放进一个 GC 不知道的调试栈。

插件从 metadata 取 `debugClosureSlot` 后读取该槽。closure 链的使用规则：

- 若 `frame[BIU_FRAME_CLOSURE]` 非空，它是当前函数自己的 closure；它的父链继续到定义点 closure。
- 若它为空，直接从定义点 closure 开始读取外层/模块 closure 变量。

该设计解决“没有自己 closure 的函数无法从帧访问模块级变量”的问题，同时不改变语言层 closure 语义。

父帧回溯另需一个**只存 frame 指针、不存 closure 指针**的调试帧栈：运行期 `frame[0]` 的方向是调用方→更内层被调用方，当前帧自身没有父指针；`biu_debug_frame_enter`/`biu_debug_frame_leave` 成对登记/弹出 frame，插件才能从当前帧或选中的外层帧向外回溯。该栈不承担 GC 根职责，活动帧仍由底部 pin 帧的 next 链保持可达；callee 仍放在 frame tuple 的 debug 槽中。

备选方案：把定义点 closure 指针放进单独的 debug frame 栈。closure 指针必须参与 GC 根管理，且 module closure 会被替换；保存 callee 在 frame 槽中同时满足 GC 与动态更新，复杂度也更低。

### 5. 运行时提供只读、无错误的调试读取口

`libbiu_rt` 增加一小族导出的 C ABI（名称以 `biu_debug_` 前缀）供插件读取：

- 当前帧与父帧链；
- 当前帧 closure 和定义点 closure；
- closure 父链、closure 变量槽数/槽描述；
- 帧变量槽的 `var_desc`；
- `var_desc` 的名字、类型、格式化值。

运行时在进入用户入口前保存当前 `runtime_ctx` 指针，退出时清除；读取函数通过该上下文取当前帧。当前运行时是单线程模型，本阶段按这一前提实现，不引入线程局部状态；未来若运行期支持多线程，再将该指针改为线程局部并补并发测试。

读取函数必须使用纯查询路径：不置 `ctx->exception`、不分配 GC 对象、不修改帧/closure/var_desc。格式化可在目标进程内使用静态/C 堆临时缓冲区，但不能污染语言层异常或可观察状态。插件通过 LLDB 表达式调用导出的 C 符号，不依赖 `libbiu_rt.so` 的源码调试信息。

备选方案：插件直接解析 `biu_tuple`、`runtime_ctx` 和类型系统内存布局。会复制大量运行期布局知识并增加 GC/tag 解析风险；本阶段把语义集中在运行时。

### 6. 帧与作用域匹配

metadata 包含每个带帧函数（包括 module init、def、thunk、prefill 等生成函数）的符号，以便把 LLDB 的 Mobius 帧与运行时帧按由内向外顺序对应。插件先根据 LLDB 栈帧的函数符号筛选出带 metadata 的帧，再把选中的帧映射到从 `biu_debug_current_frame` 开始的运行时父链。

帧变量只按 metadata 中当前源码行所在的词法作用域筛选；同名的激活作用域按内层优先。closure 链按函数/模块级绑定展示：当前函数 closure（如果有）及其父链，以及定义点 closure 及父链；不把闭包变量的逐块存活时间作为本阶段的强保证。

`biu frames` 使用 LLDB 帧的显示函数名和源码位置，过滤掉运行期 C 帧；其筛选/匹配依据仍是 metadata 中的生成函数符号。调试构建不启用 IR 优化/内联（沿用现有原生降级路径），因此“LLDB 中每条元数据帧对应一个运行时帧”的映射假设成立。若映射失败，插件报错而不猜帧。

### 7. LLDB Python 插件

插件放在 `tools/lldb/biu_lldb.py`，通过 LLDB 的 `command container`/`command script add` 注册 `biu` 容器及 `vars`、`print`、`frames` 子命令；加载方式是显式的 `command script import <path>`，不自动修改用户 LLDB 配置。

插件负责：

- 从 `biu_debug_metadata` 读取并校验版本/JSON；缓存每个目标的解析结果；
- 选择当前 LLDB 选中的 Mobius 帧、映射到运行时帧；
- 读取 meta scopes、帧/闭包 `var_desc` 和 runtime 格式化结果；
- 按 Mobius 遮蔽顺序实现 `biu print`；
- 捕获所有运行期/LLDB 异常并转为 LLDB 错误输出，不留下半初始化命令状态。

插件不把变量读取逻辑塞进 C++ 编解码；类型/值格式化由运行时的调试读取口负责，插件只做协议、帧映射、作用域筛选和命令展示。

### 8. 验证与部署

- C++ 测试覆盖 metadata collector、debug 槽（保存 callee）和运行时只读读取/格式化函数；确认默认构建不含额外槽/metadata。
- Python 集成测试调用 `lldb-20`（找不到时由 CMake 跳过测试），在调试构建产物上设置 `.biu` 断点，执行 `biu vars`/`biu print`/`biu frames`，断言变量、遮蔽、外层帧、闭包/模块绑定和错误路径。
- 手工 smoke 使用 `lldb-20` 验证命令和首次加载说明；`lldb-dap`/IDE 集成不在本轮。
- metadata 只在 `-g` 构建生成；默认构建继续通过阶段 1 测试。调试读取口导出但不改变程序正常控制流。

## Risks / Trade-offs

- **LLDB 帧与运行时帧顺序映射失效** → 记录假设（调试构建无内联/尾调用），映射失败时明确报错；后续需要时再引入显式运行时帧 ID。
- **隐藏 debug 槽影响 GC** → 放在 frame tuple 内由 GC 自动标记；测试验证槽中的 callee 引用和帧生命周期，不保存 GC 不可见的裸指针栈。
- **调试读取口改变目标状态** → 纯查询实现、限制格式化分配、测试恢复继续执行后的输出/退出码。
- **metadata/额外帧槽泄漏到默认构建** → 所有收集/插槽/调用均由调试 metadata 开关门控；默认构建回归测试。
- **closure 变量的逐行作用域边界不精确** → 本阶段只保证函数/模块级 closure 绑定可见性，不承诺完整的嵌套块闭包活跃性；在文档和验收场景中明确。
- **LLDB Python API/版本差异** → 只依赖稳定的 SBTarget/SBFrame/SBProcess/表达式调用接口；集成测试使用环境中的 `lldb-20`，并在文档记录最低可用版本。
- **metadata 体积增加** → 仅调试构建嵌入；默认构建无 payload。
