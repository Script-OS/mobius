# Design

## Context

当前代码生成在 `generateIR` 阶段用 `irBindModuleScope` 预扫描模块级绑定（ambient var、`import`、`let`/`const`、`def`、`enum`、`interface`、`class`、装饰定义）并按源码顺序给它们分配 closure 槽号。运行期模块对象把变量环境放在 `module.body[1]`；`biu_scope_define` / `biu_scope_var_def` 目前每次追加都新建更长的 closure 元组并整体替换 `body[1]`。

函数/类定义点在 `biu_func_new` / `biu_class_new` 中保存定义处 closure。顶层函数/类若在后续模块绑定之前创建，保存的是当时的模块 closure 元组；后续绑定替换 `body[1]` 后，它仍指向旧元组，因此运行期读不到后定义的模块变量。调试插件通过 `biu_callee_closure` 实时读取当前模块 closure，但语言层函数自身也受同一快照影响。

模块作用域名字在编译期已经全部预扫描，槽位顺序固定；因此可以在执行模块初始化语句前一次性分配容纳全部槽位的模块 closure，后续绑定只填槽，不再替换整个环境。

## Goals / Non-Goals

**Goals:**

- 模块初始化入口预分配包含全部模块作用域槽位的稳定 closure；后续 `let` / `const` / `import` 等绑定写入已有空槽。
- 顶层函数/类以及由它们创建的闭包共享该稳定模块环境，后置绑定的初始化结果对之后的调用可见。
- 保留既有模块级初始化顺序、类型/重复检查、无环境/ambient 变量行为，以及 `biu_scope_define` / `biu_scope_var_def` 对普通 closure 的追加兼容性。
- 保持构建产物和 `biu run` 的行为一致；补充运行期、MLIR/JIT、原生和调试观察的回归测试。

**Non-Goals:**

- 不修复与模块环境稳定性无关的捕获分析遗漏（例如 `$IR/return` 表达式中的函数局部变量捕获）。
- 不改变模块级语法、名字解析规则、默认构建配置或调试 metadata schema。
- 不改变函数/class 描述对象的 closure 字段语义，也不为模块 closure 增加新的间接对象类型。
- 不承诺模块级绑定在初始化前可读取；它仍应产生运行期错误。

## Decisions

### 1. 在模块 init 入口预分配模块 closure

编译器在 `generateIR` 完成 `irBindModuleScope` 后已知道模块作用域的完整槽位数（`LexicalScope::closureVarCount()`，包含 ambientVars 和预扫描名字）。模块 init 入口在调用 `biu_frame_enter` 之后、打开本函数自己的 closure 和生成函数体之前，新增一次运行期储备调用，传入这个总槽位数。

运行期新增一个模块环境预分配原语（`biu_scope_reserve` 量级）：

- 若 `module.body[1]` 为空，创建 `BIU_CLOSURE_VAR_BASE + 槽位数` 的 closure，父槽为 NULL，变量槽全部为空；
- 若已有合法 closure 但容量不足，创建更大元组，保留父槽和已有变量槽后替换；
- 若已有容量足够，直接无操作；
- 只接受 module 对象，创建/替换仍遵循现有 GC pin 纪律。

预分配必须发生在任何顶层函数/类定义、以及模块 init 自身按需打开的 closure 之前；模块宏入口不预分配。

备选方案：每个模块变量追加时更新所有函数/类描述对象的 closure。需要在 GC 可达对象图中维护反向引用，且要覆盖类方法、默认值 thunk、嵌套闭包等；实现面大且容易遗漏。

备选方案：在函数/class 描述对象中保存 module 对象，调用时再读取当前 closure。会改变 closure 字段的运行时语义，并只能解决直接捕获模块层的对象，无法自然覆盖已创建的嵌套闭包；本 change 不采用。

备选方案：一开始就创建带名字占位符的 `var_desc`，再逐个替换值。能固定槽位，但未初始化槽会看起来像真实变量，可能把尚未定义的绑定暴露为占位值；本 change 只预分配空槽。

### 2. 模块作用域追加改为优先填空槽

