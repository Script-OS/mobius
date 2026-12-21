# Mobius 函数调用协议参考（call）

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt` 的调用协议层）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biu_rt/call.h` / `call.c`；`BIU_FN` 类型定义于 `src/biu_rt/runtime.h`（同时作为 `biu_object.finalizer` 的类型），动态库目标 `biu_rt`。
> 运行时整体定位见 [runtime.md](runtime.md)；GC 底层对象结构见 [gc.md](gc.md)；虚拟栈帧 / closure / var_desc 的布局见 [layout.md](layout.md)；函数描述对象 / 参数描述对象等类型系统对象见 [type_sys.md](../type_sys.md)。

---

## 1. 定位

函数调用协议规定**任意一个函数的标准接口格式**（`BIU_FN`）、**调用方/被调用方职责划分**、**运行时基础上下文 `runtime_ctx`**、**参数装配辅助函数 `biu_call`**。协议层叠在布局层与类型系统之上——函数对象布局见 [layout.md](layout.md) §5.1，函数描述对象 / 参数描述对象（类型系统对象）见 [type_sys.md](../type_sys.md) §2 / §4，虚拟栈帧 / closure / var_desc 见 [layout.md](layout.md) §2-§4。

## 2. 标准函数接口 `BIU_FN`

```c
typedef biu_ptr (*BIU_FN)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);
```

参数语义：

| 参数 | 含义 | 约束 |
|---|---|---|
| `ctx` | 函数运行时基础上下文（§3）：存储各类需要全局传递的信息，无须使用全局变量管理 | **应当保证非 NULL** |
| `callee` | 实际被调用的对象（函数对象，布局见 [layout.md](layout.md) §5.1） | **应当保证非 NULL** |
| `args` | 指向一个 `biu_tuple` 对象，其数组元素为按顺序填充的全部实际调用参数 | **应当保证非 NULL**（空调用传非 NULL 的空 `biu_tuple`） |

> 旧两参格式（`args` + `context`）已**弃用并移除**（亦见 [gc.md](gc.md) §2.5）。当前唯一的标准函数接口即上述三参形式。

### 2.1 职责划分

- **调用方**（调用一个函数的一方）负责保证 `callee`、`args` 在函数调用完成前**可被 GC 标记、不被释放**：
  - `args` 通过**添加到虚拟栈**（自装配开始即挂载于调用方帧的 `value[2]`，`BIU_FRAME_ARGS`）实现；
  - 当 `self`、`callee` 是**临时对象**时，也应添加到虚拟栈（挂载于调用方帧的空闲 var 槽，编译期预留约定）。
- **被调用方**（BIU_FN 本身）负责虚拟栈帧生命周期：
  - 函数开始时**创建一个虚拟栈帧**（`biu_frame_create`）并**挂链**（`biu_frame_link(ctx->callerFrame, myFrame)`，见 [layout.md](layout.md) §2.3）；
  - 函数结束时**断链**（`biu_frame_unlink(ctx->callerFrame)`）并释放（断链后由 GC 回收）。
- **代码生成产物同样遵守本协议**：`$IR/func` 生成的 `func.func` 经 ops 组件的三个原语完成上述动作（`ops.h` §8，[layout.md](layout.md) §2.5）——入口 `biu_frame_current` 存下调用方帧 → `biu_frame_enter` 建帧 + 挂链 + 把 `ctx->callerFrame` 切到本帧 → 语句降级 → 出口 `biu_frame_leave` 断链 + 还原 `ctx->callerFrame`。帧内临时槽即表达式的求值栈（[grammar/exp.md](../grammar/exp.md) §9）。
- **短路分支由生成代码实现**：`and` / `or` 的真值判定与分支是 `ops` 的 `biu_bool_test` / `biu_bool_normalize` + 生成代码里的显式 CFG 短路分支（`cf.cond_br` / `cf.br`，[grammar/exp.md](../grammar/exp.md) §9.5），调用协议本身不感知短路——`biu_call` / `biu_new` 只是被调用的那一侧。
- **语言层调用入口 `biu_invoke`**（`ops.h` §9）：`commonExp` 的 `FuncCall` 求值不直接调 `biu_call`，而是经 `biu_invoke(ctx, callee, args, kwargs)` 分派——`biu_class_of(callee) != NULL`（class 或 raw 为 class 的类型特化对象）→ **`biu_new`（实例化，§5.6 of [type_sys.md](../type_sys.md)）**，否则 → **`biu_call`**。这条判据与 `biu_new` / `biu_call` 各自的前置校验一致；将来出现其它可调用种类（interface / type_exp）需在此扩展。`args` / `kwargs` 的约定与 `biu_call` 相同（kwargs = 成对 `(biu_bytes 名, 值)` 的元组，NULL = 无具名实参），由生成代码用 `biu_tuple_new` / `biu_tuple_set`（`ops.h` §9）装配到帧槽后传入（[grammar/exp.md](../grammar/exp.md) §9.5）。

