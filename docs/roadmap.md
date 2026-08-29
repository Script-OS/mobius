# Mobius 路线图（未处理 / 留空事项总表）

> 状态：反映当前实现（Mobius v0.1.0）。**本文件是当前所有尚未处理 / 暂时留空事项的单一入口**；各文档中对应章节保留原文并交叉引用本文件（§8）。
> 约定：表中「状态」标记当前处理阶段，「位置引用」为对应规格文档小节；本文件随实现进度更新——事项完成后将该行标记完成或移除，并同步对应规格文档。

## 1. 前端（语法 / 语义 / 代码生成）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| 语义层（名字解析 / 类别绑定） | 未实现 | [macro.md](grammar/macro.md) §2 / §2.4 | 宏语句规则由 C++ 硬编码注册（`initMacrosStmt`）；`+` 的「继承/扩展」含义与 None / qualified_name 的类别绑定当前仅做语法匹配，属未来语义层工作 |
| 带子块语句语法 | 未实现 | [macro.md](grammar/macro.md) §3.2、[parser.md](grammar/parser.md) §8 | `StmtRule.subBlock` 机制已实现但当前无语句使用——宏语句均无子块；子块形式的语句语法属未来扩展 |
| 嵌套宏 / 上下文相关文法 | 暂不支持 | [parser.md](grammar/parser.md) §9.1 | 表达式单遍匹配、无回退（设计功能），代价是上下文相关文法（如嵌套宏）暂不支持 |
| 表达式语句文法 | 留空 | [parser.md](grammar/parser.md) §8 | `commonExp`（`expression-stmt` 的根节点）为未配置的空占位；当前唯一定义了文法的 `Expression` 是 `builtin/macro_exp`（仅用于宏语句） |
| 单块限制 | 现状 | [parser.md](grammar/parser.md) §8 | 当前仅有一个块 `commonBlock`；设计允许为不同场景定义不同块（限制不同的 stmt 集合），属未来工作 |
| LLVM/MLIR 集成 | 部分完成 | [compile.md](compile.md) §1 / §9、`CMakeLists.txt` | MLIR 构建接线完成（MLIR_ROOT 直接定位头文件与 `libMLIR.so`；C API 拆分在静态库 `libMLIRCAPIIR.a` 中，冒烟测试 `mlir_smoke_test` 验证；本机缺 LLVM 20 cmake 配置故不走 `find_package(MLIR)`）；AST→MLIR 降级（$IR 起点）未实现 |
| 编译上下文骨架 | 当前实现 | [compile.md](compile.md) §2、`src/biuc/compile.hpp` | 单 module 独立编译上下文（词法读取器 + 语法解释环境 + transform 规则表 + 公开内容登记）骨架已落地，顶层解析可用 |
| transform 管线（五阶段） | 骨架（阶段定义已定；四条内置 macro 语句规则注册于 transforms 表，runTransforms 管线驱动（节点驱动四阶段 + SyntaxConvert 注册逆序整树后序递归、token 保留、按 rule 匹配才回调）） | [compile.md](compile.md) §5 | 语义检查 / block-category / 变量名注册 / 变量分析 / 语法转换五阶段定义与 `TransformRule` 结构已落地（`transform.hpp`）；**语义检查阶段已实现并注册进 transform 规则表**：`macro.hpp` `initMacrosStmt` 为四条内置 macro 语句规则（`builtin/macro_block`、`macro_block_add`、`macro_stmt`、`macro_import`）各注册一条 `TransformRule`，语义检查回调**仅校验文件根 block 归属**（macro 语句直接 parent 为文件根 block 且祖父 rule 为 `builtin/moduleRoot`，见 [compile.md](compile.md) §2/§5；macro 注册操作编译进模块 macro 入口函数，运行期经宏入口 `args` 的 `biu_native`（[layout.md](runtime/layout.md) §6.2）访问编译器上下文进行，不再登记），由 `CompileContext::runTransforms` 管线驱动——先遍历 transform 阶段、按阶段要求遍历（语义检查 / block-category / 变量名注册 / 变量分析为节点驱动：按源码顺序先序遍历 AST、逐节点按 `RuleKey` 分发；SyntaxConvert 为规则驱动：按注册逆序逐条规则、整树后序递归转换（AST 子节点先转换、splice、token 原样保留、按 rule 匹配才回调、根须恰 1 节点否则抛 wrong rule.）），其余阶段行为留空 |
| AST→MLIR 降级 | 未实现 | [compile.md](compile.md) §1 / §9 | 纯 `$IR` AST → MLIR 的降级未实现（设计见 compile.md §1 步骤⑤⑥） |
| import 语句格式 | 未定义 | [compile.md](compile.md) §6 | 多 module 编译的 import 语法格式留空（语义：暂停当前、目标入队、完成后继续；禁循环引用） |
| macro-import 语句格式 | 已定义（格式 + 语义检查——文件根 block 归属校验已实现；实际加载未实现） | [compile.md](compile.md) §6、[macro.md](grammar/macro.md) §2.8 | 格式 `macro import <qualified_name>`（规则键 `builtin/macro_import`）；语义检查阶段仅校验文件根 block 归属（直接 parent 为文件根 block、祖父 rule 为 `builtin/moduleRoot`，不再登记，见「transform 管线」行）；包名段合法性（标识符 / 非关键字）全部由解析层覆盖——关键字恒为 subtype-1（KeywordTokenId）、`qualified_name` 只消费 subtype-0，含非标识符字符（如 `bad-name` 的 `-` 拆为 Symbol）亦然，故关键字段 / 非法名作包名段时解析期即失败（`block parse failed.`），语义层不再做包名校验；**实际加载**（引用 module 后以当前编译上下文调用其 macro 入口 `biu_module$macro$*` 注入 macro，只改编译上下文、不产 `$IR` AST）未实现 |
| 多 module 编译序列与并行（任务队列） | 未实现 | [compile.md](compile.md) §6 | 任务队列并行编译 + 入口 module 指定未实现 |
| 编译期 JIT 执行（MLIR ExecutionEngine） | 未实现 | [compile.md](compile.md) §6 | 编译期 JIT 执行刚编译的 module（MLIR ExecutionEngine / mlir-runner）未实现 |
| CLI 接口（biu：`pkg init` / `build`） | 已实现 | [cli.md](cli.md) | 程序名 `biu`，argparse 解析（`pkg init <name>` 创建 `package.yaml`，名字原样写入、非法名由消费层 resolve 期拒绝；`build <module> [-o <file>]` 解析入口 module 并报告错误）；接口定义与参数解析完成 |
| build 产物生成（可执行文件、默认输出名） | 未实现 | [cli.md](cli.md) §3、[compile.md](compile.md) §1 流程⑥ | `biu build` 当前执行到入口 module 词法 + 语法解析 + 语义检查（macro 语句文件根 block 归属校验）阶段；可执行文件生成（`-o` 已接收预留）未实现 |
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
| 接口描述表可读写性 tag 语义 | 未定义 | [type_sys.md](type_sys.md) §16.3、[gc.md](runtime/gc.md) §2.4 | tag 字段定义见 gc.md；读写性语义（读/写/读写）由语言层后续定义 |
| 成员预填充函数内容 | 留空 | [type_sys.md](type_sys.md) §16.3 | 类内初始化语句的编译产物（§5.5）依赖代码生成阶段；当前以 mock 测试覆盖流程 |
| `builtin.None` / `builtin.Any` 实体对象 | 部分完成 | [type_sys.md](type_sys.md) §14 / §16.3、[builtin.md](builtin.md) §3 | 除 None 外全部 builtin 内容对象已由 `biu_module$init$builtin` 构造并填充 module closure 变量环境（Any / Class / Func / TypeSpec / TypeVar / Enum / Symbol / Interface / TypeExp / Module 元类型实体 + Bool 枚举 + False/True 符号，见 [builtin.md](builtin.md) §3/§5）；None 仍为 C NULL 占位；Any 经 `ctx->builtins`（builtin module 对象，init 填充）按名解析 |