`ops_scope_append`（`biu_scope_define` / `biu_scope_var_def` 的共同实现）优先从 `BIU_CLOSURE_VAR_BASE` 起寻找第一个空变量槽：有则写入新的 `var_desc`，不替换 closure 元组；没有空槽才保持现有的「复制并重建更长元组」追加路径。

这样：

- 对编译器生成的模块 init，预分配的 closure 在定义过程中保持同一指针，函数/类创建时保存的引用持续有效；
- 对直接调用运行期 API、宿主预置环境或没有预留容量的旧测试场景，仍按既有方式追加，不破坏已有接口契约；
- 模块槽位顺序仍由编译期预扫描和生成调用顺序共同保证；类型约束、重复名字、`const` 标记和错误路径不变。

备选方案：让所有模块定义都改为显式传入槽号的新原语。会需要改动所有模块级定义的生成调用点，并引入第二套名字/槽位校验；本 change 采用现有追加原语上的「填第一个空槽」行为，最小化改动面。

### 3. 未初始化槽与调试读取

预分配产生的是空槽（NULL `var_desc`），不是 `None` 值。运行期 `biu_closure_var_at` 遇到空槽仍按原有错误路径报「槽未填充」；模块变量在初始化前被读取时不会得到占位值。

调试读取口按槽数遍历 closure，插件对空 `var_desc` 已采取跳过策略；因此现有 `biu vars` 在模块 init 中途仍只展示已初始化绑定。调试元数据和 `biu_debug_frame_definition_closure` 不需要改动，但需要增加/保留回归测试确认预分配不改变可见变量集合。

### 4. 与 ambient 变量、import 和模块宏的边界

- `ambientVars` 的槽位在编译期排在模块名字之前；预留时保留已有 closure 的父槽和已有变量槽，再留出剩余容量。真实编译路径不传 ambientVars，测试/嵌入宿主提供时保持兼容。
- import 是文件根 block 的绑定，继续由 `biu_scope_define` 写入模块 closure；import 与变量定义共用同一预扫描槽位序列。
- 模块宏入口（`$IR/func subId 1`）不预分配；它不负责模块作用域变量定义。
- 嵌套块中的变量仍按现有规则落函数帧，不参与模块 closure 预分配。

### 5. 验证

- 运行期测试：预分配空 closure、保留父/ambient 槽、容量不足时扩容、容量足够时 no-op；追加原语在空槽上原位写入，没有空槽时保持旧追加行为；空槽读取报错；GC/异常状态检查。
- 编译器/JIT 测试：先定义函数/类、后定义模块级 `let`/`import`，初始化后调用；先调用后初始化的错误路径；build 与 run 的结果一致。
- 调试/LLDB 回归：`biu vars` 在模块 init 中途只显示已定义绑定，`target.biu` 场景保持可读；现有 LLDB 测试通过。
- 全量 CTest 与 `openspec validate --strict`。

## Risks / Trade-offs

- **预分配容量与实际生成绑定数不一致**：预扫描顺序或名字集合与运行期追加不一致会导致槽位错位。缓解：继续使用同一份 `irBindModuleScope` 预扫描顺序，fill-first-empty 只在编译期已预留的模块环境启用；新增生成期/运行期测试覆盖所有顶层绑定种类的数量与顺序。
- **已有 closure 在模块 init 前被函数对象引用**：极少数 embedding 宿主可能先创建函数再进入模块 init，运行期扩容替换会让旧函数继续引用旧元组。缓解：真实编译路径在入口前没有用户函数；保留容量足够时 no-op，并在文档中记录宿主预置环境的约束。
- **空槽数量暴露给调试读取**：调试 API 的 closure 槽计数会是总容量而不是已初始化数量；插件跳过空槽，现有命令不受影响。测试覆盖未初始化槽不会显示。
- **内存开销**：模块入口提前分配总槽位，增加一次 tuple 容量开销；不改变默认构建配置，也不增加 metadata。
- **与现有直接运行期 API 测试的契约**：普通 closure 的追加仍会替换元组；只有预留了空槽的 closure 才原位填充。需要明确保留并测试这两条路径。