### 2.2 `BIU_FN` 同时作为终结器类型

`biu_object.finalizer` 字段的类型即 `BIU_FN`（三参形式）。GC 回收对象时以如下形态调用终结器（见 [gc.md](gc.md) §4.2）：

```c
obj->finalizer((runtime_ctx *)context, (biu_ptr)obj, (biu_ptr)state->emptyTuple);
```

- `ctx == context`：`GCCollect` / `GCLoop` 传入的 `context` 参数**透传**（`runtime_ctx *`）——回收路径以调用方提供的运行时上下文调用终结器：调用方应传入非 NULL 的 `runtime_ctx`（如正在执行的运行时上下文），终结器可据此访问调用信息；`context` 为 NULL 时终结器收到 NULL（调用方责任）；
- `callee == obj`：被终结的对象本身；
- `args == state->emptyTuple`：**非 NULL 的空 `biu_tuple`**——「args 应当保证非 NULL」的协议要求对终结器同样成立。`emptyTuple` 是每个 `GCState` 持有、创建时 pin 固定、全程复用的单例空元组（见 [gc.md](gc.md) §6.1）。

### 2.3 被调侧 `callee` 的三个用途

`BIU_FN` 的 `callee` 就是**本函数对象**，被调方因此不需要任何「当前函数」运行期状态：

| 用途 | 原语 |
|---|---|
| 取定义处 closure（`def` 的闭包链） | `biu_callee_closure(ctx, callee)` |
| 取 self 解析 `Self` 约束（调用期） | `biu_func_obj_self_source(callee)`（[layout.md](layout.md) §5.1） |
| `super(type, …)` 取当前实例 | `biu_super(ctx, callee, cls, args)`（[grammar/class.md](../grammar/class.md) §7.1） |

**成员预填充函数**另有一条内部 ABI 约定：`biu_run_prefill` 以
`args = (实例, 填充后成员索引表, 所属 class)`（3 项）调用预填充体；第 3 项用于
**派生** `__init__` 副本（`biu_get(cls, "__init__")` → `biu_func_obj_derive`），
使 `__init__` 只需一份函数体（[grammar/class.md](../grammar/class.md) §7）。

## 3. 运行时基础上下文 `runtime_ctx`

`runtime.h` 中前置声明 `typedef struct runtime_ctx runtime_ctx;`，完整定义在 `call.h`（标准 C 惯用法，避免头文件循环依赖）：

```c
struct runtime_ctx
{
    GCState *state;         // GC 上下文（biu_call 构造临时对象需要；「包括但不限于」允许追加字段）
    biu_ptr operatorSymbols; // builtin.Operator 的符号表元组（builtin init 填充；ops.h §8 按位置直取）
    biu_tuple *callerFrame; // 调用方虚拟栈帧（帧链接与 args 挂载使用；应保证非 NULL）
    biu_ptr builtins; // builtin module 对象锚点（biu_ptr；NULL = 未注册 → 类型判定保守降级；由 builtin 模块 init 入口填充，见 builtin.md §5.1）
    biu_ptr exception;      // 唯一异常/错误载体（NULL = 无；docs/runtime/exception.md）
    biu_ptr exceptionTrace; // raise 站点 trace（file / line / col / frameDepth）
    biu_ptr exceptionRoot;  // 内部 GC 根（pin tuple）
    uint32_t entryDepth;    // import 嵌套深度；0 = 程序入口边界
    biu_object *vtableCache; // 全局 vTable 缓存：biu_hash_map（pin=true 保活，见 type_sys.md §9.4）；
                             // biu_runtime_ctx_init 初始化时立即分配（NULL = 未初始化 / 初始化时 state 为
                             // NULL / 分配失败 OOM → biu_vtable_get 降级为不缓存直接创建）；
                             // key = fromType+toType 指针拼接的 biu_bytes，值 = 对应 vTable
    biu_object *moduleCache; // 模块实例缓存：已 import 的 module 实例（biu_hash_map，pin=true 保活，
                             // 结构与契约见 §3.1）；biu_runtime_ctx_init 初始化时立即分配（NULL = 未初始化 /
                             // 初始化时 state 为 NULL / 分配失败 OOM → biu_module_cache_put/get 降级）；
                             // 读写 helpers 见 src/biu_rt/module_cache.h（消费方 = ops：biu_import 缓存 /
                             // 根 builtin 锚点索引 / biu_get 子模块探测，见 src/biu_rt/ops.h 与
                             // runtime.md §2）；根 builtin 的身份仍以 ctx->builtins 为准
    size_t programArgc;     // 启动参数个数（含 argv[0] 程序名槽位；build = OS argc，run = 1 + post-- 数）；仅保存，无语言读取 API
    const char *const *programArgv; // 启动参数（argv[0] = build 可执行文件路径 / run 的 <module> 原文；调用方内存，至少存活到入口 init 返回）
};
```

