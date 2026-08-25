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
| LLVM 集成 | 未接线 | [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §1 / §7、`CMakeLists.txt` | `${llvm_libs}` 未定义（链接实际仅 `pcre2-8`）；接入需补 `find_package(LLVM)` 等配置 |
| demo.biu 测试驱动 | 硬编码路径 | [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §7 | `main.cpp` 读取原始绝对路径 `/home/azurity/projects/toys/mobius-bootstrap/cbiuc-2026-2/demo.biu`，其他机器上运行会找不到文件 |
| `VERISON_STRING` 拼写错误 | 历史遗留 | [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §7 | `config.h.in` 中 `VERISON_STRING` 为历史拼写错误（当前未被源码引用，改名无破坏性） |

## 2. 运行时-调用协议（call）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| 可变参数表示 | 未定义 | [call.md](runtime/call.md) §4.1 步骤 5 / §6 | 位置参数超出参数描述范围时，正确行为是构造**列表**类型可变参数对象；功能留空，当前报「越界」错误 |
| 命名可变参数表示 | 未定义 | [call.md](runtime/call.md) §4.1 步骤 6 / §6 | 未知名参数时，正确行为是构造**字典**类型可变参数对象；功能留空，当前报错 |
| 泛型函数描述对象未特化直接调用 | 报错（正确语义） | [call.md](runtime/call.md) §4.1 步骤 2 | spec_desc 非空且未先经 `biu_type_spec` → 报错「泛型函数描述对象未特化」；**类型特化的函数描述对象已支持**（extendType 分派） |
| 特化参数约束惰性消解 | 当前实现 | [call.md](runtime/call.md) §4.2、[type_sys.md](type_sys.md) §16.1 | 逐参数惰性消解（`biu_resolve_param_constraint`，避免装配期未挂载持久临时对象）；未来可整表预填充 + 缓存 |
| `ctx->error` 哨兵 | 当前实现 | [call.md](runtime/call.md) §6 | 现阶段仅作非 NULL 标志；未来替换为真实异常对象 |

## 3. 运行时-类型系统（type_sys）

| 事项 | 状态 | 位置引用 | 说明 |
|---|---|---|---|
| vTable 全局缓存 hash 表 | **已接线** | [type_sys.md](type_sys.md) §9.4 / §16.1、[call.md](runtime/call.md) §3 | `call_ctx.vtableCache` = pin=true 的 `biu_hash_map`，`biu_call_ctx_init` 初始化时立即分配（无惰性创建）；键 = fromType+toType 指针拼接的 `biu_bytes`；`biu_vtable_get` 命中恒等 / 未命中生成缓存 / 无效对 NULL 不缓存 / 缓存 NULL 降级不缓存 |
| vTable 引用计数接线 | **已接线** | [type_sys.md](type_sys.md) §9.4、[gc.md](runtime/gc.md) §4.4 | 头部后计数槽 refcount：bit31 cache-managed 标志 + 低 31 位引用计数；`createGCIface` retain；`releaseGCItem` IFACE 分支指针等值匹配 → release → rc 归 0 → 移除缓存条目（save/restore args 槽）；context 契约：可能有 iface 被回收时 context 须为 `call_ctx *` |
| 可变参数表示 | 未定义 | [type_sys.md](type_sys.md) §3 / §16.3 | 可变参数在参数描述对象中的表示未定义；涉可变参数判定分支保守按「无可变参数」处理 |
| 外层 scope 参数名表 | 不携带 | [type_sys.md](type_sys.md) §8.2 / §16.3 | type_spec 不携带外层 scope 参数名表，`biu_fill_type_var` 外层仅按位置对应（文档注明为后续工作） |
| 接口描述表可读写性 tag 语义 | 未定义 | [type_sys.md](type_sys.md) §16.3、[gc.md](runtime/gc.md) §2.4 | tag 字段定义见 gc.md；读写性语义（读/写/读写）由语言层后续定义 |
| 成员预填充函数内容 | 留空 | [type_sys.md](type_sys.md) §16.3 | 类内初始化语句的编译产物（§5.5）依赖代码生成阶段；当前以 mock 测试覆盖流程 |
| `builtin.None` / `builtin.Any` 实体对象 | 部分完成 | [type_sys.md](type_sys.md) §14 / §16.3、[builtin.md](builtin.md) §3 | 除 None 外全部 builtin 内容对象已由 `biu_module$init$builtin` 构造并填充 module closure 变量环境（Any / Class / Func / TypeSpec / TypeVar / Enum / Symbol / Interface / TypeExp / Module 元类型实体 + Bool 枚举 + False/True 符号，见 [builtin.md](builtin.md) §3/§5）；None 仍为 C NULL 占位；Any 经 `ctx->builtins`（builtin module 对象，init 填充）按名解析 |
| `ctx->builtins` 锚点迁移 | **已完成** | [type_sys.md](type_sys.md) §1 / §16.1、[call.md](runtime/call.md) §3、[builtin.md](builtin.md) §4 | `call_ctx.builtins` = biu_ptr（默认 NULL，init 入口填充为 builtin module 对象）；类型检查按规范变量名（Any / TypeSpec / TypeExp / Interface / Union / Intersection）经 module closure 变量环境解析（[builtin.md](builtin.md) §4）；Union / Intersection 锚点变量待 builtin 定义后自动生效 |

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

- 本文件是**留空项总表**：各文档中的留空 / 未实现 / 待办章节（[type_sys.md](type_sys.md) §16.3、[call.md](runtime/call.md) §6、[gc.md](runtime/gc.md) §9、[module.md](module.md) §6、[layout.md](runtime/layout.md) §3 / §6.1、[runtime.md](runtime/runtime.md) §3、[macro.md](grammar/macro.md) §2 / §3.2、[parser.md](grammar/parser.md) §8 / §9、[PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §7）保留原文并交叉引用本文件。
- 新增留空 / 未处理事项时：先在对应规格文档标注，再在本文件登记（事项 | 状态 | 位置引用 | 说明）。
- 事项完成后：将本文件对应行标记完成（或移除），并同步对应规格文档。
