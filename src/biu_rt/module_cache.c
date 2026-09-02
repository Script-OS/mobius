// 模块实例缓存 helpers（module_cache）：读写 runtime_ctx.moduleCache。
// 契约见 module_cache.h 与 docs/runtime/call.md §3.1。
//
// 缓存树：根表 = ctx->moduleCache（biu_hash_map，pin=true）。key = biu_bytes 段名，
// 每层一张 hash 表（seed 0、hash_bytes/eq_bytes；静止态 unpin，经根表可达链保活），
// 路径拼接 = 完整模块名（按 '.' 分段）；每条目值 = size-2 biu_tuple：
//   value[0] = 该路径前缀的 module 实例（纯路径容器、未导入 → NULL）
//   value[1] = 子模块 hash 表（叶子 = 空表；全部条目形状统一）
// put 按 module body[0]（完整名）逐层下行：未命中层建子表 + 条目 tuple 后挂接；
// 末段命中 → 仅写 entry->value[0] = module（保留 value[1] 子表，不整体替换条目）——
// 先深后容器（先 put pkg.a.b 再 put pkg.a）与逆序两序均自洽。get 逐层寻径，
// 任一层未命中 → NULL；末段返回条目 value[0]（纯路径容器 = NULL）。
//
// GC / pin 纪律：helpers 内新建的每个对象（段名键、条目 size-2 tuple、子表）一律
// pin=true 创建——被本 helper 持用期间任意时刻 GC 均不可回收；用毕立即 unpinGCItem，
// 且仅发生在两种时刻之一：(a) 已挂接入 pin=true 根表可达链（unpin 后由标记遍历保活）；
// 或 (b) 已不再被使用（查询键）。正确性不依赖 GC 收集时机——对象存活期内恒 pin 或
// 恒可达，不存在「unpin 瞬态」窗口。中途失败对已创建未挂接的 pin 对象逐一 unpin 后
// 返回（防 pin 泄漏——pin 对象永不回收），表保持失败前状态。

#include "module_cache.h"
#include "hash_map.h"
#include <string.h>

// 名字合法性：非空、逐段（'.' 分隔）均非空（a..b / .a / a. 均拒绝）。
// 单趟扫描（不分配）；合法返回 true。
static bool module_cache_name_valid(const biu_bytes *name)
{
    size_t pos = 0;
    for (;;)
    {
        if (pos >= name->size)
            return false; // 空名 / '.' 结尾 / 连续 '.' 后的空段
        size_t end = pos;
        while (end < name->size && name->value[end] != '.')
            end++;
        if (end == pos)
            return false; // 空段（'.' 开头 / 连续 '.'）
        if (end == name->size)
            return true; // 末段收尾干净
        pos = end + 1;
    }
}

// 从 module 对象读取缓存名（body[0] 完整模块名，biu_bytes）；module 非法返回 NULL。
static biu_bytes *module_cache_name_of(biu_object *module)
{
    if (module == NULL || module->head.type != GC_TYPE_OBJECT ||
        module->extendType != BIU_MODULE_EXTEND_TYPE ||
        module->size <= BIU_MODULE_NAME_FIELD)
        return NULL;
    biu_bytes *name = (biu_bytes *)biu_slot_ptr(module->body[BIU_MODULE_NAME_FIELD]);
    if (name == NULL || name->head.type != GC_TYPE_BYTES)
        return NULL;
    return name;
}