- `programArgc` / `programArgv` 保存运行期启动参数（`biu_runtime_run_module_with_args` 设置；`biu_runtime_run_module` 调用时为空）；本次不新增 Mobius 语言级读取 API。
- 存储调用时必要的信息，包括但不限于 caller 的虚拟栈帧、builtin 锚点（`ctx->builtins` = 本 ctx 的 canonical builtin module 对象，init 入口填充；根 `builtin` import 复用该对象，不创建第二个 builtin；锚点按名解析见 [type_sys.md](../type_sys.md) §16.2 / [builtin.md](../builtin.md) §4）。
- `error` 已删除；`exception` 是唯一异常/错误状态（NULL = 无），`exceptionTrace` 提供位置，`exceptionRoot` 是内部 GC 根，`entryDepth` 保护 import 的入口边界（[exception.md](exception.md)）。
- **`void biu_runtime_ctx_init(runtime_ctx *ctx, GCState *state)`**：运行时上下文初始化——清零全部字段、设置 `state`；`state` 非 NULL 时**立即分配** `vtableCache` 与 `moduleCache`（pin=true 的 `biu_hash_map`，hash/eq 固定为 `biu_hash_map_hash_bytes` / `biu_hash_map_eq_bytes`，无惰性创建）。分配失败 → 相应字段保持 NULL（缓存为优化而非必需：`biu_vtable_get` 遇 NULL 降级不缓存；`biu_module_cache_put/get` 遇 NULL 降级失败/未命中，见 §3.1）。`ctx == NULL` → no-op。

## 3.1 moduleCache（模块实例缓存）

`runtime_ctx.moduleCache` 为**已 import 的 module 实例缓存**——**消费方 = ops 组件**：`biu_import`（import 缓存优先，命中不重复执行 init）与 `biu_get`（module 子模块探测，命中优先于模块变量），契约见 `src/biu_rt/ops.h`（§5 / §2，总览见 [runtime.md](runtime.md) §2 ops 组件）；语言层 import 语句已接线：编译期经 `ModuleResolver` 逐前缀解析并生成 `biu_import` 链（**从 package 层起**）+ `biu_scope_define`（见 [grammar/import.md](../grammar/import.md) §5）。根 `builtin` 的 canonical 身份由 `ctx->builtins` 持有：锚点存在时 `biu_import` 直接返回锚点，并尽力把根表 `builtin` 条目对齐到该对象，缓存不能产生第二个 builtin。实现位置：`src/biu_rt/module_cache.h` / `module_cache.c`（消费 `biu_hash_map` 现成 API，见 [hash_map.md](hash_map.md)）。

**结构**：按模块名段（`.` 分隔）分层的**嵌套 `biu_hash_map` 树**（trie）。根表即 `ctx->moduleCache`；每层 key = 完整模块名的一段（`biu_bytes` 段名，GC 对象，hash/eq = `biu_hash_map_hash_bytes` / `biu_hash_map_eq_bytes`），路径拼接 = 完整模块名：

```
put "pkg.foo.bar" →
  根表 { "pkg" → 条目 } → 子表 { "foo" → 条目 } → 子表 { "bar" → 条目（叶）}
```

**首层 = package 名（跨包唯一性）**：完整名恒为**规范 module 名**（[module.md](../module.md) §5.4：`package.name + "." + parts…`），故 trie 的第一层就是 package——`pkgA.mod` 与 `pkgB.mod` 落在两棵独立子树，同名叶段互不共享条目。`biu_import` 链因此**从 package 层起**：`biu_import(NULL, "pkgA", init)` 构造 package 段——包根有可选实现文件 `<package name>.biu` 时 `init` 为该实现的 init，无实现时传 NULL（目录型空白 module）→ `biu_import(pkgA, "mod", init)` 得到 `body[0] = "pkgA.mod"`。唯一无 package 段的名字是 runtime 内置的 `builtin`（全局名，直接位于根表）；其根条目受 `ctx->builtins` canonical 锚点约束，不能成为第二个 builtin 实例。实现位置：`src/biu_rt/module_cache.h` / `module_cache.c`（消费 `biu_hash_map` 现成 API，见 [hash_map.md](hash_map.md)）。

**条目形状（全部条目统一）**：每条目值 = **长度 2 的 `biu_tuple`**：

| 槽 | 含义 |
|---|---|
| `value[0]` | 该路径前缀的 **module 实例**（module 对象本身）；纯路径容器、该名尚未导入 → **NULL**（如只导入 `pkg.foo.bar` 时，`pkg` / `pkg.foo` 条目的 value[0] 为 NULL） |
| `value[1]` | **子模块 hash 表**（`biu_hash_map`）；叶子条目 = **空表**（每条目均预建，形状恒一——可容纳「容器 module 已导入 + 更深子模块并存」） |