## 4. 运行时-布局（layout）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| var_desc 对象定义细节 | 部分定义 | [layout.md](runtime/layout.md) §3 / §4 | 变量名、类型、值、读写语义等一般定义留待类型系统/变量语义相关文档补全后另行实现；**模块变量环境专用部分定义已落地**——var_desc = `biu_tuple` size 2（`value[0]` = biu_bytes 变量名、`value[1]` = 变量值），builtin module 的 14 个模块变量即按此填充（[builtin.md](builtin.md) §3 变量表），**builtin 锚点按名解析即经此约定**（Any / TypeSpec / TypeExp / Interface / Union / Intersection，见 [builtin.md](builtin.md) §4）；本阶段仅提供创建原语（`biu_var_create`，槽位清零） |
| module 对象构造期填充 | builtin 已完成 | [layout.md](runtime/layout.md) §6.1、[builtin.md](builtin.md) §5 | **builtin module 的 init 入口已完整填充**：`body[0]` = 「builtin」名称、`body[1]` = closure（14 个 var_desc 模块变量）、`type` = builtin.Module（旧约定「构造 builtin module 时 type 可能尚未填充」已解除）；一般模块的 init 填充属代码生成阶段工作（init 契约：callee 传入不完全对象、返回构造好的对象） |

## 5. 运行时-GC

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| PERFECT_HEAP | 默认关闭 | [gc.md](runtime/gc.md) §9 | 开启路径（`mi_heap_visit_blocks` 内释放块）尚未经 bring-up 验证；验证后默认开启 |
| GCLoop 独立线程化 | 未实现 | [gc.md](runtime/gc.md) §6.3 / §9 | 当前单线程直接调用 `GCCollect`；GCLoop 独立线程 + `releaseGCState` 负责 join 属多线程工作 |
| 多 GCState 扩展 | 未实现 | [gc.md](runtime/gc.md) §1 / §9 | 跨线程共享对象暂不支持（单线程隔离模型）；未来按每线程 GCState 扩展 |
| 扩展对象 `body[0]` 指针约束 | 设计约束 | [gc.md](runtime/gc.md) §3.4 / §9 | 统一遍历下 `body[0]` 会被当作 GC 指针遍历；若存原生扩展体指针，该对象在收集期间不得可达（或须存放 GC 指针）；扩展对象机制的后续设计须纳入此约束 |
| `biu_runtime_create_module` | 未实现 | [gc.md](runtime/gc.md) §2.6、[runtime.md](runtime/runtime.md) §3 | 仅声明导出符号（模块创建 API 规划中） |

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
| 内建函数与内置库 | 部分实现 | [runtime.md](runtime/runtime.md) §3、[builtin.md](builtin.md) §5 | **builtin 模块的两个标准入口已实现**（`biu_module$init$builtin` / `biu_module$macro$builtin`，见 [builtin.md](builtin.md) §5），**builtin 内容对象已构造并填充 closure**（元类型实体 + Bool 枚举 + False/True 符号，见 [builtin.md](builtin.md) §3）；`ctx->builtins` 锚点迁移已完成（init 填充 module 对象）；函数调用协议与类型系统已落地，内建函数实现可基于此展开（函数对象布局见 [layout.md](runtime/layout.md) §5.1、函数描述对象 / 参数描述对象见 [type_sys.md](type_sys.md) §2/§4、`biu_call` 装配见 [call.md](runtime/call.md)） |
| 模块加载与 package 资源访问 | 未实现 | [runtime.md](runtime/runtime.md) §3 | 与 [module.md](module.md) §6 的 `ModuleResolver` / `Package` 对接方向 |
| 代码生成符号约定 | 待展开 | [runtime.md](runtime/runtime.md) §3、[layout.md](runtime/layout.md) §6.2 | module 的 init / 宏入口符号已定（`biu_module$init$*` / `biu_module$macro$*`），其余符号约定待代码生成阶段展开 |