bool biu_module_cache_put(runtime_ctx *ctx, biu_object *module)
{
    if (ctx == NULL || ctx->moduleCache == NULL || ctx->callerFrame == NULL)
        return false; // 未初始化 / state 为 NULL / OOM 降级；hash_map ctx 契约
    biu_bytes *name = module_cache_name_of(module);
    if (name == NULL || !module_cache_name_valid(name))
        return false; // 入参非法

    biu_object *cur = ctx->moduleCache;
    size_t pos = 0;
    for (;;)
    {
        size_t end = pos;
        while (end < name->size && name->value[end] != '.')
            end++;
        bool last = (end == name->size);

        // 段键（本层瞬态）：pin=true 创建——被持用期间任意时刻 GC 均不可回收；
        // 用毕立即 unpin（miss 在 set 成功后 / hit 在 get 返回后，见下文）
        biu_bytes *key = createGCBytes(ctx->state, /*pin=*/true, end - pos);
        if (key == NULL)
            return false; // 本轮尚无 pin 对象，无需清理
        memcpy(key->value, name->value + pos, end - pos);

        biu_ptr entryPtr = biu_hash_map_get(ctx, cur, (biu_ptr)key);
        if (entryPtr == NULL)
        {
            // 未命中 → 新建子表（每条目预建，叶子也为空表）与条目 tuple（均 pin=true）；
            // 挂接成功后三者已入 pin=true 根表可达链 → 逐一 unpin
            biu_object *child = (biu_object *)biu_hash_map_create(
                ctx, /*pin=*/true, 0, biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
            if (child == NULL)
            {
                unpinGCItem(key); // 键已建未挂接 → 解除 pin 交 GC（防 pin 泄漏）
                return false;
            }
            biu_tuple *entry = createGCTuple(ctx->state, /*pin=*/true, 2);
            if (entry == NULL)
            {
                unpinGCItem(key);
                unpinGCItem(child);
                return false;
            }
            entry->value[0] = last ? (biu_ptr)module : NULL;
            entry->value[1] = (biu_ptr)child;
            if (!biu_hash_map_set(ctx, cur, (biu_ptr)key, (biu_ptr)entry))
            {
                // set 失败：表不变、三者均未挂接 → 逐一 unpin
                unpinGCItem(key);
                unpinGCItem(child);
                unpinGCItem(entry);
                return false;
            }
            // 已挂接 → 可达性保活，unpin 后仍安全（本层不再触碰 key/entry；
            // child 作为下一层 cur 继续下行，经已挂接的 entry 可达）
            unpinGCItem(key);
            unpinGCItem(child);
            unpinGCItem(entry);
            if (last)
                return true;
            cur = child;
        }
        else
        {
            // hit：键仅本次查询用、未入表 → 立即 unpin（此后不再触碰）
            unpinGCItem(key);
            biu_tuple *entry = (biu_tuple *)entryPtr;
            if (entry->head.type != GC_TYPE_TUPLE || entry->size < 2)
                return false; // 防御：条目须为 size-2 tuple
            if (last)
            {
                entry->value[0] = (biu_ptr)module; // 重 put：更新实例、保留子表
                return true;
            }
            if (entry->value[1] == NULL)
                return false; // 防御：子表槽非 NULL（形状统一，正常不会）
            biu_object *child = (biu_object *)entry->value[1];
            if (child->head.type != GC_TYPE_OBJECT ||
                child->extendType != BIU_HASH_MAP_EXTEND_TYPE)
                return false; // 防御：子表须为 hash map
            cur = child;
        }
        pos = end + 1; // 跳过 '.'
    }
}

biu_object *biu_module_cache_get(runtime_ctx *ctx, biu_bytes *name)
{
    if (ctx == NULL || ctx->moduleCache == NULL || ctx->callerFrame == NULL)
        return NULL; // 降级（未初始化 / state 为 NULL / OOM）；hash_map ctx 契约
    if (name == NULL || name->head.type != GC_TYPE_BYTES || name->size == 0 ||
        !module_cache_name_valid(name))
        return NULL; // 入参非法

    biu_object *cur = ctx->moduleCache;
    size_t pos = 0;
    for (;;)
    {
        size_t end = pos;
        while (end < name->size && name->value[end] != '.')
            end++;
        bool last = (end == name->size);

        // 段键（本层瞬态）：pin=true 创建、get 返回后立即 unpin（仅查询用、不存入）
        biu_bytes *key = createGCBytes(ctx->state, /*pin=*/true, end - pos);
        if (key == NULL)
            return NULL;
        memcpy(key->value, name->value + pos, end - pos);

        biu_ptr entryPtr = biu_hash_map_get(ctx, cur, (biu_ptr)key);
        unpinGCItem(key); // 查询键用毕（未入表）→ 解除 pin，此后不再触碰
        if (entryPtr == NULL)
            return NULL; // 路径中断
        biu_tuple *entry = (biu_tuple *)entryPtr;
        if (entry->head.type != GC_TYPE_TUPLE || entry->size < 2)
            return NULL; // 防御：条目须为 size-2 tuple
        if (last)
            return (biu_object *)entry->value[0]; // 纯路径容器 / 未导入 = NULL
        if (entry->value[1] == NULL)
            return NULL; // 防御：子表槽非 NULL
        cur = (biu_object *)entry->value[1];
        if (cur->head.type != GC_TYPE_OBJECT || cur->extendType != BIU_HASH_MAP_EXTEND_TYPE)
            return NULL; // 防御：子表须为 hash map
        pos = end + 1;   // 跳过 '.'
    }
}