**helpers**（契约详见 `module_cache.h` 注释）：

- `bool biu_module_cache_put(runtime_ctx *ctx, biu_object *module)`——按 module 自身完整名（`body[0]` = `BIU_MODULE_NAME_FIELD`，`biu_bytes`；名取自对象本身，调用方无需传名）逐段插入。同名重复 put → `value[0]` **更新为最新实例**、既有子表 `value[1]` **保留**（不整体替换条目）。失败返回 false（表保持失败前状态）：`ctx` / `moduleCache` 为 NULL（未初始化 / 初始化时 state 为 NULL / OOM）、入参非法（非 module 对象、缺名槽、名非 bytes、名空或含空段如 `a..b` / `.a` / `a.`）、`ctx->callerFrame` 为 NULL、中途分配失败。
- `biu_object *biu_module_cache_get(runtime_ctx *ctx, biu_bytes *name)`——按完整模块名逐段寻径，命中返回叶条目 `value[0]`（已导入实例）；该名本身未导入（纯路径容器 value[0] = NULL）/ 路径中断 / 名非法（空名 / 空段）/ `ctx` 或 `moduleCache` 为 NULL / `ctx->callerFrame` 为 NULL → **NULL**（=「该名尚无已导入实例」）。

**ctx 契约**：put/get 内部调用 `biu_hash_map_*`（hash/eq 经 `BIU_FN` 挂载 `ctx->callerFrame->value[2]`）→ 与 hash_map 同契约：**要求 `ctx->callerFrame` 非 NULL**，否则 put false / get NULL。

**GC 可达性与 pin 纪律**：根表 pin=true → 每轮 PREPARE 重灰，整树（条目 tuple → 子表 / module 实例）随标记遍历保活——**子表与 module 实例无需各自 pin**。helpers 内新建的每个对象（段名键、条目 tuple、子表）一律 **pin=true 创建**——被本 helper 持用期间任意时刻 GC 均不可回收；**用毕立即 `unpinGCItem`**，且仅发生在两种时刻之一：(a) 已挂接入 pin=true 根表可达链（unpin 后由标记遍历保活）；或 (b) 已不再被使用（查询键）。正确性不依赖 GC 收集时机（GC 可在任意点触发：对象存活期内恒 pin 或恒可达，**不存在「unpin 瞬态」窗口**）；中途失败对已创建未挂接的 pin 对象逐一 unpin 后返回（防 pin 泄漏——pin 对象永不回收），表保持失败前状态。调用方责任：put 的 module（含其 body[0] 名）/ get 的 name 在调用期间须保持可达（helpers 不 pin/恢复入参对象的 GC 状态，与全仓 C API 惯例一致）。

**降级**：`moduleCache` 为 NULL（未 init / init(state=NULL) / 分配失败 OOM）→ put false、get NULL（消费方按「缓存不可用」处理，行为不变）。

**测试基准**：`test/module_cache_test.cpp`（Catch2，12 用例，oracle 本节）覆盖：init 分配根表（含 state=NULL 降级）、单段 / 多段 put-get 恒等、`get(容器名)` = NULL、先深后容器与逆序两序、前缀共享树（白盒各层 key 与条目形状）、同名重 put（更新 value[0]、保留子表）、叶子条目 value[1] = 空表、非法入参拒绝（表不被污染）、未 init / state=NULL 降级、GC×2 后整树存活、**静止态 pin 纪律**（操作后遍历全树：仅根表 unpin==false，键/条目/子表/实例均 unpin==true——helpers 无 pin 泄漏、无 unpin 瞬态残留；GC×2 后仍存活，见 §3.1「GC 可达性与 pin 纪律」）。

## 4. 参数装配辅助函数 `biu_call`

```c
biu_ptr biu_call(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);
```

- `callee`：被调用目标（函数对象，布局见 [layout.md](layout.md) §5.1）。
- `args`：实际的**非命名参数**输入（`biu_tuple`）。
- `kwargs`：实际的**命名参数**输入（`biu_tuple`，成对排列 `(biu_bytes 参数名, 值)`）；`NULL` 表示无命名参数。
- 返回被调用函数的返回值；出错时返回 NULL 并置 `ctx->exception`（§4.3）。

### 4.1 算法步骤

