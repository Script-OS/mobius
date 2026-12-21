# Mobius 运行时（biu_rt）参考

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt`）。以源码为准。
> 实现位置：`src/biu_rt/runtime.c`、`src/biu_rt/runtime.h`、`src/biu_rt/startup.c`、`src/biu_rt/startup.h`（纯 C 实现；运行时动态库目标 `biu_rt`，见 `CMakeLists.txt`）。
> GC 组件（对象底层结构、三色标记算法、pin/unpin 协议、队列与 mm 封装）见 [gc.md](gc.md)——**GC 底层类型结构只在 gc.md 解释**。
> 语言前端（tokenizer / parser / macro / module·package）见 [tokenizer.md](../grammar/tokenizer.md)、[parser.md](../grammar/parser.md)、[macro.md](../grammar/macro.md)、[module.md](../module.md)。

---

## 1. 定位与交付形态

`biu_rt` 是为编译后的 `.biu` 程序提供**运行时支持**的动态库（shared library），构建产物为 `libbiu_rt.so`（带版本化符号链接，见 §4）。

- **交付形态**：CMake 目标 `biu_rt`（`add_library(biu_rt SHARED ...)`），独立于编译器前端目标 `biuc_core` / `biu`。
- **边界**：运行时与编译器前端相互独立——编译前端（词法 / 解析 / module·package 解析）**不依赖** `biu_rt`；将来接入代码生成后，由生成产物链接运行时。
- **实现语言**：纯 C，导出 **C ABI**（无 C++ 名称修饰）——便于与编译后的 `.biu` 程序及外部工具链直接链接。注意 `runtime.h` 含 GNU `asm` 扩展（导出符号名固定），相关翻译单元须以 **gnu17** 编译。

## 2. 当前功能

**GC（垃圾回收）组件已实现**（`src/biu_rt/gc/`）：

- 六类 GC 对象（native / bytes / tuple / ref / object / iface）的创建、标记-清扫回收与 finalizer 调用；
- 基于 mimalloc 的三色标记算法、pin/unpin 构造协议、无锁队列与 mm 分配封装；
- 对外 API：`createGCState` / `releaseGCState`、`createGC*` 系列、`pinGCItem` / `unpinGCItem` / `object_set_field_unpin`、`GCCollect`、`GCLoop` 等。

> **GC 的对象底层结构、三色标记语义、pin/unpin 协议、线程模型、队列与 mm 封装详见 [gc.md](gc.md)**，本文档不展开类型结构。

**类型布局（layout）组件已实现**（`src/biu_rt/layout.h` / `layout.c`）：

- 特殊类型对象的布局约定：虚拟栈帧（固定大小 `biu_tuple`，槽位 `BIU_FRAME_NEXT/CLOSURE/ARGS/VAR_BASE`）、closure 对象、var_desc 对象（定义细节保留）；
- 对外 API：`biu_frame_create` / `biu_frame_link` / `biu_frame_unlink`、`biu_closure_create`、`biu_var_create`；
- 帧链从 pin 固定底部帧起整链可被 GC 追踪；断链后由 GC 回收；
- 函数对象 body[] 槽位布局约定（见 [layout.md](layout.md) §5.1）；函数描述对象 / 参数描述对象等类型系统对象布局见 [type_sys.md](../type_sys.md) §2 / §4；
- module 对象布局与编译入口宏（`BIU_MODULE_*`，定义于 `layout.h`；布局与编译产物约定见 [layout.md](layout.md) §6）。

> **布局约定详见 [layout.md](layout.md)**。

**类型系统（type_sys）组件已实现**（`src/biu_rt/type_sys.h` / `type_sys.c`）：

- 类型对象布局常量：函数描述对象 / 参数描述对象 / 成员索引表 / class / type_spec / type_var / enum / symbol / interface / type_exp 的槽位与 extendType（见 [type_sys.md](../type_sys.md) §2-§13）；
- 辅助函数实现：`biu_type_is_type` / `biu_obj_is_type`（类型检查，自 call.h 迁入）、`biu_type_spec`（类型特化）、`biu_fill_type_var`（占位符消去）、`biu_new`（类实例化）、`biu_vtable_create`（vTable 生成）；
- 运算符重载：索引表与 `__op_table` / `op_impl_list` 数据模型及校验（`biu_op_index_table` / `biu_op_table_check` / `biu_op_impl_list`，[type_sys.md](../type_sys.md) §5.2.1）+ **分派与求值 `biu_call_op`**（§5.2.2：左表优先 → 逆序匹配 → 反射右表 → 以类方法调用执行实现，操作数作位置实参、不改写 self / Self 上下文槽）；
- builtin 锚点经 `ctx->builtins`（biu_ptr = 本 ctx 的 canonical builtin module 对象，**init 入口填充**；同一 ctx 的根 `builtin` import 只复用该锚点，不创建/重新初始化第二个 builtin；NULL = 未注册 → 类型检查保守降级；按名解析见 [builtin.md](../builtin.md) §4；种类识别经 extendType 分派）。

> **类型系统规格详见 [type_sys.md](../type_sys.md)**。

**函数调用协议（call）组件已实现**（`src/biu_rt/call.h` / `call.c`）：

- 标准函数接口 `BIU_FN`（三参：`runtime_ctx *ctx` / `biu_ptr callee` / `biu_ptr args`，定义于 `runtime.h`，同时作为 `biu_object.finalizer` 的类型；旧两参格式已移除）；
- 运行时基础上下文 `runtime_ctx`（caller 虚拟栈帧、builtin module 对象锚点 `builtins`（biu_ptr）、异常/错误状态、vTable 缓存 `vtableCache`、模块实例缓存 `moduleCache`（读写 helpers 见 [module_cache](call.md) §3.1 / `src/biu_rt/module_cache.h`））；
- 参数装配辅助 `biu_call`（位置/命名填充、越界与覆盖报错、默认值工厂、类型检查经 `biu_obj_is_type` 按类型系统规则执行、args 经帧 `value[2]` 全程 GC 可达）；
- 函数对象布局（见 [layout.md](layout.md) §5.1）；函数描述对象 / 参数描述对象（类型系统对象）见 [type_sys.md](../type_sys.md) §2 / §4。

> **调用协议约定详见 [call.md](call.md)**。

**builtin 内置模块（builtin）组件已实现**（`src/biu_rt/builtin.c`）：

- builtin 是 mobius 语言的内置模块（所有其他模块都会引入；实际实现是 runtime 的一部分，非 `.biu` 源码编译）；
- 提供两个标准模块入口：init 入口 `biu_module$init$builtin`（构造 module 对象：`body[0]` = 「builtin」名称 bytes、**全部 builtin 内容对象**（元类型实体 + Bool 与 Operator 枚举 + False/True 符号 + `builtin.Int` / `builtin.Str` / `builtin.Float` / `builtin.List` / `builtin.Dict` / `builtin.Set` / `builtin.Exception` class，None 为 C NULL，见 [builtin.md](../builtin.md) §3；Operator 的 23 个成员符号仅存于枚举符号表（含仅重载用的 `Hash` / `Convert`），见 [grammar/exp.md](../grammar/exp.md) §5）、`body[1]` = closure 变量环境（**27 个 var_desc 模块变量**（含 `convert` / `Str` / `Float` / `List` / `Dict` / `Exception` / `Set`），按 [builtin.md](../builtin.md) §3 变量表）、`type` = **builtin.Module**）与宏入口 `biu_module$macro$builtin`（无操作，builtin 由 runtime 实现、无编译期宏机制需要）；init 入口同时填充 `ctx->builtins` = module 对象（锚点默认 NULL；同一 ctx 的后续根 builtin import 复用该锚点，不再次执行 init，见 [builtin.md](../builtin.md) §4/§5.1）；
- 一般对象布局（`biu_object`：`type` 指向具体类型、`extendType == 0`、`body` 按顺序存储成员）与 builtin 中的对象细节见 [builtin.md](../builtin.md)；入口标准见 [layout.md](layout.md) §6.2/§6.3。

**可执行文件启动（startup）组件已实现**（`src/biu_rt/startup.h` / `startup.c`）：

- `runtime.h` 声明、`startup.c` 实现 `biu_runtime_run_module(BIU_FN entry, const char *module_name)`：创建 `GCState`、pin 底部栈帧与 `runtime_ctx`；构造并初始化 `builtin` module；构造入口 module shell；调用入口 module init；不依赖编译环境/JIT。
- `startup.c` 同时实现 `biu_runtime_run_module_with_args(BIU_FN, const char*, int argc, const char *const *argv)`：参数数组含程序名槽位（build 为可执行文件路径，`run` 为 `<module>` 原文），写入 `runtime_ctx.programArgc` / `programArgv`；本次不暴露语言级读取 API。既有 `biu_runtime_run_module` 作为 `argc=0, argv=NULL` 的委托保留；build 与 run 的生产启动路径都使用带参数版本。
- 入口 init 以 `entryDepth=1` 调用；返回后若 `ctx.exception != NULL`，置 `entryDepth=0` 调用 `biu_exception_entry_boundary` 报告并清理，返回 1；正常返回 0；最后 `releaseGCState`。
- 由 `biuc` 原生构建生成的可执行文件启动文件调用；生成的 `main` 不含语言层参数语义。

**大整数（bigint）组件已实现（表示 + 构造 + 全部数值运算符）**（`src/biu_rt/bigint.h` / `bigint.c`；规格见 [bigint.md](bigint.md)）：

- `builtin.Int` 是**普通 class**（唯一成员 `$impl`），`$impl` 为 `biu_bytes`，载荷 = `int32_t size`（带符号 limb 数，同 `mpz_t._mp_size`）+ 内联 `mp_limb_t` 数组（小端，符号 + 幅值）；容量由 `biu_bytes.size` 推导；
- 已实现：`biu_int_class` / `biu_int_is` / `biu_int_impl_of`（载荷校验视图）、`biu_int_new` / `biu_int_from_u64` / `biu_int_from_i64` / `biu_int_from_decimal`（规范化构造）、`biu_int_install_prefill`（class `body[5]` 成员预填充 → `biu_new(builtin.Int)` 得到零值实例，`Int()` = 0）、全部数值原语（比较 / 取负 / 加减乘除余 / 位运算 / 移位 / `hash32`）与 `biu_int_install_ops`（`__op_table` 14 个原生实现：算术 6 + 位运算 6 + `Compare` + `Hash`）；
- **已接入 libgmp**（`gmp.h` + 链接 `gmp`，`libbiu_rt.so` 的 `NEEDED` 含 `libgmp.so.10`），使用 `mpn_cmp` / `mpn_add` / `mpn_sub` / `mpn_mul` / `mpn_mul_1` / `mpn_tdiv_qr` / `mpn_lshift` / `mpn_rshift` / `mpn_add_1` / `mpn_sub_1` / `mpn_copyi` / `mpn_zero`；除法截断向零、位运算为无限补码、Hash 返回非负 32 位 Int（`MurmurHash3_x86_32`）；**十进制输出仍留空**；
- 边界：载荷仅作本运行期内表示（无序列化契约、无跨架构哈希契约）；`$impl` 以 `$` 开头，语言源码不可书写；`__op_table` 填 14 项（`Index` / `LogicNot` 留空），六个比较符经 `Compare` 协议求值。

**保序 hash 表（hash_map）工具组件已实现**（`src/biu_rt/hash_map.h` / `hash_map.c`）：

- 句柄即 GC 对象：map 主对象为 `biu_object`（`extendType = 9`），body 6 槽（keys / values 为 `biu_tuple`、hashIndex / meta 为 `biu_bytes`、hashFn / eqFn 为 `biu_native` 函数对象）；**全部数据存于 GC 对象**，句柄与实现均不持有 GCState、不含任何自定义 C 结构体或 C 侧元数据变量；
- 哈希/判等算法不内嵌：经 body 中 hashFn / eqFn 函数对象（标准 `BIU_FN` 签名）计算，bytes 场景用 `biu_hash_map_hash_bytes` / `biu_hash_map_eq_bytes` 助手（murmur，`src/biu_rt/murmur/`，开源代码原样编入，不改动）；key 为格式无关 `biu_ptr`，**NULL 是有效 key**；
- **严格保序**：条目按插入顺序线性追加，删除只置墓碑（keys 槽位 tag=2，高 32 位为跳过数量，不用 NULL）不搬移，遍历按物理序跳越墓碑段；
- 对外 API：`biu_hash_map_create` / `set` / `get` / `contains` / `remove` / `clear` / `size` / `first` / `next` / `key_at` / `value_at`；
- 消费方接线：`runtime_ctx.vtableCache`（type_sys.md §9.4）与 `runtime_ctx.moduleCache`（call.md §3.1）均为 pin=true 的 `biu_hash_map`（`biu_runtime_ctx_init` 立即分配）。

> **hash 表设计规格（含墓碑语义、GC 交互、文章出处）详见 [hash_map.md](hash_map.md)**；其配套 GC 标记修改（tuple 槽位 tag=2 墓碑排除）见 [gc.md](gc.md) §3.4。

**通用对象操作（ops）组件已实现**（`src/biu_rt/ops.h` / `ops.c`；**`ops.h` 头注释为契约主文档**）：

- 取成员 `biu_get(ctx, obj, name)` / 已知布局直取 `biu_get_fast(ctx, obj, index)`——by-name 定位统一规则：经 `biu_class_of(obj->type)` 的成员索引表（class `body[3]`，平铺 [名, 约束]×n，实例槽位 = 名序数；class 对象另查自身 `body[7]` 类成员表 → 槽位 8+）；目标支持 `biu_object`、`biu_iface` 与特殊对象（如 module）；
- module 语义：`biu_get` 对 module **先做子模块探测**（`moduleCache` 按完整点分名查直接子模块，命中优先于模块变量），未命中回落到 closure 的 var_desc 按名解析（None = NULL 无错）；完整名 = **规范 module 名**（[module.md](../module.md) §5.4：package 名 + 规范模块段），故缓存树首层即 package，跨包同名 module 互不共享（[call.md](call.md) §3.1）；
- `biu_iface` 目标统一寻址（ops.h §1）：`biu_get`/`biu_set` **穿透 data（impl）** 直接访问具体成员；`biu_get_fast`/`biu_set_fast` 的 index = toType（接口）成员序数，经 vTable `field_index` 翻译到 data 实际成员槽（vTable 缺失 / 越界 → error）；写校验一律按 **data 自身 class 成员表**；
- type_spec 对象本身作为目标（如 `List<Int>` 这类特化类型对象，非实例；ops.h §0/§3）：**两条读路径同走目标替换**——raw（`body[1]`）为 class → 视同原始 class 对象解析：`biu_get` 按名定位（元表核心槽 / 自身 `body[7]` 类级成员表，读 raw 存储，与 `get(raw, name)` 等价）、`biu_get_fast` 按 index 直读 raw body 槽（`fast(spec, i)` ≡ `fast(raw, i)`，越界按 raw size）；spec 无独立成员存储，含实参的特化显示名不提供，自身内部槽（0 = 分层实参、1 = raw）不经 ops 开放；raw 非 class（func_desc 等）→ error；写（`biu_set`/`biu_set_fast`）维持内部类型对象只读；
- 写成员 `biu_set(ctx, obj, name, value)` / `biu_set_fast(ctx, obj, index, value)`（**均返回 void**，失败仅经 `ctx->exception`）——module：**已存在变量可覆盖**（含置 NULL）、不可新增、**子模块只读**；**内部类型对象只读**（extendType != 0 且非 module）；槽 tag CONST / REF 拒绝写；约束槽非 NULL 时经 `biu_obj_is_type` 校验（NULL / 全 F = 无约束）；
- hash map（type == NULL、extendType == 9）为运行时内部结构，**四函数不开放**（type 不可解析 → 元表定位失败；写按内部类型只读拒绝），语言层读写经 hash_map API（ops.h §0.2）；
- import 原语 `biu_import(ctx, base_mod, name, mod_init)`——根 `builtin` 特例：`ctx->builtins` 已为合法 canonical builtin 时直接返回该对象（不建 shell、不执行 init、不查缓存；缓存可用时把根 `builtin` 条目对齐到该锚点），非空但非法锚点 error；锚点为空时继续常规路径。`base_mod` NULL = 根模块；`mod_init` 提供 `biu_module$init` 入口（NULL = 目录型空白 module：空 closure + builtin.Module 锚点）；**逐级使用**（name 不含 `.`）——链从 **package 层**起（`biu_import(NULL, pkg, NULL)` → `biu_import(pkg, 段…, init)`，故 `body[0]` = 规范全名 `pkg.a.b`；`builtin` 为无 package 段的全局名）。除该特例外，有缓存时优先返回缓存结果（`moduleCache`，命中不重复执行 init）；返回被 import 的 module（缓存不可用降级时返回对象保持 pin=true 防悬垂，ops.h §5）；
- 比较 `biu_compare(ctx, op, left, right)`（**ops.h §6**）——六个比较运算符（`builtin.Operator.LT/LE/GT/GE/EQ/NEQ` 符号量）的求值入口：识别 `op` → 经 `ctx->builtins` 解析 `builtin.Operator.Compare` → `biu_call_op` 分派（左表优先 / 逆序匹配 / 反射右表 / 类方法调用，操作数作位置实参）→ 结果须为 `builtin.Int`，判定量取其载荷 `size` 的**符号**（负 / 零 / 正，无需大整数算术，见 [bigint.md](bigint.md) §3）→ 按运算符映射为 **`builtin.Bool.True` / `False`** 符号量返回；
  - `==` / `!=` 先用 `biu_op_has_impl` 查询 Compare 是否可匹配（不调用实现）：任一操作数为 `None` 或两侧无匹配实现时按解包接口视图后的对象身份回退；匹配到 Compare 后调用并传播其结果 / 错误，匹配后失败不回退；
  - `<` / `<=` / `>` / `>=` 仍要求可匹配 Compare，无匹配或操作数为 `None` 时置错；`Compare` 自身与其它运算符符号、非符号量 `op`、`Compare` 返回非 `Int` 或载荷非法、builtin 未注册均置错返回 NULL；
- scope 定义与字符串字面量（**ops.h §7**，代码生成支撑，消费方 = import 语句、变量定义与模块 init 预分配的 MLIR 降级，见 [grammar/import.md](../grammar/import.md) §5/§6）：
  - `biu_bytes_new(ctx, data, len, pin)` —— 把裸字节（MLIR 的 global 常量）转成 `biu_bytes`（名字载体）；`data` 可为 NULL（`len == 0`）；失败返回 NULL 并置错；
  - `biu_scope_reserve(ctx, module, slots)` —— 模块 init 入口使用的稳定环境预分配：module 非对象 / slots 溢出 / 已有变量环境畸形 → 置错；`slots > 0` 且 `body[1]` 为空时创建 `slots + BIU_CLOSURE_VAR_BASE` 的 closure，已有 closure 容量不足时创建更大的 closure 并保留父槽和全部已有变量槽，容量足够则 no-op。成功不分配 var_desc，未初始化槽保持 NULL；`slots == 0` 且没有既有环境时保持 `body[1]` 为空（既有无模块变量布局）。返回 bool。
  - `biu_scope_define(ctx, module, name, value, isConst)` —— 把 `[name, builtin.Any, 带 tag 的 value]` 写入 module 的变量环境：优先填第一个空变量槽（预分配 closure 不换元组），没有空槽时才重建更长的 closure 并追加（旧元素原样保留）。这是**新增模块变量**的入口之一（`biu_set` 对 module 只可覆盖既有变量）；同名已存在 → 失败；`isConst` 写 `FIELD_TAG_CONST`（读路径 `biu_get` 归一化、写路径 `biu_set` 拒绝覆盖）。类型槽固定填 `builtin.Any` 且**不做**约束检查——import 绑定没有源码级约束语法，且值可为任意对象。
  - `biu_scope_var_def(ctx, module, name, type, value, isConst)` —— 同上，但类型约束槽由调用方给出，并**执行** `biu_obj_is_type(ctx, value, type)`（不满足 → 置错 + 失败，不写 closure）。`type == NULL` **不**被特判成 `Any`：`NULL` 保持本义 = `builtin.None`（「只允许 None」），省略约束时由生成代码显式传 `biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)`（编译期义务）。这是模块级 `let` / `const` 的落地原语（[grammar/var.md](../grammar/var.md) §2/§5.1）。
  - 三个函数遵循统一异常纪律（失败写 `ctx->exception`，入口不清），失败出口不遗留 pin 对象；
- 栈帧生命周期与求值栈（**ops.h §8**，代码生成支撑，消费方 = 表达式语句的 MLIR 降级，见 [grammar/exp.md](../grammar/exp.md) §9 与 [layout.md](layout.md) §2.5）：
  - `biu_frame_current(ctx)` —— 返回 `ctx->callerFrame`（生成代码在函数入口先存下调用方帧）；
  - `biu_frame_enter(ctx, extraSlots)` / `biu_frame_leave(ctx, callerFrame)` —— 被调用方入口建帧（容量 `BIU_FRAME_VAR_BASE + extraSlots`）+ 挂链 + 切换 `ctx->callerFrame`，出口断链 + 还原（[layout.md](layout.md) §2.1 协议的落地形态）；
  - `biu_frame_push` / `biu_frame_read` / `biu_frame_pop(ctx, frame, slot[, value])` —— 帧内临时槽的写入 / 非破坏读取 / 读取并清槽（`slot` 是编译期常量，运行期只做边界校验；**中间结果落进帧才受 GC 保护**——SSA 值不是 GC 根）；
  - `biu_op_symbol_at(ctx, biu_op_pos)` —— 运算符符号量按**枚举位置**直取（23 个 `builtin.Operator` 成员，含六个不占索引的比较符与 Convert）。位置用 `src/biu_rt/op_enum.h` 的 `biu_op_pos`（`BIU_OP_POS_*`）表达、由代码生成给成编译期常量（表见 [grammar/exp.md](../grammar/exp.md) §9.4），符号表缓存在 `ctx->operatorSymbols`，**没有名字遍历**；供 `biu_compare` 作 `op` 实参（可重载运算符改用 `biu_call_op_at`，连符号量都不需要）。越界 → NULL 并置错。
  - `biu_call_op_at(ctx, biu_op_index, left, right)` —— 按 `__op_table` 索引直取（`biu_op_index`，`BIU_OP_IDX_*`），无符号量构造、无名字查找。
  - **变量按编译期位置直取**（词法作用域，[grammar/exp.md](../grammar/exp.md) §9.8）。名字只在编译期用于解析，运行期只认槽号：
    - `biu_callee_closure(ctx, callee)` —— `callee` 的 `__closure` 成员，即**上层作用域**的 closure（module 对象 → `body[BIU_MODULE_VARS_FIELD]`；其余 callee 种类尚无该布局 → 置错）。编译器生成的 module init 入口会预分配完整模块 closure，后续绑定优先填空槽；但无预分配/槽满的追加路径仍可能替换 `body[1]`，故**每次调用都重新读取**，不要把结果缓存后跨更新复用。
    - `biu_closure_var_at(ctx, closure, index)` —— `closure[BIU_CLOSURE_VAR_BASE + index]` 的 var_desc 值（`biu_slot_ptr` 归一化 tag）。越界 / 非 closure / 元素非 var_desc → NULL 并置错。
    - `biu_closure_parent(ctx, closure)` —— `closure[BIU_CLOSURE_PARENT_FIELD]`（上层 closure；NULL = 链根，合法不置错）。
  - **§7.2 变量定义与按槽读取**（[grammar/var.md](../grammar/var.md) §5/§6）：
    - `biu_var_def(ctx, frame, slot, name, type, value, isConst)` —— 建 var_desc（恒 3 槽：名 /
      类型约束 / 值）并写入帧变量槽。类型约束一律走 `biu_obj_is_type(ctx, value, type)`，
      **没有 `type == NULL → Any` 特判**：`NULL` 保持本义 = `builtin.None`（只允许 None），
      省略约束时由**生成代码**显式传 `biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)`。`isConst`
      给值槽打 `FIELD_TAG_CONST`（此后 `biu_set` 拒绝覆盖）。非法帧 / 槽越界 / 名字不是
      `biu_bytes` / 约束不满足 → 置错 + `false`。
    - `biu_frame_var_value(ctx, frame, slot)` —— 帧变量槽 → var_desc →
      `value[BIU_VAR_VALUE_FIELD]`（`biu_slot_ptr` 归一化 tag）；槽越界 / 槽内不是 var_desc
      → NULL + 置错；值为 NULL（`builtin.None`）是合法内容，不置错。
    - `biu_frame_closure(ctx, frame)` —— `frame[BIU_FRAME_CLOSURE]`（NULL = 本函数没有自己的 closure，纯查询）。
    - `biu_frame_open_closure(ctx, frame, parent, slots)` —— **按需创建**本函数作用域的 closure（`slots + 1` 槽、`value[0] = parent`、pin，写入 `frame[BIU_FRAME_CLOSURE]`）。编译期判定本函数有变量要分配到 closure 时才生成该调用；当前文法无变量定义语句，故运行期不会出现。
    - `biu_builtin_var_at(ctx, biu_builtin_var_index)`（`type_sys.h`）—— builtin 导出变量按下标直取（16 个契约导出变量，顺序见 `src/biu_rt/builtin_var_enum.h`）。这是「builtin 变量默认可见」的实现路径：无需 `import builtin`，编译期解析成下标常量，运行期一次索引。按名版 `biu_builtin_var(ctx, name)` 保留（先查名字表、未命中再按名扫描 closure），供 C 侧与更宽的锚点集（Any / TypeVar / TypeSpec / TypeExp / Interface / Union / Intersection）使用。
  - 两套编号（位置 / 索引）的**唯一来源是 `src/biu_rt/op_enum.h`**（零依赖头：不 include 任何东西、无函数 / 宏 / extern 数据），故前端代码生成（`src/biuc/mlir_exp.hpp`，经 `biuc_core` 的 `${src}` include 目录）与运行时共用同一份；顺序表被改错会先在该头的 `static_assert`（22 / 16）上编译失败。
- 求值支撑原语（**ops.h §9**，同样服务表达式语句的 MLIR 降级，见 [grammar/exp.md](../grammar/exp.md) §9.3/§9.5）：
  - `biu_tuple_new(ctx, size)` / `biu_tuple_set(ctx, tuple, index, value)` —— 实参元组装配（FuncCall 的位置 / 具名实参、TypeSpec 的类型实参、FuncType 的参数类型表）；返回的新元组由生成代码**立即 push 进帧槽**；
  - `biu_self_type_var(ctx)` —— 构造 `Self` 占位符（不带名字的 `type_var`，[type_sys.md](../type_sys.md) §8.1）；声明点、模块初始化、类预填充和默认值 thunk 使用；
  - `biu_self_type_value(ctx, callee)` —— 用户函数体内 `Self` 表达式的值：callee 带 Self 上下文时返回当前原始 class，否则回退 `biu_self_type_var` 占位符；生成端仅在用户 `def` 函数体（`resolveSelfExpr`）调用，嵌套声明点求值临时关闭，模块 init/预填充/默认值 thunk 保持占位符路径；
  - `biu_named_type_var(ctx, name, pin)` / `biu_gc_unpin(ctx, value)` —— 构造 `def` / `class` 声明点的命名类型参数占位符，并在声明绑定完成后解除 pin（[type_sys.md](../type_sys.md) §8.1）；
  - `biu_func_type_arg(ctx, callee, index)` / `biu_class_type_arg(ctx, context, index)` / `biu_callee_self_context(ctx, callee)` —— 函数体 / 方法体 / 类预填充读取函数自身或所属类的实际类型实参，以及当前函数对象的 Self / 类上下文（[type_sys.md](../type_sys.md) §8.1 / §8.3）；
  - `biu_func_type_new(ctx, param_types, ret_type)` —— 构造**无实现**的函数描述对象（`FuncType` 表达式：函数指针与泛型特化描述为 NULL、参数名槽 NULL）；
  - `biu_invoke(ctx, callee, args, kwargs)` —— 语言层调用入口：class / class 的 type_spec → `biu_new`，其余 → `biu_call`；
  - `biu_bool_is_type(ctx, obj, type)` / `biu_bool_and` / `biu_bool_or` / `biu_bool_xor(ctx, l, r)` —— `is` 与逻辑三符，一律产出 `builtin.Bool.True` / `False` **符号量**（不经 C `bool` 返回 ABI）；逻辑运算**严格真值化**（只认那两个锚点）；
  - `biu_bool_test(ctx, value)` → C `bool`（LLVM `i1`）与 `biu_bool_normalize(ctx, value)` → 符号量 —— `and` / `or` **短路**的两块底座：生成代码用前者取短路 CFG 分支的条件、用后者确认分支交出的结果仍是 `builtin.Bool`；
  - 类型特化复用 type_sys 的 `biu_type_spec(ctx, callee, args)`（ops 不重复实现）。
  - 与 §7 的差别：**本组只置不清 `ctx->exception`**（参与线性生成代码，失败必须存活到函数返回）；
- ref 对象（**ops.h §10**，规格 [grammar/ref.md](../grammar/ref.md)）：`biu_ref` 是**值代理**
  （`{ getter, setter }`，`GC_TYPE_REF`，布局与 GC 遍历见 [gc.md](gc.md) §3.4/§6）；
  - `biu_ref_new(ctx, getter, setter)` —— 新建 ref；`setter` 可为 `NULL`；`pin=false`（调用方
    立即存帧槽保活，与 `biu_tuple_new` 同纪律）；
  - `biu_ref_resolve(ctx, value)` —— **解 ref**：非 ref → 原样返回（幂等）；ref → 以空实参调用
    getter 并返回结果。**不变量**：getter 的结果不得为 `biu_ref`，是则置错 + `NULL`
    （代理链必须有终点）；getter 为 `NULL` / 调用失败 → 置错 + `NULL`；结果为 `NULL`
    （`builtin.None`）合法。内部用 `biu_call_keep_ref` 调 getter——只解一层，且「got ref」
    能被显式捕获而不是被静默穿透；
  - `biu_ref_check(ctx, value)` —— **保持 ref**：必须是 `GC_TYPE_REF`，否则置错 + `NULL`；
  - `biu_call_keep_ref` / `biu_invoke_keep_ref` —— 与对应常规入口同语义，但**不解 ref**
    （`refExp` 单参数形式的内层表达式用；`biu_ref_resolve` 调 getter 也用它）。**没有**
    `biu_get` 的 keep-ref 变体（刻意）：`biu_get` 的解 ref 不可撤销，且成员槽里不可能存在
    ref（`biu_set` 拒绝 REF 槽、没有代码写入该标签、ref 只来自 `ref(...)` 因而只进变量槽）→ 「保持成员的 ref」没有正当语义，`ref(a.b)` 在编译期报错（ref.md §4.2）；
  - **默认解 ref 的落点**：`biu_call`（连带 `biu_call_op` / `biu_call_op_at` / `biu_invoke`）与
    `biu_get` 的返回值一律先解 ref；`Var` 的槽读取在**生成侧**插入 `biu_ref_resolve`
    （槽原语 `biu_frame_var_value` / `biu_closure_var_at` / `biu_builtin_var_at` 保持裸值）。
    错误传播遵循既有纪律（§7/§9 只置不清、其余入口清错）——异常传播的完整语义仍留空。
- 赋值落地（**ops.h §11**，规格 [grammar/assign.md](../grammar/assign.md) §5）——赋值语句三条通路
  各一条原语，返回 `bool`（`false` = 未写入，错误已置）：
  - `biu_frame_var_set(ctx, frame, slot, value)` / `biu_closure_var_set(ctx, closure, index, value)`
    —— 按**槽号**写变量：定位 `var_desc`（三槽：名 / 类型约束 / 值）→ 值槽 tag
    `FIELD_TAG_CONST` → 置错且**不写**；类型约束槽非 `NULL` → `biu_obj_is_type` 判定，不满足 →
    置错且**不写**（`NULL` 值 = `builtin.None` 对任意约束恒真）；通过则值槽写**裸指针**
    （tag = `FIELD_TAG_COMMON`）。检查一律先于写入；
  - `biu_ref_assign(ctx, target, value)` —— 经 ref 的 setter 赋值：`target` 非 `GC_TYPE_REF` →
    置错；`setter == NULL` → 置错；否则以 `value` 为唯一位置实参调用 setter，结果丢弃。
    调 setter 用 `biu_call_keep_ref`（不解 ref——setter 的返回值不参与语义），实参元组
    `pin=true` 创建、调用结束即 unpin；
  - 「目标 = 成员」走既有 `biu_set`（§0–§3）；本轮同时给它的 **module 分支补上类型约束校验**，
    与上面两条按槽写原语同规则；
- enum 类型对象构造（**ops.h §14**，规格 [grammar/enum.md](../grammar/enum.md) §5）：
  `biu_enum_new(ctx, name, symbol_names)` —— `name` 为非空 `biu_bytes`、`symbol_names` 为元素是
  非空 `biu_bytes` 的 `biu_tuple`（允许 `size == 0`）；产出 **1 个枚举对象 + N 个符号对象**，
  形状与 `builtin.Bool` / `builtin.Operator` **逐字段同构**（枚举：`type → builtin.Enum` +
  `extendType = BIU_ENUM_EXTEND_TYPE`、`body[0]` 名、`body[1]` 符号表；符号：
  `type → builtin.Symbol` + `extendType = BIU_SYMBOL_EXTEND_TYPE`、`body[0]` 全名
  `"<enum>.<item>"`、`body[1]` 所属枚举）。因此 `biu_obj_is_type` / `biu_type_is_type` 的
  **既有**规则直接判定「用户 enum 是 `builtin.Enum` 的实例」（步骤 5b）与「符号量属于其枚举」
  （第 10 条），**不新增任何类型规则**；构造期 pin/unpin 纪律同 `biu_func_new`；
- interface 类型对象构造（**ops.h §15**，规格 [grammar/interface.md](../grammar/interface.md) §5）：
  `biu_interface_new(ctx, name, desc, sigs, constMask)` —— `name` 为非空 `biu_bytes`；`desc` 为
  **偶数长度**的 `biu_tuple`（偶数槽 = 非空 `biu_bytes` 成员名、奇数槽 = 成员类型约束，约束
  **可为 `NULL`** = `builtin.None` 严格约束；方法成员该槽为返回约束）；`sigs` 为按成员索引
  对齐的 **方法参数签名表**（长度 = 成员数，属性项 `NULL`、方法项为参数描述表）；`constMask`
  的第 i 位 = 成员 i 是否只读（`1` → `FIELD_TAG_CONST`、`0` → `FIELD_TAG_COMMON`）。产出 1 个
  接口对象，形状与 `builtin.c` 的 `mkInterface` / `mkIfaceDesc` / `mkIfaceNoArgMethodSigs`
  **逐字段一致**（`type → builtin.Interface` + `extendType = BIU_INTERFACE_EXTEND_TYPE`、
  `body[0]` 名、`body[1]` 描述表、`body[2]` 签名表），`biu_obj_interface_check` 按签名表判定
  实例方法，`biu_fill_composite` 同时填充描述表与签名表。tag 决策留在运行期
  （生成代码只传普通指针 + 立即量），构造期 pin/unpin 纪律同 `biu_enum_new`；
- 异常为粘性状态，六函数入口不清 `ctx->exception`；§8 / §9 / §11 / §14 / §15 原语只置不清（它们参与线性生成代码）；GC 纪律与返回对象契约见 ops.h。

> **ops 契约（分派表 / iface 寻址 / module 与 import 语义 / 错误与 GC 纪律 / ref 原语 / 赋值原语）详见 `src/biu_rt/ops.h` 头注释**；测试基准 `test/ops_test.cpp`（含 `[ops][ref]` 与 `[ops][assign]` 的原语用例）。

验证方式：

```bash
cmake -S . -B build && cmake --build build
ls -l build/libbiu_rt.so*     # .so.0.1.0 / .so.0 / .so 三项存在
nm -D build/libbiu_rt.so      # 含 createGCState / GCCollect / GCLoop / createGC*、biu_frame_*、biu_closure_create、biu_var_create、biu_call、biu_new、biu_type_spec、biu_call_op、biu_vtable_create、biu_obj_is_type、biu_builtin_var、biu_int_class / biu_int_is / biu_int_impl_of / biu_int_new / biu_int_from_u64 / biu_int_from_i64 / biu_int_install_prefill、biu_module$init$builtin、biu_module$macro$builtin、biu_hash_map_*、biu_module_cache_put / biu_module_cache_get、biu_get / biu_get_fast / biu_set / biu_set_fast / biu_import / biu_compare / biu_bytes_new / biu_scope_define / biu_scope_var_def / biu_frame_current / biu_frame_enter / biu_frame_leave / biu_frame_push / biu_frame_read / biu_frame_pop / biu_frame_closure / biu_frame_open_closure / biu_callee_closure / biu_closure_var_at / biu_closure_parent / biu_var_def / biu_frame_var_value / biu_builtin_var_at / biu_op_symbol_at / biu_call_op_at / biu_bool_test / biu_bool_normalize / biu_int_from_decimal / biu_tuple_new / biu_tuple_set / biu_self_type_var / biu_self_type_value / biu_func_type_new / biu_invoke / biu_bool_is_type / biu_bool_and / biu_bool_or / biu_bool_xor / biu_ref_new / biu_ref_resolve / biu_ref_check / biu_call_keep_ref / biu_invoke_keep_ref / biu_frame_var_set / biu_closure_var_set / biu_ref_assign / biu_enum_new / biu_interface_new 等符号
ldd build/libbiu_rt.so        # 依赖 mimalloc / atomic / gmp（libgmp.so.10）/ pthread
```

## 3. 规划功能范围（未实现，仅作规划记录）

> 以下规划清单已统一收录于 [roadmap.md](../roadmap.md)（§7）；实施时以源码为准并同步本文档与对应规格文档。

以下为面向 `.biu` 语言的运行时候选能力清单，**均未实现**，不构成承诺；实施时以源码为准并同步本文档：

- 内建函数与内置库（语言级内建操作的运行时实现；**builtin 模块的两个标准入口已实现**（`biu_module$init$builtin` / `biu_module$macro$builtin`，见 [builtin.md](../builtin.md) §5），**builtin 内容对象已构造并填充 closure**（元类型实体 + Bool 枚举 + False/True 符号，见 [builtin.md](../builtin.md) §3），`ctx->builtins` 锚点迁移已完成（init 填充 module 对象）；**函数调用协议与类型系统已落地**——函数对象布局见 [layout.md](layout.md) §5.1、函数描述对象 / 参数描述对象见 [type_sys.md](../type_sys.md) §2/§4、`biu_call` 装配见 [call.md](call.md) 已实现，内建函数实现可基于此展开）；
- 运算符重载的**代码生成侧**（`__op_table` / `op_impl_list` 的构造与写入，属 `src/biuc` 阶段；runtime 侧的分派链路 `biu_call_op` 已实现，见 [type_sys.md](../type_sys.md) §5.2.2）；**比较协议求值已实现**——六个比较运算符经 ops 的 `biu_compare` 分派 `Compare` 并推导 True/False（§2 ops 组件、[type_sys.md](../type_sys.md) §5.2、[bigint.md](bigint.md) §3）；仍留空的是 `builtin.Int` 自身的 `Compare` 实现（`__op_table` 填充）与其算术（[exp.md](../grammar/exp.md) §6.4）；
- 模块加载与 package 资源访问（与 [module.md](../module.md) §6 的 `ModuleResolver` / `Package` 对接方向；**运行时 import 原语已实现**——`biu_import`（根 builtin canonical 锚点复用 / 模块对象构造 / `biu_module$init` 入口执行 / moduleCache 缓存优先 / 目录型空白 module）+ `biu_get` 子模块探测，契约与语义见 §2 ops 组件（`src/biu_rt/ops.h`）；package 资源访问（`ModuleResolver` / `Package` 解析）在编译期完成，语言层 import 语句已接线——`biu_import` 逐段构造 + `biu_scope_define` 绑进模块 scope，见 [grammar/import.md](../grammar/import.md) §5）；
- `biu_runtime_create_module`（模块对象创建 API，仅声明导出符号，见 [gc.md](gc.md) §2.6；module 对象构造现由 `biu_import` 经标准 init 协议内部完成——`createGCObject` + `biu_module$init` 入口 / 目录型空白 module，见 §2 ops 组件；此独立 API 仍属未实现规划，与 biu_import 互不替代）；
- 与编译器代码生成阶段的链接约定（符号命名）——module 的 init / 宏入口符号已定（`biu_module$init$*` / `biu_module$macro$*`，见 [layout.md](layout.md) §6 与 layout.h 宏），其余符号约定待代码生成阶段展开；运行时导出 C ABI（纯 C 实现），编译产物 / 后端可直接链接 `libbiu_rt.so`。

> 内存管理（对象表示、分配/回收）已由 GC 组件覆盖，不再列入规划；详见 [gc.md](gc.md)。

## 4. 构建与验证

```bash
# 配置 + 构建（生成运行时动态库 build/libbiu_rt.so 及版本化符号链接）
cmake -S . -B build -G Ninja
cmake --build build
```

**依赖**：`biu_rt` 链接 `mimalloc`（GC 堆分配）与 `atomic`（16 字节 CAS，见 [gc.md](gc.md) §8.1）；`cnd_*` 线程原语需要 pthread。三者均随系统自带。

产物（`set_target_properties(biu_rt PROPERTIES VERSION ... SOVERSION ...)`）：

- `build/libbiu_rt.so.0.1.0`（真实文件）
- `build/libbiu_rt.so.0`（soname 符号链接）
- `build/libbiu_rt.so`（开发链接符号链接）

**更新约定**：每当运行时新增/移除功能，须同步更新 §2（当前功能清单）与 §3（规划范围），并保持「以源码为准」原则。