> 以上为规划记录，**不构成承诺**；实施时以源码为准并同步本文档与对应规格文档。

## 8. 文档维护约定

- 本文件是**留空项总表**：各文档中的留空 / 未实现 / 待办章节（[type_sys.md](type_sys.md) §16.3、[call.md](runtime/call.md) §6、[gc.md](runtime/gc.md) §9、[module.md](module.md) §6、[layout.md](runtime/layout.md) §3 / §6.1、[runtime.md](runtime/runtime.md) §3、[macro.md](grammar/macro.md) §2 / §3.2、[parser.md](grammar/parser.md) §8 / §9、[compile.md](compile.md) §5 / §6 / §10、[cli.md](cli.md) §6、[PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §7）保留原文并交叉引用本文件。
- 新增留空 / 未处理事项时：先在对应规格文档标注，再在本文件登记（事项 | 状态 | 位置引用 | 说明）。
- 事项完成后：将本文件对应行标记完成（或移除），并同步对应规格文档。示例（请求 G 的完成形态）：宏语句语义检查注册已完成——本文件 transform 管线行与 [compile.md](compile.md) §5 同步为「四条内置 macro 语句规则注册于 transforms 表，`CompileContext::runTransforms` 管线驱动」；macro-import 语句格式行同步为「已定义（实际加载未实现）」，对应 [macro.md](grammar/macro.md) §2.8。