1. **校验**：`ctx` / `callee` / `args` 非 NULL、`ctx->state` / `ctx->callerFrame` 非 NULL、`args` 为 `biu_tuple`、帧容量 ≥ `BIU_FRAME_VAR_BASE`、`kwargs`（非 NULL 时）为 `biu_tuple` 且元素数为偶数；违规 → 报错返回 NULL（防御性检查；协议「应当保证」由调用方遵守）。
2. **取函数描述对象并按 extendType 分派**：`desc = callee->type`（callee 须为 `biu_object` 且 `desc` 亦为 `biu_object`，否则报错「callee 不是函数对象」；函数对象布局见 [layout.md](layout.md) §5.1，函数描述对象布局见 [type_sys.md](../type_sys.md) §2）：
   - `desc->extendType == BIU_FUNC_EXTEND_TYPE` → `rawDesc = desc; env = NULL;`；若 `body[BIU_FUNC_SPEC_DESC_FIELD]`（类型特化参数描述，经 `biu_slot_ptr` 读取）非空 → 报错「**泛型函数描述对象未特化，须先经 biu_type_spec**」；
   - `desc->extendType == BIU_TYPE_SPEC_EXTEND_TYPE` → **类型特化的函数描述对象（已支持）**：`rawDesc = body[BIU_TYPE_SPEC_RAW_FIELD]`（须为 `biu_object`、`extendType == BIU_FUNC_EXTEND_TYPE` 且其 spec_desc 非空，否则报错「callee 不是标准函数对象」），`env = desc`（函数自身特化实参环境，步骤 5/6/7/9 两层消解参数约束）；
   - 其余 extendType → 报错「callee 不是标准函数对象」（可调用性经 **extendType 分派**识别，不再比对 `builtin.Func` 锚点；见 [type_sys.md](../type_sys.md) §2 / §7）。
3. **取实际函数指针与参数描述**：`paramDesc = (biu_tuple *)object_get_field(rawDesc, BIU_FUNC_ARG_DESC_FIELD)`（NULL 视为零参数——任何实际参数都越界；须为 `biu_tuple` 且 `size` 为 `BIU_PARAM_STRIDE` 的倍数；参数描述对象布局见 [type_sys.md](../type_sys.md) §4）；`nativePtr = object_get_field(rawDesc, BIU_FUNC_PTR_FIELD)` 须为 `biu_native`，`fn = ((biu_native *)nativePtr)->value`；native / 指针缺失 → 报错。

    **3.1 类特化环境与 Self 来源**：调用装配先取 `selfSource = biu_func_obj_self_source(callee)`（`body[1]` 的 `self_type` 槽优先，否则回退 `body[0]` 的 `self` 槽）。再取 `classType = biu_class_env_of(selfSource)`：若它是 `type_spec` → `classEnv = classType`、`classRaw = biu_class_of(classType)`；若它是 raw class → `classEnv = NULL`、`classRaw = classType`；否则两者 NULL。`env` 是函数自身特化环境（待调函数对象的 type_spec），`classEnv` 是外层类特化环境，步骤 5/6/7/9 一起交给两层消解。
4. **构造最终参数对象** `final`（容量 `N = paramDesc->size / 3`）：若 `kwargs == NULL` 且 `posArgs->size == N` → 直接复用 `posArgs`（免分配；全部槽位将在步骤 5 填满，无需初始化）；否则新建 `createGCTuple(state, false, N)` 并**以全 F 哨兵指针 `BIU_PTR_UNFILLED`（`(biu_ptr)UINTPTR_MAX`）填满全部槽位**标记「未填」。哨兵与真实 GC 指针不可能冲突（mm 堆分配按 8 字节对齐，`0xFF..FF` 不可能是合法堆指针）；GC 遍历子引用时显式跳过该值（见 [gc.md](gc.md) §3.4）。「显式传 NULL」与「未填」由此区分（默认值阶段需要）：显式 NULL 是真实空指针（≠ 哨兵），未填槽位保持哨兵。**`final` 一经确定（无论复用 `posArgs` 还是新建）立即挂载**：`ctx->callerFrame->value[BIU_FRAME_ARGS] = final`——装配期（默认值工厂执行、可能触发 GC）final 始终经帧可达，不依赖新对象首周期灰队列保护；装配失败时复位挂载后报错（步骤 5-7 统一走单点复位）。
5. **位置填充**：按序 `for i in [0, posArgs->size)`——`i >= N` → 报错「越界」（**可变参数→列表对象暂不支持**，功能留空）；否则 `final->value[i] = posArgs->value[i]`（写入即已填——值 ≠ 哨兵）、做类型检查（§4.2）。
6. **命名填充**：遍历 kwargs 成对 `(名字, 值)`——名字须为 `biu_bytes`；按名（内容匹配）在参数描述中查找，未知名 → 报错（**命名可变参数→字典对象暂不支持**，功能留空）；目标位已被占（`final->value[j] != BIU_PTR_UNFILLED`，位置参数已填或先前命名已填）→ 报错「不允许覆盖已填充的项」；否则填入（写入即已填）并做类型检查。
7. **默认值**：对未填槽位（`final->value[j] == BIU_PTR_UNFILLED`）——参数描述 `value[j*3+2]` 为 NULL（无默认值工厂）→ 报错「缺少必需参数」；有工厂则以 `(ctx, callee, (biu_ptr)ctx->state->emptyTuple)` 调用该 BIU_FN 取默认值填入（**callee 传被调函数对象本身**，让值参数默认 thunk 经 `biu_func_type_arg` / `biu_class_type_arg` 读取自身 / 外层类实际类型参数，并经 `biu_callee_closure` 读取定义处 closure；**args 非 NULL 空元组，与终结器同一约定**）；工厂返回 NULL 视为默认值即 NULL（写入即非哨兵，仍区分「未填」与「显式 NULL」）。工厂执行后若 `ctx->exception` 已置，装配失败、不再调用目标；否则对默认值执行与显式实参相同的约束检查与接口视图处理（下文 §4.2）。
8. **调用与复位**：`result = fn(ctx, callee, final)`（args 自步骤 4 起已挂载）→ `ctx->callerFrame->value[BIU_FRAME_ARGS] = NULL`（不用时复位）→ 返回 result。装配失败（步骤 5-7）路径：先复位挂载（遗弃的 `final` 交 GC 回收）再置错误并返回 NULL。

