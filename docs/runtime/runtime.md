# Mobius 运行时（biu_rt）参考

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt`）。以源码为准。
> 实现位置：`src/biu_rt/runtime.c`、`src/biu_rt/runtime.h`（纯 C 实现；运行时动态库目标 `biu_rt`，见 `CMakeLists.txt`）。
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
- builtin 锚点经 `ctx->builtins`（biu_ptr = builtin module 对象，**init 入口填充**；NULL = 未注册 → 类型检查保守降级；按名解析见 [builtin.md](../builtin.md) §4；种类识别经 extendType 分派）。

> **类型系统规格详见 [type_sys.md](../type_sys.md)**。

**函数调用协议（call）组件已实现**（`src/biu_rt/call.h` / `call.c`）：

- 标准函数接口 `BIU_FN`（三参：`runtime_ctx *ctx` / `biu_ptr callee` / `biu_ptr args`，定义于 `runtime.h`，同时作为 `biu_object.finalizer` 的类型；旧两参格式已移除）；
- 运行时基础上下文 `runtime_ctx`（caller 虚拟栈帧、builtin module 对象锚点 `builtins`（biu_ptr）、错误标志、vTable 缓存 `vtableCache`、模块实例缓存 `moduleCache`（读写 helpers 见 [module_cache](call.md) §3.1 / `src/biu_rt/module_cache.h`））；
- 参数装配辅助 `biu_call`（位置/命名填充、越界与覆盖报错、默认值工厂、类型检查经 `biu_obj_is_type` 按类型系统规则执行、args 经帧 `value[2]` 全程 GC 可达）；
- 函数对象布局（见 [layout.md](layout.md) §5.1）；函数描述对象 / 参数描述对象（类型系统对象）见 [type_sys.md](../type_sys.md) §2 / §4。

> **调用协议约定详见 [call.md](call.md)**。

**builtin 内置模块（builtin）组件已实现**（`src/biu_rt/builtin.c`）：

- builtin 是 mobius 语言的内置模块（所有其他模块都会引入；实际实现是 runtime 的一部分，非 `.biu` 源码编译）；
- 提供两个标准模块入口：init 入口 `biu_module$init$builtin`（构造 module 对象：`body[0]` = 「builtin」名称 bytes、**全部 builtin 内容对象**（元类型实体 + Bool 枚举 + False/True 符号，None 为 C NULL，见 [builtin.md](../builtin.md) §3）、`body[1]` = closure 变量环境（**14 个 var_desc 模块变量**，按 [builtin.md](../builtin.md) §3 变量表）、`type` = **builtin.Module**）与宏入口 `biu_module$macro$builtin`（无操作，builtin 由 runtime 实现、无编译期宏机制需要）；init 入口同时填充 `ctx->builtins` = module 对象（锚点默认 NULL，见 [builtin.md](../builtin.md) §4/§5.1）；
- 一般对象布局（`biu_object`：`type` 指向具体类型、`extendType == 0`、`body` 按顺序存储成员）与 builtin 中的对象细节见 [builtin.md](../builtin.md)；入口标准见 [layout.md](layout.md) §6.2/§6.3。

**保序 hash 表（hash_map）工具组件已实现**（`src/biu_rt/hash_map.h` / `hash_map.c`）：

- 句柄即 GC 对象：map 主对象为 `biu_object`（`extendType = 9`），body 6 槽（keys / values 为 `biu_tuple`、hashIndex / meta 为 `biu_bytes`、hashFn / eqFn 为 `biu_native` 函数对象）；**全部数据存于 GC 对象**，句柄与实现均不持有 GCState、不含任何自定义 C 结构体或 C 侧元数据变量；
- 哈希/判等算法不内嵌：经 body 中 hashFn / eqFn 函数对象（标准 `BIU_FN` 签名）计算，bytes 场景用 `biu_hash_map_hash_bytes` / `biu_hash_map_eq_bytes` 助手（murmur，`src/biu_rt/murmur/`，开源代码原样编入，不改动）；key 为格式无关 `biu_ptr`，**NULL 是有效 key**；
- **严格保序**：条目按插入顺序线性追加，删除只置墓碑（keys 槽位 tag=2，高 32 位为跳过数量，不用 NULL）不搬移，遍历按物理序跳越墓碑段；
- 对外 API：`biu_hash_map_create` / `set` / `get` / `contains` / `remove` / `clear` / `size` / `first` / `next` / `key_at` / `value_at`；
- 消费方接线：`runtime_ctx.vtableCache`（type_sys.md §9.4）与 `runtime_ctx.moduleCache`（call.md §3.1）均为 pin=true 的 `biu_hash_map`（`biu_runtime_ctx_init` 立即分配）。

> **hash 表设计规格（含墓碑语义、GC 交互、文章出处）详见 [hash_map.md](hash_map.md)**；其配套 GC 标记修改（tuple 槽位 tag=2 墓碑排除）见 [gc.md](gc.md) §3.4。

验证方式：

```bash
cmake -S . -B build && cmake --build build
ls -l build/libbiu_rt.so*     # .so.0.1.0 / .so.0 / .so 三项存在
nm -D build/libbiu_rt.so      # 含 createGCState / GCCollect / GCLoop / createGC*、biu_frame_*、biu_closure_create、biu_var_create、biu_call、biu_new、biu_type_spec、biu_vtable_create、biu_obj_is_type、biu_module$init$builtin、biu_module$macro$builtin、biu_hash_map_*、biu_module_cache_put / biu_module_cache_get 等符号
ldd build/libbiu_rt.so        # 依赖 mimalloc / atomic / pthread
```

## 3. 规划功能范围（未实现，仅作规划记录）

> 以下规划清单已统一收录于 [roadmap.md](../roadmap.md)（§7）；实施时以源码为准并同步本文档与对应规格文档。

以下为面向 `.biu` 语言的运行时候选能力清单，**均未实现**，不构成承诺；实施时以源码为准并同步本文档：

- 程序入口与启动初始化（运行时启动例程）；
- 内建函数与内置库（语言级内建操作的运行时实现；**builtin 模块的两个标准入口已实现**（`biu_module$init$builtin` / `biu_module$macro$builtin`，见 [builtin.md](../builtin.md) §5），**builtin 内容对象已构造并填充 closure**（元类型实体 + Bool 枚举 + False/True 符号，见 [builtin.md](../builtin.md) §3），`ctx->builtins` 锚点迁移已完成（init 填充 module 对象）；**函数调用协议与类型系统已落地**——函数对象布局见 [layout.md](layout.md) §5.1、函数描述对象 / 参数描述对象见 [type_sys.md](../type_sys.md) §2/§4、`biu_call` 装配见 [call.md](call.md) 已实现，内建函数实现可基于此展开）；
- 模块加载与 package 资源访问（与 [module.md](../module.md) §6 的 `ModuleResolver` / `Package` 对接方向；builtin 模块入口已提供，加载机制待后续；**moduleCache 存储层已就绪**——`runtime_ctx.moduleCache` 字段 + `biu_module_cache_put` / `biu_module_cache_get` helpers 已实现并测试，见 [call.md](call.md) §3.1，加载机制本身仍未实现）；
- `biu_runtime_create_module`（模块对象创建，仅声明导出符号，见 [gc.md](gc.md) §2.6）；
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
