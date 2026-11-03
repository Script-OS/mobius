# Mobius 路线图（未处理 / 留空事项总表）

> 状态：反映当前实现（Mobius v0.1.0）。**本文件是当前所有尚未处理 / 暂时留空事项的单一入口**；各文档中对应章节保留原文并交叉引用本文件（§8）。
> 约定：表中「状态」标记当前处理阶段，「位置引用」为对应规格文档小节；本文件随实现进度更新——事项完成后将该行标记完成或移除，并同步对应规格文档。

## 1. 前端（语法 / 语义 / 代码生成）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| 语义层（名字解析 / 类别绑定） | 未实现 | [macro.md](grammar/macro.md) §2 / §2.4 | 宏语句规则由 C++ 硬编码注册（`initMacrosStmt`）；`+` 的「继承/扩展」含义与 None / qualified_name 的类别绑定当前仅做语法匹配，属未来语义层工作 |
| 带子块语句语法 | 未实现 | [macro.md](grammar/macro.md) §3.2、[parser.md](grammar/parser.md) §8 | `StmtRule.subBlock` 机制已实现但当前无语句使用——宏语句均无子块；子块形式的语句语法属未来扩展 |
| 嵌套宏 / 上下文相关文法 | 暂不支持 | [parser.md](grammar/parser.md) §9.1 | 表达式单遍匹配、无回退（设计功能），代价是上下文相关文法（如嵌套宏）暂不支持 |
| 表达式语句文法 | 已实现（一般表达式语法 `commonExp`；求值 lowering 32/35 节点） | [exp.md](grammar/exp.md)、[parser.md](grammar/parser.md) §8 | `commonExp`（`expression-stmt` 的根节点）已装配（`initCommonExp`，`src/biuc/exp.hpp`）：14 层运算符（层 0 VarLike `(...)` / 函数类型 `{... -> ...}`、层 1 成员访问 / 函数调用 / 下标 / 类型特化、层 2 前缀、层 3–11 与层 13 二元、层 12 `await`）+ 变量 / 整数 / 字符串原子与关键字原子 `Self`（表示「当前类型」的无名 `TypeVar`，语义化待实现，见 [exp.md](grammar/exp.md) §4/§6.5）；`foo`、`123` 等单行现可解析为 `expression-stmt`；**运算符重载的数据模型与分派链路已在 runtime 实现**（运算符索引表 + class `__op_table` + `biu_call_op`，见 [type_sys.md](type_sys.md) §5.2.1 / §5.2.2、本文件 §3），**表达式求值 lowering 已实现 32/35 个节点**（表达式语句 → `$IR/exp` → 栈式 runtime 调用：中间结果 push/pop 进当前帧临时槽，帧容量按槽位峰值编译期规划；覆盖 Var/Int/SubExp/Member/Index/Self/FuncType/FuncCall/TypeSpec/一元/10 个二元/六比较符/Is/And/Xor/Or，见 [exp.md](grammar/exp.md) §9）；仍留空：**重载声明语法（前端）、`__op_table` 生成、await 异步协议、`Str`、`:`（Range）**，以及语法允许但语义留空的形态（多下标访问、`TypeSpec` 具名类型实参）；`and`/`or` **已短路**（`scf.if`），超出 i64 的字面量经 `biu_int_from_decimal`（比较协议求值已由 ops 的 `biu_compare` 实现，见本文件 §3；覆盖矩阵见 [exp.md](grammar/exp.md) §9.3） |
| 单块限制 | 现状 | [parser.md](grammar/parser.md) §8 | 当前仅有一个块 `commonBlock`；设计允许为不同场景定义不同块（限制不同的 stmt 集合），属未来工作 |
| LLVM/MLIR 集成 | 部分完成 | [compile.md](compile.md) §1 / §9、`CMakeLists.txt` | MLIR 构建接线完成（MLIR_ROOT 直接定位头文件与 `libMLIR.so`；`mlir_gen_test` 用 **MLIR C++ API**（实现全部位于 `libMLIR.so`），C API 静态库 `libMLIRCAPIIR.a` 仅冒烟测试 `mlir_smoke_test` 使用（`mlir-c/` 的 C API 符号拆分于其中）；本机缺 LLVM 20 cmake 配置故不走 `find_package(MLIR)`）；AST→MLIR 降级已实现并接入 `compile()`（`generateIR`，mlir_gen.hpp；生成的文本存入 `CompileResult::mlir`，见下方「AST→MLIR 降级」行） |
| 编译上下文骨架 | 当前实现 | [compile.md](compile.md) §2、`src/biuc/compile.hpp` | 单 module 独立编译上下文（词法读取器 + 语法解释环境 + transform 规则表 + 公开内容登记）骨架已落地，顶层解析可用 |
| transform 管线（五阶段） | 骨架（阶段定义已定；三条内置 macro 语句规则注册于 transforms 表，语义检查拆分为独立方法 `semanticCheck`（返回 import 目标列表，由 `builtin/import_*` 四条规则登记），runTransforms 管线驱动（节点驱动三阶段 + SyntaxConvert 注册逆序整树后序递归、token 保留、按 rule 匹配才回调）） | [compile.md](compile.md) §5 | 语义检查 / block-category / 变量名注册 / 变量分析 / 语法转换五阶段定义与 `TransformRule` 结构已落地（`transform.hpp`）；**语义检查阶段已实现并注册进 transform 规则表**：`macro.hpp` `initMacrosStmt` 为三条内置 macro 语句规则（`builtin/macro_block`、`macro_block_add`、`macro_stmt`）各注册一条 `TransformRule`，语义检查回调**仅校验文件根 block 归属**（macro 语句直接 parent 为文件根 block 且祖父 rule 为 `builtin/moduleRoot`，见 [compile.md](compile.md) §2/§5；macro 注册操作编译进模块 macro 入口函数，运行期经宏入口 `args` 的 `biu_native`（[layout.md](runtime/layout.md) §6.2）访问编译器上下文进行，不再登记），由**独立方法 `CompileContext::semanticCheck(AST&)` 驱动**（linkParents + 节点驱动语义检查阶段 + 返回 import 目标列表——经 `ctx.imports` 收集，见 [compile.md](compile.md) §5/§6.1）；`CompileContext::runTransforms` 不再含语义检查阶段，驱动节点驱动三阶段（block-category / 变量名注册 / 变量分析：按源码顺序先序遍历 AST、逐节点按 `RuleKey` 分发）+ SyntaxConvert 规则驱动（按注册逆序逐条规则、整树后序递归转换（AST 子节点先转换、splice、token 原样保留、按 rule 匹配才回调、根须恰 1 节点否则抛 wrong rule.））；**SyntaxConvert 已注册五条路径**：构造时先注册 `builtin/moduleRoot` 转换规则（最先注册故应用逆序最后执行，把根 rule 改为 `$IR/module`）、再注册 `builtin/commonBlock` 转换规则（把 moduleRoot 子0/子1 两个顶层 commonBlock 按在 `parent.subNodes` 中的下标包装为两个 `$IR/func`，非顶层 commonBlock 原样返回，见 [compile.md](compile.md) §3/§5），随后注册 `builtin/pass` → `$IR/pass` 与 `builtin/expression-stmt` → `$IR/exp`（仅语句层——直接挂在 commonBlock 下者；表达式内部同规则节点恒等返回，并顺带规整 VarLike 节点，见 [grammar/exp.md](grammar/exp.md) §9），`initMacrosStmt` 再为三条内置 macro 语句规则挂载 SyntaxConvert 回调（把语句转换为 `$IR/macro_*` 节点按源码顺序追加到 moduleRoot 子1（macro 入口 block）并返回空数组，见 [compile.md](compile.md) §5/§6.2），其余阶段行为留空 |
| AST→MLIR 降级 | **已实现并接入 compile()**（`$IR/macro_*` 运行期注册仍留空） | [compile.md](compile.md) §1 / §3 / §9 | `generateIR(mlir::MLIRContext&, const AST&, moduleName)`（mlir_gen.hpp，header-only，**MLIR C++ API**）已由 `CompileManager::compile` 调用，生成的 MLIR 文本存入 `CompileResult::mlir`；**表驱动** `irGenTable` / `irDispatch`（10 项：`$IR/func` / `$IR/import` / `$IR/import_pkg` / `$IR/import_seg` / `$IR/import_bind` / `$IR/exp` / `$IR/pass` / 三条 `$IR/macro_*` no-op）；`$IR/func` → `func.func`（BIU_FN 签名、3 个 `!llvm.ptr` 块参数、body 递归降级、末尾 `func.return %callee`）**并在函数体两端生成栈帧生命周期**（`biu_frame_current` / `biu_frame_enter`（容量按表达式槽位峰值）/ `biu_frame_leave`，[runtime/layout.md](runtime/layout.md) §2.5）；`$IR/import` → package 段 + 逐段 `biu_import` + `biu_scope_define`（完整名含 package 首段，见 [grammar/import.md](grammar/import.md) §5）；`$IR/exp` → **栈式求值**（中间结果 push/pop 帧内临时槽 + 按编译期常量索引分派的 `biu_call_op_at` / 取符号量的 `biu_op_symbol_at` + `biu_compare` + `and`/`or` 的 `scf.if` 短路，见 [grammar/exp.md](grammar/exp.md) §9）；三个 header：`mlir_gen.hpp`（规则表 / 分派 / `generateIR`）、`mlir_util.hpp`（生成辅助 + `IrGenState`）、`mlir_exp.hpp`（表达式 lowering）；`biuc_core` 因此 PUBLIC 链接 `libMLIR.so`。留空：`$IR/macro_*` 的运行期注册语义、表达式 lowering 的留空节点（[grammar/exp.md](grammar/exp.md) §9.3） |
| import 语句格式与语义 | **已实现** | [grammar/import.md](grammar/import.md)、[compile.md](compile.md) §6.1 | 四种语句形式（`import a.b` / `import a.b as x` / `from a.b import v…` / `from a.b import v as x`，规则键 `builtin/import_*`）；模块名段可带 `ROOT`/`LIBS` 头（裸头拒绝），`builtin` 为 runtime 内置模块特例（静态公开表 16 项、不产生编译依赖）；语义检查 → 逐前缀解析 + 依赖目标登记 → `emit` + `co_await` → `resolveImportBindings`（`publics` 校验变量存在性）→ 变量名注册（根 scope 重复定义检查 + `publics`）→ SyntaxConvert（`$IR/import`）；MLIR 生成逐段 `biu_import` + `biu_scope_define`（const 绑定）；示例 `grammar_test/import/`、测试 `test/import_test.cpp`（28 用例，含 MLIR ExecutionEngine JIT 真实执行）。留空：`import *` / 嵌套 / 条件导入；变量定义语句与 `publics` 的完整登记规则 |
| import 的 scope 与 const 绑定 | **已实现** | [grammar/import.md](grammar/import.md) §3/§4、[runtime/layout.md](runtime/layout.md) §4 | import 绑定写进模块变量环境（var_desc `[名字, 值]`），值槽带 `FIELD_TAG_CONST`：读经 `biu_slot_ptr` 归一化、写被 `biu_set` 拒绝；绑定名在编译期登记进根 scope（重复定义报错）并汇总进 `publics`（规则键 `builtin/import`）。留空：变量定义语句自身的 scope/权限语义 |
| runtime scope 定义原语（`biu_bytes_new` / `biu_scope_define`） | **已实现** | `src/biu_rt/ops.h` §7、[runtime.md](runtime/runtime.md) §2 | `biu_bytes_new(ctx, data, len, pin)` 生成名字载体；`biu_scope_define(ctx, module, name, value, isConst)` 追加 var_desc（重建更长的 closure），是新增模块变量的唯一入口（`biu_set` 只可覆盖）。测试 `test/ops_test.cpp` 的 `Ops.BytesNew` / `Ops.ScopeDefine` |
| macro-import 语句格式（编译器注释 `#biu:macro`） | 已实现（格式 + 解析（注释段构成 / 指令解析 / ROOT-LIBS 头 / 格式校验 / 返回 ModulePath 列表 / 解析后重置 tokenizer 到文件开始）；依赖编译流程已实现，宏入口注入未实现） | [compile.md](compile.md) §6.4、[macro.md](grammar/macro.md) §2.8 | 宏引入操作已从语句（`macro import`，已移除）调整为**编译器注释** `#biu:macro <qualified_name>`：文件开头「空行 / `#!` 行 / `#biu:` 行」构成注释段（空行与 `#!` 行为兼容内容、忽略；其它 `#` 注释行 / 普通代码行结束段）；`qualified_name` 为有效模块名（每段全段 `IdentifierRE`——**关键字不构成限制**；**可带 `ROOT`/`LIBS` 头**：首段 `ROOT` → `Prefix::ROOT`（裸 `ROOT` = 当前 package 根 module）、首段 `LIBS` → `Prefix::LIBS`（裸 `LIBS` 解析必失败静默跳过），否则 `UNKNOWN`，见 [module.md](module.md) §1/§5）；格式错误抛「编译器注释格式错误」（rc 1），解析失败静默跳过（rc 0）；**解析内聚于 `CompileContext::parseCompilerComments(current, resolver)`**（就地解析各指令模块名，返回**目标 ModulePath 列表**）；**依赖编译流程已实现**（compile 协程在注释解析后、parse 前将所有目标全部 emit、环检测、`co_await` 挂起等待完成、错误传播，见 [compile.md](compile.md) §6.2）；**宏入口注入未实现**（以当前编译上下文调用其 macro 入口 `biu_module$macro$*` 注入 macro，只改编译上下文、不产 `$IR` AST） |
| 多 module 编译序列与并行（任务队列） | **骨架已实现**（队列 + 单 worker + 协程 `compile`：`co_await` 挂起释放 worker 线程，多个依赖目标可交错编译；线程级并行接线未实现） | [compile.md](compile.md) §6、`src/biuc/compile_manager.hpp/.cpp` | `CompileManager` 骨架已落地：编译结果缓存、编译队列（完成后入缓存并通知等待者）、单编译 worker（循环取任务调用 `compile` 协程）、`emit`（注册 + 提交，返回**可等待完成的对象**——协程内 `co_await`、同步调用 `.wait()`）与环检测（`dependents` 传递闭包，「import 循环依赖」）；`import` 语句依赖编译（语义检查登记目标 → emit → `co_await`）已实现，见 [grammar/import.md](grammar/import.md) §3；线程级并行编译接线未实现 |
| 运行期模块名含 package（规范化命名 + 跨包唯一） | **已实现** | [module.md](module.md) §5.4、[runtime/call.md](runtime/call.md) §3.1、[grammar/import.md](grammar/import.md) §5 | 模块全名 = 规范 module 名（`package.name + "." + parts…`），三处同一字符串：模块对象 `body[0]`、入口符号 `biu_module$init$`/`macro$` 的 mangle 输入、`moduleCache` 路径。代码生成新增 `$IR/import_pkg`（链根 = package 段，目录型空白 module）→ 缓存 trie 首层 = package，跨包同名 module 不再共享条目/符号名。mangle 安全集收紧为 `[A-Za-z0-9_$]`（package 名含 `-` 等字符时整段 base64）。测试 `Import.CrossPackageSymbols` / `Import.PackageQualifiedNames` / `ModuleCache.PackageIsolation` / `Import.PackageLevelChain`；示例 `grammar_test/import/demo_cross_pkg.biu` + `libs/other_lib/`。已知例外：`builtin` 为无 package 段的全局名（保留名）；包根 module 恒无实现文件 |
| 调试信息（源码位置 / DWARF 行表） | **已实现**（行表级） | [compile.md](compile.md) §11、[grammar/parser.md](grammar/parser.md) §3.2 | 位置为一级产物：`CodePosition` 确定性初值 + `parseTopLevel` 继承 + `runTransforms` 末尾 `fillMissingPositions` 三层补齐（`$IR` 树无 `{0,0}`）；每条指令带 `FileLineColLoc`、每个 `func.func` 的 Location 带 `LLVM::DISubprogramAttr`（`FusedLoc` metadata，MLIR 行表的前提），`translateModuleToLLVMIR` 产出 `!llvm.dbg.cu` / `!DIFile` / `!DISubprogram` / 真实行号的 `!DILocation`（`DIEmissionKind::LineTablesOnly`）。`generateIR(..., emitDebugInfo=false)` 可关。留空：变量 DIE / `DILexicalBlock` 作用域树 / `.debug_line` 落盘 |
| 编译期 JIT 执行（MLIR ExecutionEngine） | 未实现 | [compile.md](compile.md) §6 | 编译期 JIT 执行刚编译的 module（MLIR ExecutionEngine / mlir-runner）未实现 |
| CLI 接口（biu：`pkg init` / `build`） | 已实现 | [cli.md](cli.md) | 程序名 `biu`，argparse 解析（`pkg init <name>` 创建 `package.yaml`，名字原样写入、非法名由消费层 resolve 期拒绝；`build <module> [-o <file>]` 按 CompileManager 流程执行（入口解析 → `clean`/`emit`/`link`））；接口定义与参数解析完成 |
| build 产物生成（可执行文件、默认输出名） | 未实现（link 流程校验已实现，写入未实现） | [cli.md](cli.md) §3、[compile.md](compile.md) §1 流程⑥ | `biu build` 当前执行入口解析（包路径 + ModulePath）→ `.biu_cache` → `CompileManager::clean/emit/link` 完整流程（emit 完成词法 + 语法解析 + 语义检查 + transform，link 校验入口 module 已编译（未编译 → 「模块尚未编译」））；可执行文件写入（`-o` 已接收预留）未实现 |
| `.biu_cache` 缓存落盘 | 未实现 | [cli.md](cli.md) §3、[compile.md](compile.md) §6.1 | 编译中间结果缓存目录（当前工作目录下 `.biu_cache`）已创建并清理（`clean`：`remove_all` + `create_directories`）；中间结果写入缓存目录（供增量编译复用）未实现 |
| CLI 其他功能（后续子命令） | 留待补充 | [cli.md](cli.md) §6 | 后续子命令 / 选项按需补充 |
| 可执行文件入口点构造 | 未实现 | [compile.md](compile.md) §7 | 编译侧补充：runtime 初始化（不含编译环境）+ 调用入口 module 的 init 入口 `biu_module$init$*` 启动用户程序（与 §7 既有「程序入口与启动初始化」行交叉引用） |
| `VERISON_STRING` 拼写错误 | 历史遗留 | [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §7 | `config.h.in` 中 `VERISON_STRING` 为历史拼写错误（当前未被源码引用，改名无破坏性） |

## 2. 运行时-调用协议（call）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| 可变参数表示 | 未定义 | [call.md](runtime/call.md) §4.1 步骤 5 / §6 | 位置参数超出参数描述范围时，正确行为是构造**列表**类型可变参数对象；功能留空，当前报「越界」错误 |
| 命名可变参数表示 | 未定义 | [call.md](runtime/call.md) §4.1 步骤 6 / §6 | 未知名参数时，正确行为是构造**字典**类型可变参数对象；功能留空，当前报错 |

## 3. 运行时-类型系统（type_sys）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| 可变参数表示 | 未定义 | [type_sys.md](type_sys.md) §3 / §16.3 | 可变参数在参数描述对象中的表示未定义；涉可变参数判定分支保守按「无可变参数」处理 |
| 外层 scope 参数名表 | 不携带 | [type_sys.md](type_sys.md) §8.2 / §16.3 | type_spec 不携带外层 scope 参数名表，`biu_fill_type_var` 外层仅按位置对应（文档注明为后续工作） |
| 接口描述表可读写性 tag 语义 | 语言层声明未定义；ops 层访问语义已定稿 | [type_sys.md](type_sys.md) §16.3、[gc.md](runtime/gc.md) §2.4、`src/biu_rt/ops.h` §1 | tag 字段定义见 gc.md；读写性语义（读/写/读写）由语言层后续定义；**ops 层 iface 成员访问语义已定稿**（ops.h §1）：biu_get / biu_set 穿透 data（impl）直接访问具体成员、biu_get_fast / biu_set_fast 经 vTable `field_index` 索引到 data 实际成员槽、写校验一律按 data 自身 class 成员表（CONST / REF / 类型约束）——**vTable 只定义 fast 索引、不携带写性元数据**，接口级可写性声明仍留未来 |
| 成员预填充函数内容 | 留空 | [type_sys.md](type_sys.md) §16.3 | 类内初始化语句的编译产物（§5.5）依赖代码生成阶段；当前以 mock 测试覆盖流程 |
| 运算符重载数据模型 | **已实现**（数据结构 + 校验） | [type_sys.md](type_sys.md) §5.2.1、`src/biu_rt/type_sys.h` | 可重载运算符 → 连续索引 `0..15` 的映射表（`biu_op_index_table`，六个比较符号无槽位 → `-1`；`Hash` → 15、arity 1）、class `__op_table`（`body[6]`，16 槽）、`op_impl_list`（3 元组：左操作数类型 / 右操作数类型 / 实现函数对象）、格式不变量校验 `biu_op_table_check` 与访问器 `biu_op_impl_list` |
| 运算符重载分派与求值 | **已实现**（分派链路） | [type_sys.md](type_sys.md) §5.2.2、[exp.md](grammar/exp.md) §5.1 | `biu_call_op(ctx, op, left, right)`：查 `__op_table` → 逆序匹配 `op_impl_list` → 以**类方法**调用执行实现（self 就是承载实现的类本身、**不改写 self 槽**；全部操作数作位置实参——二元 2 个：左、右；一元 1 个：左；条目为函数描述对象时包一层函数对象作 callee）。剩余留空：`op_impl_list` 的构造/写入属代码生成阶段 |
| 比较协议求值 | **已实现** | `src/biu_rt/ops.h` §6、[runtime.md](runtime/runtime.md) §2、[type_sys.md](type_sys.md) §5.2 | `biu_compare(ctx, op, left, right)`（**归属 ops 组件**）：识别六个比较符号 → 经 `ctx->builtins` 解析 `builtin.Operator.Compare` → `biu_call_op` 分派 → 结果须为 `builtin.Int`，取载荷 `size` 的**符号**（无需大整数算术，见 [bigint.md](runtime/bigint.md) §3）→ 返回 `builtin.Bool.True` / `False` 符号量；入口清 `ctx->error`（ops 惯例）。仍留空：`builtin.Int` 自身的 `Compare` 实现（`__op_table` 填充）与其算术 |
| `Hash` 运算符 | **部分实现**（枚举值 + 重载槽） | [exp.md](grammar/exp.md) §5.1、[type_sys.md](type_sys.md) §5.2.1 | `builtin.Operator.Hash`（枚举符号表位置 21、符号总数 22）、`__op_table` 索引 **15**（`BIU_OP_COUNT` 15 → 16）、`arity = 1`（右操作数类型须为 `None`），`biu_call_op(ctx, Hash, obj, NULL)` 可分派；**仅用于运算符重载**——`commonExp` 中无词形 / 优先级层 / AST 节点，**不参与运算优先级排序**（`src/biuc/exp.hpp` 未改动）。留空：重载声明语法（前端，与其它运算符同项）、返回值（哈希值）协议、`hash_map` 等消费方接线 |
| `Self` 解析限制 | 部分情形留空 | [type_sys.md](type_sys.md) §8.1 / §8.2、`src/biu_rt/call.c` | 不带名字的 `type_var` = 当前类型 `Self`，在 `biu_fill_type_var` / `biu_fill_member_index` / `biu_call` 装配路径按 `biu_self_type_of` 解析（类 → 自身、特化 → raw class、实例 → 其 class）；**无 self 上下文时无法解析**（非方法函数、函数对象 self 槽为空 → 约束原样，维持既有失败路径）；`env == NULL` 的复合约束中 `Self` 保留原样；文法层已提供 `Self` 关键字原子（[exp.md](grammar/exp.md) §4），`TypeVar` 构造与消解对接待语义层实现 |
| `builtin.None` / `builtin.Any` 实体对象 | 部分完成 | [type_sys.md](type_sys.md) §14 / §16.3、[builtin.md](builtin.md) §3 | 除 None 外全部 builtin 内容对象已由 `biu_module$init$builtin` 构造并填充 module closure 变量环境（Any / Class / Func / TypeSpec / TypeVar / Enum / Symbol / Interface / TypeExp / Module 元类型实体 + Bool 与 Operator 枚举 + False/True 符号 + `builtin.Int` class，见 [builtin.md](builtin.md) §3/§5；Operator 的 22 个成员符号（含仅重载用的 `Hash`）仅存于枚举符号表、不进 closure，见 [exp.md](grammar/exp.md) §5）；None 仍为 C NULL 占位；Any 经 `ctx->builtins`（builtin module 对象，init 填充）按名解析 |
| `builtin.Int` 大整数 | 部分实现（表示 + 构造；算术未实现） | [bigint.md](runtime/bigint.md)、[builtin.md](builtin.md) §3 | **普通 class**（唯一成员 `$impl`；`biu_bytes` 载荷 = `int32_t size` 带符号 limb 数 + 内联 `mp_limb_t` 数组，与 `mpz_t` 布局对齐）；已实现 `biu_int_class` / `biu_int_is` / `biu_int_impl_of` / `biu_int_new` / `biu_int_from_u64` / `biu_int_from_i64` 与 `biu_new` 零值预填充（`Int()` = 0）；**已接入 libgmp**（本轮仅 `mpn_copyi` / `mpn_zero`）。**未实现**：算术（cmp/add/sub/mul/div/移位/位运算，下一轮基于 `mpn`）、十进制转换、`__op_table`（含自身 `Compare` 实现）与字面量代码生成 |
| type_spec 对象自身的 ops 成员访问 | 读已定稿实现、写只读 | [type_sys.md](type_sys.md) §7.2、`src/biu_rt/ops.h` §0/§1/§3 | 两条读路径同走目标替换：`biu_get` 按名 = raw 为 class 时视同原始 class 对象（与 `get(raw, name)` 等价、读 raw 存储）；`biu_get_fast` 的 index = raw body 槽序直读（`fast(spec, i)` ≡ `fast(raw, i)`，越界按 raw size）；spec 无独立成员存储，含实参的特化显示名不提供，自身内部槽（0 = 分层实参、1 = raw）不经 ops 开放；raw 非 class → error；`biu_set`/`biu_set_fast` 维持内部类型对象只读；特化类实例侧工作（占位符约束消解等）另行跟进 |

## 4. 运行时-布局（layout）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| var_desc 对象定义细节 | 部分定义 | [layout.md](runtime/layout.md) §3 / §4 | 变量名、类型、值、读写语义等一般定义留待类型系统/变量语义相关文档补全后另行实现；**模块变量环境专用部分定义已落地**——var_desc = `biu_tuple` size 2（`value[0]` = biu_bytes 变量名、`value[1]` = 变量值），builtin module 的 16 个模块变量即按此填充（[builtin.md](builtin.md) §3 变量表），**builtin 锚点按名解析即经此约定**（Any / TypeSpec / TypeExp / Interface / Union / Intersection，见 [builtin.md](builtin.md) §4）；本阶段仅提供创建原语（`biu_var_create`，槽位清零） |
| module 对象构造期填充 | builtin 已完成 | [layout.md](runtime/layout.md) §6.1、[builtin.md](builtin.md) §5 | **builtin module 的 init 入口已完整填充**：`body[0]` = 「builtin」名称、`body[1]` = closure（16 个 var_desc 模块变量）、`type` = builtin.Module（旧约定「构造 builtin module 时 type 可能尚未填充」已解除）；一般模块的 init 填充属代码生成阶段工作（init 契约：callee 传入不完全对象、返回构造好的对象） |

## 5. 运行时-GC

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| PERFECT_HEAP | 默认关闭 | [gc.md](runtime/gc.md) §9 | 开启路径（`mi_heap_visit_blocks` 内释放块）尚未经 bring-up 验证；验证后默认开启 |
| GCLoop 独立线程化 | 未实现 | [gc.md](runtime/gc.md) §6.3 / §9 | 当前单线程直接调用 `GCCollect`；GCLoop 独立线程 + `releaseGCState` 负责 join 属多线程工作 |
| 多 GCState 扩展 | 未实现 | [gc.md](runtime/gc.md) §1 / §9 | 跨线程共享对象暂不支持（单线程隔离模型）；未来按每线程 GCState 扩展 |
| 扩展对象 `body[0]` 指针约束 | 设计约束 | [gc.md](runtime/gc.md) §3.4 / §9 | 统一遍历下 `body[0]` 会被当作 GC 指针遍历；若存原生扩展体指针，该对象在收集期间不得可达（或须存放 GC 指针）；扩展对象机制的后续设计须纳入此约束 |
| `biu_runtime_create_module` | 未实现 | [gc.md](runtime/gc.md) §2.6、[runtime.md](runtime/runtime.md) §3 | 仅声明导出符号（模块创建 API 规划中）；module 对象构造现由 `biu_import` 经标准 init 协议内部完成（`createGCObject` + `biu_module$init` 入口 / 目录型空白 module，见 [runtime.md](runtime/runtime.md) §2 ops 组件）——此独立 API 与 biu_import 互不替代、仍留待实现 |

## 6. module / package

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| 解析缓存 | 无缓存 | [module.md](module.md) §6 | 每次 `resolveModule` 重新读 `package.yaml` 与目录 |
| ROOT / LIBS 与前端 module 概念打通 | 未打通 | [module.md](module.md) §6 | 与语言前端（`RuleKey{module, rule}` 的 module 概念）的对接属未来工作 |
| 嵌套 package 检测 | 不递归 | [module.md](module.md) §6 | 嵌套 package 属定义错误，当前实现不递归检测 |
| package 内重名解析细节 | 现状 | [module.md](module.md) §6 | `LIBS` 下重名 package 属定义错误，取按文件名排序后的首个；同名文件/目录并存时目录格式整体非法 |

## 7. 运行时规划范围（未实现，仅作规划记录）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| 程序入口与启动初始化 | 未实现 | [runtime.md](runtime/runtime.md) §3 | 运行时启动例程 |
| 内建函数与内置库 | 部分实现 | [runtime.md](runtime/runtime.md) §3、[builtin.md](builtin.md) §5 | **builtin 模块的两个标准入口已实现**（`biu_module$init$builtin` / `biu_module$macro$builtin`，见 [builtin.md](builtin.md) §5），**builtin 内容对象已构造并填充 closure**（元类型实体 + Bool 与 Operator 枚举 + False/True 符号，见 [builtin.md](builtin.md) §3、[exp.md](grammar/exp.md) §5）；`ctx->builtins` 锚点迁移已完成（init 填充 module 对象）；函数调用协议与类型系统已落地，内建函数实现可基于此展开（函数对象布局见 [layout.md](runtime/layout.md) §5.1、函数描述对象 / 参数描述对象见 [type_sys.md](type_sys.md) §2/§4、`biu_call` 装配见 [call.md](runtime/call.md)） |
| 模块加载与 package 资源访问 | 部分实现（import 原语） | [runtime.md](runtime/runtime.md) §3、`src/biu_rt/ops.h` | **运行时 import 原语已实现**——`biu_import`（模块对象构造 / `biu_module$init` 入口执行 / `moduleCache` 缓存优先、命中不重复 init / `mod_init` NULL = 目录型空白 module）+ `biu_get` module 子模块探测（优先于模块变量），见 [runtime.md](runtime/runtime.md) §2 ops 组件与 [call.md](runtime/call.md) §3.1；package 资源访问（与 [module.md](module.md) §6 的 `ModuleResolver` / `Package` 对接）与语言层 import 语句接线已实现（[grammar/import.md](grammar/import.md)：编译期 `ModuleResolver` 逐前缀解析、运行期 `biu_import` + `biu_scope_define` 逐段构造并绑进模块 scope） |
| 代码生成符号约定 | 待展开 | [runtime.md](runtime/runtime.md) §3、[layout.md](runtime/layout.md) §6.2 | module 的 init / 宏入口符号已定（`biu_module$init$*` / `biu_module$macro$*`），其余符号约定待代码生成阶段展开 |

> 以上为规划记录，**不构成承诺**；实施时以源码为准并同步本文档与对应规格文档。

## 8. 文档维护约定

- 本文件是**留空项总表**：各文档中的留空 / 未实现 / 待办章节（[type_sys.md](type_sys.md) §16.3、[call.md](runtime/call.md) §6、[gc.md](runtime/gc.md) §9、[module.md](module.md) §6、[layout.md](runtime/layout.md) §3 / §6.1、[runtime.md](runtime/runtime.md) §3、[macro.md](grammar/macro.md) §2 / §3.2、[parser.md](grammar/parser.md) §8 / §9、[compile.md](compile.md) §5 / §6 / §10、[cli.md](cli.md) §6、[PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §7）保留原文并交叉引用本文件。
- 新增留空 / 未处理事项时：先在对应规格文档标注，再在本文件登记（事项 | 状态 | 位置引用 | 说明）。
- 事项完成后：将本文件对应行标记完成（或移除），并同步对应规格文档。示例（请求 G 的完成形态）：宏语句语义检查注册已完成——本文件 transform 管线行与 [compile.md](compile.md) §5 同步为「三条内置 macro 语句规则注册于 transforms 表，`CompileContext::semanticCheck` 独立方法驱动（返回 import 目标列表）」，runTransforms 不再含语义检查阶段；macro-import 语句格式行同步为「已实现（依赖编译流程已实现，宏入口注入未实现）」，对应 [macro.md](grammar/macro.md) §2.8。