### 4.2 类型检查

每个参数按其参数描述中的类型信息做类型检查：

- 参数的类型信息来自参数描述 `value[n*BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]`，经 `biu_slot_ptr` 读取（防全 F 哨兵）——**槽位 NULL = `builtin.None`（严格：仅 NULL 值通过）**；**无约束显式写 Any**，不再「NULL 跳过」。
- **特化 / 泛型类方法的约束惰性消解**：`env`（函数自身 type_spec，可 NULL）与 `classEnv`（外层类 type_spec，可 NULL）一起经 `biu_resolve_param_constraint_envs(ctx, env, rawDesc, classEnv, classRaw, typeDesc, selfSource)` 消解（复合递归；见 [type_sys.md](../type_sys.md) §8.3）。函数自身环境优先，其次类环境；两者皆无且声明没有类型参数名表时保留旧语义（裸 `Self` 按当前类型，复合约束原样）。消解出错返回 NULL 且 `ctx->exception` 置位 → 装配失败；返回 NULL 无错 = None 约束（继续判定）。
- **`Self` 约束（步骤 3.1）**：被调函数对象的 **Self 上下文来源**经 `biu_func_obj_self_source` 读取——`body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]` 非 NULL 时优先（类方法 = 所属 class），否则回退 `body[BIU_FUNC_OBJ_SELF_FIELD]`（实例方法 = 实例），再经 `biu_self_type_of` 得 `selfType`（实例 → 其 class、class → 自身、类型特化 → raw class；其余 → NULL）。位置填充、命名填充与默认值校验都用同一个 `biu_resolve_param_constraint_envs`：不带名字的 `type_var`（= `Self`，[type_sys.md](../type_sys.md) §8.1）解析为 `selfType`。**没有特化环境、也没有类型参数名表且 `selfType == NULL` 时**，裸 `Self` 原样返回（既有失败路径）；有特化环境时无法解析的 `Self` 置错。
- 类型检查使用 `biu_obj_is_type(ctx, obj, type)` 实现（§5），判定规则见 [type_sys.md](../type_sys.md) §16.1——已按类型系统规则实现（实例 → 其类 / 基类链 / 接口 duck-type / type_exp / 符号量所属枚举等）。
- **接口约束视图**：参数装配经 `biu_apply_type_constraint(ctx, &arg, type)` 完成检查后的视图附加/移除——接口类型约束通过后把参数值包成透明 `biu_iface` 视图，非接口约束移除已有视图；同一接口视图幂等。`biu_call` 入口先 `biu_value_unwrap(callee)`，被调对象若来自接口约束位置按底层函数/类对象解释。
- 检查不通过 → 装配失败（`BIU_CALL_ASSEMBLY_FAIL`：复位挂载、置错误、返回 NULL）。

### 4.2.1 返回值约束校验（步骤 9）

调用实现 `fn(ctx, callee, final)` 返回之后、复位帧挂载之前执行：

- **取约束**：`ret = biu_slot_ptr(描述对象->body[BIU_FUNC_RET_FIELD])`。对**可调用**描述
  对象，该槽 `NULL` = 严格 `builtin.None` —— 因此内建 / 宿主函数必须由构造方**显式声明**
  返回约束（不关心返回类型时写 `Any`，**不能留空**；`biu_func_type_new` 的对象没有
  函数指针、根本不可调用，走不到本节）。
- **先消解**：与参数约束**同一个**消解函数、同一份 `env` / `rawDesc` / `classEnv` / `classRaw` / `selfSource` ——
  `ret = biu_resolve_param_constraint_envs(ctx, env, rawDesc, classEnv, classRaw, ret, selfSource)`。
  函数自身或泛型类方法按对应 type_spec 把类型占位符换成实际类型；无占位符时原样返回。
- **再判定**：消解失败（`ret == NULL && ctx->exception != NULL`）→ 结果置 None；否则
  `biu_apply_type_constraint(ctx, &result, ret)` —— 不满足 → 置错、结果置 None；满足时
  接口返回约束把结果包成透明接口视图，非接口约束移除视图。
