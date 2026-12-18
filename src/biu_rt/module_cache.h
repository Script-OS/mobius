#ifndef BIU_RT_MODULE_CACHE_H
#define BIU_RT_MODULE_CACHE_H

// 模块实例缓存（module_cache）：runtime_ctx.moduleCache（docs/runtime/call.md §3.1）
// 的读写 helpers。结构：按模块名段（'.' 分隔）分层的嵌套 biu_hash_map 树——每层
// key = biu_bytes 段名、路径拼接 = 完整模块名（如 pkg.foo.bar → 根表 key "pkg" →
// 子表 key "foo" → 子表 key "bar"）。完整名恒为**规范 module 名**（package 名 + 规范
// 模块段，docs/module.md §5.4），故**根层即 package**：跨 package 的同名 module 落在
// 不同子树，互不共享条目（测试 ModuleCache.PackageIsolation；`builtin` 为无 package
// 段的全局名，直接位于根表）。根 `builtin` 的实例身份由 runtime_ctx.builtins
// canonical 锚点决定：biu_import 在锚点存在时直接返回锚点，并尽力把根表 `builtin`
// 条目对齐到它；本缓存只是索引，不能成为第二个 builtin 实例的来源。每条目值 =
// 长度 2 的 biu_tuple：
//   value[0] = 该路径前缀的 module 实例（纯路径容器、尚未导入 → NULL）
//   value[1] = 子模块 hash 表（叶子 = 空表；全部条目形状统一）
// GC 可达性与 pin 纪律：根表 ctx->moduleCache pin=true，整树经条目引用保活（子表与
// module 实例无需各自 pin）。helpers 内新建的每个对象（段名键、条目 tuple、子表）一律
// pin=true 创建——被持用期间任意时刻 GC 均不可回收；用毕立即 unpinGCItem，且仅发生在
// 两种时刻之一：(a) 已挂接入 pin=true 根表可达链（unpin 后由标记遍历保活）；或
// (b) 已不再被使用（查询键）。正确性不依赖 GC 收集时机——对象存活期内恒 pin 或恒可达，
// 不存在「unpin 瞬态」窗口；中途失败对已创建未挂接的 pin 对象逐一 unpin 后返回（防
// pin 泄漏——pin 对象永不回收），表保持失败前状态。
// 调用方责任：put 的 module（含其 body[0] 名）/ get 的 name 在调用期间须保持可达
// （helpers 不 pin/恢复入参对象的 GC 状态——入参为调用方持有对象，与全仓 C API 惯例一致）。
// 降级：moduleCache 为 NULL（未 init / 初始化时 state 为 NULL / 分配失败 OOM）→
// put 返回 false、get 返回 NULL（消费方按「缓存不可用」处理，行为不变）。
// ctx 契约：put/get 内部调用 biu_hash_map_*，hash/eq 经 ctx->callerFrame->value[2]
// 挂载 args → 要求 ctx->callerFrame 非 NULL（同 hash_map，见 docs/runtime/hash_map.md）。
// 本轮无消费方（runtime 侧 import 语句未实现）；消费方 = 未来 import/模块加载机制。
#include "call.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // 按 module 自身完整名（body[0] = BIU_MODULE_NAME_FIELD，biu_bytes）逐段插入缓存树；
    // 名取自 module 本身（调用方无需传名，杜绝名字与对象不一致）。同名重复 put →
    // value[0] 更新为最新实例、既有子表（value[1]）保留。module 须为合法 module 对象
    //（head.type == GC_TYPE_OBJECT、extendType == BIU_MODULE_EXTEND_TYPE、body[0] 为
    // biu_bytes 且名字非空、不含空段——如 a..b / .a / a.）。失败返回 false（表保持
    // 失败前状态）：ctx/moduleCache 为 NULL（未初始化 / state 为 NULL / OOM）、
    // 入参非法、ctx->callerFrame 为 NULL、中途分配失败。
    bool biu_module_cache_put(runtime_ctx *ctx, biu_object *module);

    // 按完整模块名（biu_bytes，逐段寻径）返回叶条目 value[0]：已导入（缓存过）的
    // module 实例 → 非 NULL；该名本身未导入（纯路径容器，value[0] = NULL）→ NULL。
    // 名字非法（空名 / 空段）/ 路径中断 / ctx 或 moduleCache 为 NULL /
    // ctx->callerFrame 为 NULL → NULL（=「该名尚无已导入实例」）。
    biu_object *biu_module_cache_get(runtime_ctx *ctx, biu_bytes *name);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_MODULE_CACHE_H