- **没有特例**：`None`（NULL）能否通过完全由 §5 / [type_sys.md](../type_sys.md) §16.1 的
  既有规则决定（`NULL` 是所有类型的扩展）。因此裸 `return` 与「执行到函数体结束」的
  None 在具体类型约束下**通过**，而 `-> None`（该槽为 NULL）**拒绝**任何非 NULL 结果。
- **只置不清**：调用前 `ctx->exception` 已置（函数体内先前失败）时**不校验**、也不清除已有
  错误，避免用返回值错误掩盖上游错误。
- **保活**：消解与判定可能分配，故先把 `result` 挂到 `ctx->callerFrame->value[BIU_FRAME_ARGS]`
  （步骤 4 起该槽承载 `final`，本就参与 GC 根扫描），结束后复位为 `NULL`。

### 4.3 错误语义

- 出错：`biu_call` 返回 NULL，且 `ctx->exception` 保存通用 `builtin.Exception`（旧错误路径）或显式异常对象。
- 成功：不新增异常；已有异常因粘性保持。
- 异常/错误统一由 `ctx->exception` 承载；ops 入口不清空。

## 5. 类型检查辅助函数

```c
bool biu_obj_is_type(runtime_ctx *ctx, biu_ptr obj, biu_ptr type);   // obj 是否是 type 的实现
bool biu_type_is_type(runtime_ctx *ctx, biu_ptr type, biu_ptr base); // type 是否是 base 的扩展
```

- 声明已自 call.h **迁入** `src/biu_rt/type_sys.h`（call.h 包含 type_sys.h 保持可见），实现位于 `src/biu_rt/type_sys.c`——完整判定规则（`ctx->builtins` 锚点 + extendType 分派、基类链、接口 duck-type、type_exp、函数描述对象逆变协变等）见 [type_sys.md](../type_sys.md) §16.1。`ctx->builtins` = builtin module 对象（NULL = 未注册 → 保守降级）；**NULL = `builtin.None`（严格），无约束用 Any**（不再用 NULL 描述无约束）。
- `biu_call` 的参数类型检查即经 `biu_obj_is_type(ctx, ...)` 完成（§4.2）；类型槽 NULL = `builtin.None`（严格），无约束显式用 Any。
- **`biu_call` 的运算符分派消费方**：`biu_call_op(ctx, op, left, right)`（[type_sys.md](../type_sys.md) §5.2.2）是运算符重载的分派入口——它查 `__op_table` 逆序匹配 `op_impl_list` 后，**按类方法调用的格式调用 `biu_call`**：**不改写任何 self / Self 上下文槽**（实现按类方法存放，Self 上下文 = 承载实现的类），全部操作数作位置实参（二元 2 个：左、右；一元 1 个：左）；条目为函数描述对象时先包一层函数对象作 callee。因此 §4.1 步骤 3.1 的 `selfType` 求取与 `Self` 消解（取自条目的 Self 上下文槽）正是运算符重载约束校验所依赖的环节。

## 6. 已知限制与待办

> 本节的留空 / 待办事项已统一收录于 [roadmap.md](../roadmap.md)（总表），随实现进度同步更新。

1. **可变参数暂不支持**：位置参数超出参数描述范围时，正确的行为是构造列表类型可变参数对象——**功能留空，暂不支持**（当前报「越界」错误）。
2. **命名可变参数暂不支持**：未知名参数的正确行为是构造字典类型可变参数对象——**功能留空，暂不支持**（当前报错）。
3. **泛型函数描述对象未特化直接调用 → 报错**：spec_desc（`body[BIU_FUNC_SPEC_DESC_FIELD]`）非空且未先经 `biu_type_spec` → 报错「泛型函数描述对象未特化，须先经 biu_type_spec」；**类型特化的函数描述对象（`extendType == BIU_TYPE_SPEC_EXTEND_TYPE`）已支持**——`biu_call` 经 extendType 分派识别并惰性消解参数约束（函数描述对象布局见 [type_sys.md](../type_sys.md) §2；特化对象见 §7）。
4. **类型检查已实现**：`biu_obj_is_type` / `biu_type_is_type` 已按类型系统规则实现（[type_sys.md](../type_sys.md) §16.1）；参数类型描述与返回值类型字段现按规则参与判定（参数约束逆变 / 返回类型协变见 [type_sys.md](../type_sys.md) §3）；**类型槽 NULL = `builtin.None`（严格），无约束显式用 Any**。
5. **特化 / 泛型类调用参数约束惰性消解**：泛型函数、泛型方法与泛型类方法逐参数经 `biu_resolve_param_constraint_envs` 惰性两层消解（函数自身 → 外层类；避免装配期未挂载持久临时对象）；未来可整表预填充 + 缓存。
6. **`ctx->builtins` = canonical builtin module 对象**：`runtime_ctx.builtins` 为 biu_ptr（默认 NULL，init 入口填充为 builtin module 对象）；同一 ctx 的根 `builtin` import 复用该对象，不创建第二个 builtin；锚点按名解析（[type_sys.md](../type_sys.md) §16.2 / [builtin.md](../builtin.md) §4）；NULL = 未注册 → 保守降级。
7. **错误状态**：`ctx->exception` 是唯一载体；旧错误写通用 Exception；不再有 `error` 哨兵。
8. **运算符重载分派已实现、生成未实现**：`biu_call_op`（[type_sys.md](../type_sys.md) §5.2.2）承接「查 `__op_table` → 逆序匹配 → 类方法调用」整条链路；**比较协议求值已实现**——六个比较符经 ops 的 `biu_compare` 分派 `Compare` 并推导 `builtin.Bool.True`/`False`（`src/biu_rt/ops.h` §6）；`__op_table` / `op_impl_list` 的**构造与写入**属代码生成阶段（`src/biuc` 尚未产出），`builtin.Int` 自身的 `Compare` 实现与算术仍留后续（[bigint.md](bigint.md)）。

## 7. 交叉引用与测试基准

- **特殊类型对象布局**：[layout.md](layout.md) §2-§4（虚拟栈帧 / closure / var_desc）与 §5.1（函数对象）；函数描述对象 / 参数描述对象及类型系统判定规则见 [type_sys.md](../type_sys.md)（§2 / §4 / §16.1）。
- **module 对象与编译产物入口**：[layout.md](layout.md) §6——module 的 init / 宏入口函数均为标准 `BIU_FN`（符号 `biu_module$init$*` / `biu_module$macro$*`，宏 `BIU_MODULE_INIT_SYMBOL` / `BIU_MODULE_INIT_FN` / `BIU_MODULE_MACRO_SYMBOL` / `BIU_MODULE_MACRO_FN` 定义于 `layout.h`）。
- **GC 底层结构与可达性**：[gc.md](gc.md) §3.4（tuple/object 子引用遍历）、§4.2（终结器调用形态）。
- **测试基准**：`test/call_test.cpp`（Catch2，26 用例，oracle 本节 + [type_sys.md](../type_sys.md) §2/§4）覆盖：函数对象布局导航（`type` → 6 槽函数描述对象 → native / 参数描述，布局定义见 type_sys.md §2/§4）、位置填充（含免分配复用）、越界错误、命名填充、未知名错误、覆盖已填项错误、默认值（工厂收到 `args == emptyTuple` 非 NULL）、缺少必需参数错误、类型检查无约束（类型槽 = Any → 任意值通过）、类型检查接线（类型槽 = 类约束 → 经 `biu_obj_is_type` 真实判定：匹配通过 / 不匹配装配失败）、**类型特化调用支持**（泛型函数描述对象 `G{T}` → `biu_type_spec` 特化 → `biu_call` 经 extendType 分派识别特化描述对象、参数约束经 `biu_resolve_param_constraint_envs` 惰性消解后判定：T=classX 实例通过 / classY 实例装配失败；泛型未特化直接调用报错；非 FUNC/TYPE_SPEC 描述对象 → 「callee 不是标准函数对象」）、调用期间 GC 可达性（临时 callee/self 挂载于帧 var 槽、args 经 `value[2]` 挂载 → 中途两轮 GCCollect 存活；卸载后两周期回收）、装配期帧挂载（默认值工厂内观测 `value[2]` 已持有 final；未 pin 工厂产物经受后续工厂 GC 存活）、被调用方帧挂链/复位（`value[0]`）、**`Self` 约束解析**（实例方法 self 槽 = 实例 / 类方法 Self 上下文槽 = 所属 class；同 class 实例经位置填充与命名填充均通过并进入实现 / 异 class 实例装配失败 / 两槽皆空时无法求当前类型、维持原失败路径 / 显式 Self 上下文优先于 self 槽）、NULL 防御校验。
- **帧生命周期与调用的代码生成侧测试**：`test/exp_lowering_test.cpp` `ExpLowering.FrameLifecycle` / `.SlotStack` / `.SlotStackGCSurvival` / `.PrimitiveTuple` / `.PrimitiveInvoke`（`ops.h` §8/§9 原语）与 `[ExpLowering]` 的 JIT 用例——生成的 `biu_module$init$*` 执行后 `ctx->callerFrame` 复原、`value[BIU_FRAME_NEXT]` 断链、帧内临时槽两轮 GC 后仍存活；`JitFuncCallClass`（`I()` → `biu_invoke` 的实例化分支）、`JitFuncCallNative` / `JitFuncCallNamed`（`biu_invoke` 的函数调用分支：位置 / 具名实参经元组装配真的到达实现，返回值经帧槽回传）。`biu_invoke` 的 class 分支即 [type_sys.md](../type_sys.md) §5.6 的 `biu_new`。
