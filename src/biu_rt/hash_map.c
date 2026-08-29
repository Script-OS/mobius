// 保序 hash 表工具类实现（docs/runtime/hash_map.md）。
// 设计约束（用户修订要求，全部落实，见 hash_map.h 顶部注释）：
//   - map 主对象为 biu_object（extendType = 9），body 6 槽（keys/values/hashIndex/meta/
//     hashFn/eqFn），无自定义 C 类型持有 GC 指针；
//   - 不存储 GCState：分配/调用类函数以 runtime_ctx* 传入（state 经 ctx->state 取得），纯访问函数不分配；
//   - 全部数据存于 GC 对象：keys/values 为 biu_tuple、hashIndex/meta 为 biu_bytes、
//     hashFn/eqFn 为 biu_native（value 存 BIU_FN 代码指针，不被 GC 追踪）；
//   - 墓碑 = keys 槽位 tag=2（BIU_TUPLE_TAG_TOMBSTONE），高 32 位 = 跳过数量，
//     无位图、零额外存储；墓碑绝不用 NULL；
//   - NULL 是有效 key：由 hashFn/eqFn 判别（bytes 助手：NULL 按 len=0 哈希、NULL==NULL 相等）；
//   - meta 为单个 biu_bytes（body[3]，40 字节），字段经 memcpy 按偏移读写，
//     无 C 结构体、无 C 侧元数据变量。
//
// 算法要点（对齐参考文章 https://blog.toit.io/hash-maps-that-dont-hate-you-1a96150b492a）：
//   紧凑字典结构：条目按插入顺序线性存储（keys/values tuple，只追加），
//   桶索引（hashIndex）为开放寻址（线性探测），桶存条目物理下标；
//   哈希/判等算法不内嵌：经 body 中 hashFn/eqFn 函数对象（标准 BIU_FN）计算——
//     hashFn(ctx, map, (key,)) → 低 32 位为哈希（callee=map 读 meta seed）；
//     eqFn(ctx, map, (存储键, 搜索键)) → 非 NULL = 相等；
//   删除 → 桶置 DELETED（保探测链）+ keys 槽位置 tag=2 墓碑（O(1)、零搬移）；
//   墓碑高 32 位记录跳过数量，遍历 O(1) 跳越连续墓碑段；
//   墓碑累积（tombstones*2 > entriesLen 且 >= 8）或负载超阈值（3/4）时重建压缩/扩容；
//   rebuild 对活条目经 hashFn 重哈希（契约：hashFn 对同一 key 结果稳定）。

#include "hash_map.h"
#include "call.h"
#include "murmur/MurmurHash3.h"

#include <limits.h>
#include <string.h>

// ---------- meta（biu_bytes 内嵌字段，memcpy 按偏移访问；同 vTable 头部模式） ----------

static uint32_t meta_raw_get_u32(const biu_bytes *meta, size_t off)
{
    uint32_t v;
    memcpy(&v, meta->value + off, sizeof(v));
    return v;
}

static void meta_raw_set_u32(biu_bytes *meta, size_t off, uint32_t v)
{
    memcpy(meta->value + off, &v, sizeof(v));
}

static size_t meta_raw_get_size(const biu_bytes *meta, size_t off)
{
    size_t v;
    memcpy(&v, meta->value + off, sizeof(v));
    return v;
}

static void meta_raw_set_size(biu_bytes *meta, size_t off, size_t v)
{
    memcpy(meta->value + off, &v, sizeof(v));
}

static biu_bytes *map_meta(const biu_object *map)
{
    return (biu_bytes *)object_get_field(map, BIU_HASH_MAP_META_FIELD);
}

static uint32_t map_seed(const biu_object *map) { return meta_raw_get_u32(map_meta(map), BIU_HASH_MAP_META_SEED_OFF); }
static size_t map_capacity(const biu_object *map) { return meta_raw_get_size(map_meta(map), BIU_HASH_MAP_META_CAPACITY_OFF); }
static size_t map_size(const biu_object *map) { return meta_raw_get_size(map_meta(map), BIU_HASH_MAP_META_SIZE_OFF); }
static size_t map_entries(const biu_object *map) { return meta_raw_get_size(map_meta(map), BIU_HASH_MAP_META_ENTRIES_OFF); }
static size_t map_tombs(const biu_object *map) { return meta_raw_get_size(map_meta(map), BIU_HASH_MAP_META_TOMB_OFF); }

static void map_set_size(const biu_object *map, size_t v) { meta_raw_set_size(map_meta(map), BIU_HASH_MAP_META_SIZE_OFF, v); }
static void map_set_entries(const biu_object *map, size_t v) { meta_raw_set_size(map_meta(map), BIU_HASH_MAP_META_ENTRIES_OFF, v); }
static void map_set_tombs(const biu_object *map, size_t v) { meta_raw_set_size(map_meta(map), BIU_HASH_MAP_META_TOMB_OFF, v); }

// ---------- 桶索引（hashIndex 为 biu_bytes，uint32[capacity]，memcpy 访问） ----------

static uint32_t bucket_raw_get(const biu_bytes *index, size_t b)
{
    uint32_t v;
    memcpy(&v, index->value + b * sizeof(uint32_t), sizeof(v));
    return v;
}

static void bucket_raw_set(biu_bytes *index, size_t b, uint32_t v)
{
    memcpy(index->value + b * sizeof(uint32_t), &v, sizeof(v));
}

static biu_bytes *map_index(const biu_object *map)
{
    return (biu_bytes *)object_get_field(map, BIU_HASH_MAP_INDEX_FIELD);
}

static uint32_t bucket_get(const biu_object *map, size_t b) { return bucket_raw_get(map_index(map), b); }
static void bucket_set(const biu_object *map, size_t b, uint32_t v) { bucket_raw_set(map_index(map), b, v); }

// ---------- keys/values（biu_tuple） ----------

static biu_tuple *map_keys(const biu_object *map)
{
    return (biu_tuple *)object_get_field(map, BIU_HASH_MAP_KEYS_FIELD);
}

static biu_tuple *map_values(const biu_object *map)
{
    return (biu_tuple *)object_get_field(map, BIU_HASH_MAP_VALUES_FIELD);
}

// ---------- 函数对象（body[4]/body[5]，biu_native，value 存 BIU_FN 代码指针） ----------

static BIU_FN map_hash_fn(const biu_object *map)
{
    biu_native *n = (biu_native *)object_get_field(map, BIU_HASH_MAP_HASHFN_FIELD);
    if (n == NULL || n->head.type != GC_TYPE_NATIVE)
        return NULL;
    return (BIU_FN)n->value;
}

static BIU_FN map_eq_fn(const biu_object *map)
{
    biu_native *n = (biu_native *)object_get_field(map, BIU_HASH_MAP_EQFN_FIELD);
    if (n == NULL || n->head.type != GC_TYPE_NATIVE)
        return NULL;
    return (BIU_FN)n->value;
}

// ---------- 入参校验 ----------

static bool valid_map(const biu_object *map)
{
    return map != NULL && map->head.type == GC_TYPE_OBJECT &&
           map->extendType == BIU_HASH_MAP_EXTEND_TYPE;
}

// 运行时上下文契约：基于 key 的操作内部经 hashFn/eqFn 调用需把 args 元组挂载到
// callerFrame->value[BIU_FRAME_ARGS]（GC 保护，biu_run_prefill 先例），故须非 NULL。
static bool valid_ctx(const runtime_ctx *ctx)
{
    return ctx != NULL && ctx->callerFrame != NULL;
}

// ---------- 键哈希（内部计算，经 hashFn） ----------
// hashFn 调用约定：callee = 被操作 map（读 meta seed）、args = (key,) 1 槽；
// 返回低 32 位 = 哈希（零分配编码，rebuild 逐条目重哈希频繁）。
// OOM（args 元组分配失败）→ false，表不变。

static bool map_hash(runtime_ctx *ctx, const biu_object *map, biu_ptr key, uint32_t *out)
{
    if (!valid_ctx(ctx))
        return false;
    GCState *state = ctx->state;
    BIU_FN hashFn = map_hash_fn(map);
    if (hashFn == NULL)
        return false;
    biu_tuple *hashArgs = createGCTuple(state, false, 1);
    if (hashArgs == NULL)
        return false;
    hashArgs->value[0] = key; // NULL key 合法
    ctx->callerFrame->value[BIU_FRAME_ARGS] = (biu_ptr)hashArgs; // 挂载（GC 保护）
    biu_ptr ret = hashFn(ctx, (biu_ptr)map, (biu_ptr)hashArgs);
    ctx->callerFrame->value[BIU_FRAME_ARGS] = NULL;
    *out = (uint32_t)(uintptr_t)ret;
    return true;
}

// ---------- 探测（查找 / 插入共用；线性探测，桶级 DELETED 保探测链） ----------
// 命中：*found = 条目物理下标、*foundBucket = 其桶位；未命中：*found = NPOS。
// 未命中时：*firstDeleted = 探测路径上首个 DELETED 桶（无则 NPOS，插入时优先复用）、
// *stopBucket = 探测停止的 EMPTY 桶（插入时的落桶位；防御性跑满 capacity 时为 NPOS）。
// 候选键判等经 eqFn（callee = map、非 NULL = 相等；args = (存储键, 搜索键) 2 槽）。
// eqArgs 分配失败（OOM）→ false（表不变）。负载因子 3/4 保证恒有 EMPTY，
// 防御性探测上限 = capacity。

static bool probe(runtime_ctx *ctx, const biu_object *map, uint32_t h, biu_ptr key,
                  size_t *found, size_t *foundBucket,
                  size_t *firstDeleted, size_t *stopBucket)
{
    if (!valid_ctx(ctx))
        return false;
    GCState *state = ctx->state;
    BIU_FN eqFn = map_eq_fn(map);
    if (eqFn == NULL)
        return false;
    size_t capacity = map_capacity(map);
    size_t b = h & (capacity - 1);
    size_t fd = BIU_HASH_MAP_NPOS;
    const biu_tuple *keys = map_keys(map);
    for (size_t i = 0; i < capacity; i++)
    {
        uint32_t slot = bucket_get(map, b);
        if (slot == BIU_HASH_MAP_EMPTY)
        {
            *found = BIU_HASH_MAP_NPOS;
            *foundBucket = BIU_HASH_MAP_NPOS;
            *firstDeleted = fd;
            *stopBucket = b;
            return true;
        }
        if (slot == BIU_HASH_MAP_DELETED)
        {
            if (fd == BIU_HASH_MAP_NPOS)
                fd = b;
        }
        else
        {
            biu_tuple *eqArgs = createGCTuple(state, false, 2);
            if (eqArgs == NULL)
                return false;
            eqArgs->value[0] = (biu_ptr)biu_field_get_ptr(keys->value[slot]); // 存储键（可为 NULL）
            eqArgs->value[1] = key;                                  // 搜索键（可为 NULL）
            ctx->callerFrame->value[BIU_FRAME_ARGS] = (biu_ptr)eqArgs; // 挂载（GC 保护）
            biu_ptr eq = eqFn(ctx, (biu_ptr)map, (biu_ptr)eqArgs);
            ctx->callerFrame->value[BIU_FRAME_ARGS] = NULL;
            if (eq != NULL) // 非 NULL = 相等
            {
                *found = (size_t)slot;
                *foundBucket = b;
                *firstDeleted = fd;
                *stopBucket = BIU_HASH_MAP_NPOS;
                return true;
            }
        }
        b = (b + 1) & (capacity - 1);
    }
    // 防御：跑满 capacity 无 EMPTY（负载因子保证不可达）
    *found = BIU_HASH_MAP_NPOS;
    *foundBucket = BIU_HASH_MAP_NPOS;
    *firstDeleted = fd;
    *stopBucket = BIU_HASH_MAP_NPOS;
    return true;
}

// ---------- 重建（扩容 grow=true / 压缩 grow=false） ----------
// 新建 keys/values/hashIndex/meta（pin=false）→ 按物理序压缩拷贝活条目（墓碑段按
// TOMB_SKIP 批量跳越，同遍历机理），活条目经 map_hash 重哈希（hashFn 契约：同一 key
// 结果稳定）→ 重建索引 → 经 memcpy 写入新 meta → 换入 map body；旧存储失去引用交 GC。
// 中途分配失败：已建对象未接线即不可达 → GC 回收，返回 false，表保持原状。

static bool rebuild(runtime_ctx *ctx, biu_object *map, bool grow)
{
    GCState *state = ctx->state;
    size_t capacity = map_capacity(map);
    size_t newCap = grow ? capacity * 2 : capacity;
    biu_tuple *newKeys = createGCTuple(state, false, newCap);
    biu_tuple *newValues = createGCTuple(state, false, newCap);
    biu_bytes *newIndex = createGCBytes(state, false, newCap * sizeof(uint32_t));
    biu_bytes *newMeta = createGCBytes(state, false, BIU_HASH_MAP_META_SIZE);
    if (newKeys == NULL || newValues == NULL || newIndex == NULL || newMeta == NULL)
        return false;

    for (size_t b = 0; b < newCap; b++)
        bucket_raw_set(newIndex, b, BIU_HASH_MAP_EMPTY);

    uint32_t seed = map_seed(map);
    size_t entriesLen = map_entries(map);
    size_t size = map_size(map);
    const biu_tuple *oldKeys = map_keys(map);
    const biu_tuple *oldValues = map_values(map);
    size_t n = 0;
    // 墓碑段按跳过数量批量跳越（同 first/next 的 TOMB_SKIP 机理）：压缩重建时墓碑
    // 可占 entriesLen 半数以上，逐槽扫描纯浪费；过时前驱无害——落点处再按自身跳过
    // 数量跳，总跳越量不变量成立（见 docs/runtime/hash_map.md §6 remove/遍历）。
    for (size_t i = 0; i < entriesLen; )
    {
        biu_ptr slot = oldKeys->value[i];
        if (BIU_HASH_MAP_IS_TOMB(slot))
        {
            i += BIU_HASH_MAP_TOMB_SKIP(slot); // 墓碑段整体跳越
            continue;
        }
        uint32_t h;
        if (!map_hash(ctx, map, (biu_ptr)biu_field_get_ptr(slot), &h))
            return false; // OOM：已建对象未接线即不可达 → 交 GC；表保持原状
        size_t b = h & (newCap - 1);
        while (bucket_raw_get(newIndex, b) != BIU_HASH_MAP_EMPTY)
            b = (b + 1) & (newCap - 1);
        bucket_raw_set(newIndex, b, (uint32_t)n);
        newKeys->value[n] = slot; // 保留原编码（tag 0 活条目，含 NULL key → 0）
        newValues->value[n] = oldValues->value[i];
        n++;
        i++;
    }

    meta_raw_set_u32(newMeta, BIU_HASH_MAP_META_SEED_OFF, seed);
    meta_raw_set_size(newMeta, BIU_HASH_MAP_META_CAPACITY_OFF, newCap);
    meta_raw_set_size(newMeta, BIU_HASH_MAP_META_SIZE_OFF, size);
    meta_raw_set_size(newMeta, BIU_HASH_MAP_META_ENTRIES_OFF, n);
    meta_raw_set_size(newMeta, BIU_HASH_MAP_META_TOMB_OFF, 0);

    object_set_field(map, BIU_HASH_MAP_KEYS_FIELD, (biu_ptr)newKeys, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_VALUES_FIELD, (biu_ptr)newValues, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_INDEX_FIELD, (biu_ptr)newIndex, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_META_FIELD, (biu_ptr)newMeta, FIELD_TAG_COMMON);
    return true;
}

// ---------- 公共 API ----------

biu_object *biu_hash_map_create(runtime_ctx *ctx, bool pin, uint32_t seed, BIU_FN hashFn, BIU_FN eqFn)
{
    if (ctx == NULL)
        return NULL; // ctx 契约：create 仅需 ctx 非 NULL（不调用 BIU_FN，state 仅用于分配）
    if (hashFn == NULL || eqFn == NULL)
        return NULL; // 防御：函数对象缺失无法哈希/判等
    GCState *state = ctx->state;
    biu_object *map = createGCObject(state, pin, NULL, NULL, 6);
    if (map == NULL)
        return NULL;
    map->extendType = BIU_HASH_MAP_EXTEND_TYPE;

    biu_tuple *keys = createGCTuple(state, false, BIU_HASH_MAP_INIT_CAPACITY);
    biu_tuple *values = createGCTuple(state, false, BIU_HASH_MAP_INIT_CAPACITY);
    biu_bytes *index = createGCBytes(state, false, BIU_HASH_MAP_INIT_CAPACITY * sizeof(uint32_t));
    biu_bytes *meta = createGCBytes(state, false, BIU_HASH_MAP_META_SIZE);
    biu_native *hashNative = createGCNative(state, false, (uintptr_t)hashFn);
    biu_native *eqNative = createGCNative(state, false, (uintptr_t)eqFn);
    if (keys == NULL || values == NULL || index == NULL || meta == NULL ||
        hashNative == NULL || eqNative == NULL)
    {
        // 部分分配失败：解除 pin 交 GC 回收，返回 NULL（表未创建）
        unpinGCItem(map);
        return NULL;
    }
    for (size_t b = 0; b < BIU_HASH_MAP_INIT_CAPACITY; b++)
        bucket_raw_set(index, b, BIU_HASH_MAP_EMPTY);
    meta_raw_set_u32(meta, BIU_HASH_MAP_META_SEED_OFF, seed);
    meta_raw_set_size(meta, BIU_HASH_MAP_META_CAPACITY_OFF, BIU_HASH_MAP_INIT_CAPACITY);
    meta_raw_set_size(meta, BIU_HASH_MAP_META_SIZE_OFF, 0);
    meta_raw_set_size(meta, BIU_HASH_MAP_META_ENTRIES_OFF, 0);
    meta_raw_set_size(meta, BIU_HASH_MAP_META_TOMB_OFF, 0);

    object_set_field(map, BIU_HASH_MAP_KEYS_FIELD, (biu_ptr)keys, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_VALUES_FIELD, (biu_ptr)values, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_INDEX_FIELD, (biu_ptr)index, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_META_FIELD, (biu_ptr)meta, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_HASHFN_FIELD, (biu_ptr)hashNative, FIELD_TAG_COMMON);
    object_set_field(map, BIU_HASH_MAP_EQFN_FIELD, (biu_ptr)eqNative, FIELD_TAG_COMMON);
    return map;
}

bool biu_hash_map_set(runtime_ctx *ctx, biu_object *map, biu_ptr key, biu_ptr value)
{
    if (!valid_map(map))
        return false;
    uint32_t h;
    if (!map_hash(ctx, map, key, &h))
        return false;
    size_t found, foundBucket, firstDeleted, stopBucket;
    if (!probe(ctx, map, h, key, &found, &foundBucket, &firstDeleted, &stopBucket))
        return false;
    if (found != BIU_HASH_MAP_NPOS)
    {
        // 命中 → 仅更新值（键对象保持原样、位置/顺序不变）
        map_values(map)->value[found] = value;
        return true;
    }

    // 未命中 → 负载检查：entriesLen + 1 > capacity * 3/4 时重建
    size_t capacity = map_capacity(map);
    size_t entriesLen = map_entries(map);
    if (entriesLen + 1 > capacity * BIU_HASH_MAP_LOAD_NUM / BIU_HASH_MAP_LOAD_DEN)
    {
        size_t size = map_size(map);
        // size+1 仍超阈值 → 扩容 2 倍；否则仅压缩（entriesLen 压回 ≈ size）
        bool grow = size + 1 > capacity * BIU_HASH_MAP_LOAD_NUM / BIU_HASH_MAP_LOAD_DEN;
        if (!rebuild(ctx, map, grow))
            return false; // OOM：表保持不变
        // 重建后容量可能已变，重新探测（键不变，hashFn 重哈希结果不变——契约：纯函数）
        if (!probe(ctx, map, h, key, &found, &foundBucket, &firstDeleted, &stopBucket))
            return false;
        if (found != BIU_HASH_MAP_NPOS)
        {
            // 理论上不可达（重建保留全部条目、此前未命中）；防御性更新
            map_values(map)->value[found] = value;
            return true;
        }
        entriesLen = map_entries(map);
        capacity = map_capacity(map);
        (void)capacity;
    }

    // 追加（严格保序、不复用洞）：优先复用探测路径上首个 DELETED 桶，否则用 EMPTY 桶
    size_t target = firstDeleted != BIU_HASH_MAP_NPOS ? firstDeleted : stopBucket;
    if (target == BIU_HASH_MAP_NPOS)
        return false; // 防御：无可用桶（负载因子保证不可达）

    biu_tuple *keys = map_keys(map);
    keys->value[entriesLen] = (biu_ptr)biu_field_create((biu_ptr)key, 0); // tag 0 活条目；NULL key → 0
    map_values(map)->value[entriesLen] = value;
    bucket_set(map, target, (uint32_t)entriesLen);
    map_set_entries(map, entriesLen + 1);
    map_set_size(map, map_size(map) + 1);
    return true;
}

biu_ptr biu_hash_map_get(runtime_ctx *ctx, biu_object *map, biu_ptr key)
{
    if (!valid_map(map))
        return NULL;
    uint32_t h;
    if (!map_hash(ctx, map, key, &h))
        return NULL;
    size_t found, foundBucket, firstDeleted, stopBucket;
    if (!probe(ctx, map, h, key, &found, &foundBucket, &firstDeleted, &stopBucket))
        return NULL;
    if (found == BIU_HASH_MAP_NPOS)
        return NULL;
    return map_values(map)->value[found];
}

bool biu_hash_map_contains(runtime_ctx *ctx, biu_object *map, biu_ptr key)
{
    if (!valid_map(map))
        return false;
    uint32_t h;
    if (!map_hash(ctx, map, key, &h))
        return false;
    size_t found, foundBucket, firstDeleted, stopBucket;
    if (!probe(ctx, map, h, key, &found, &foundBucket, &firstDeleted, &stopBucket))
        return false;
    return found != BIU_HASH_MAP_NPOS;
}

bool biu_hash_map_remove(runtime_ctx *ctx, biu_object *map, biu_ptr key)
{
    if (!valid_map(map))
        return false;
    uint32_t h;
    if (!map_hash(ctx, map, key, &h))
        return false;
    size_t found, foundBucket, firstDeleted, stopBucket;
    if (!probe(ctx, map, h, key, &found, &foundBucket, &firstDeleted, &stopBucket))
        return false;
    if (found == BIU_HASH_MAP_NPOS)
        return false;

    // O(1) 删除、零搬移：桶置 DELETED（保探测链）+ keys 槽置 tag=2 墓碑 + values 断引用
    biu_tuple *keys = map_keys(map);
    size_t entriesLen = map_entries(map);
    size_t skip = 1; // 跳过数量 = 自该槽起连续墓碑数
    if (found + 1 < entriesLen && BIU_HASH_MAP_IS_TOMB(keys->value[found + 1]))
        skip = 1 + BIU_HASH_MAP_TOMB_SKIP(keys->value[found + 1]);
    keys->value[found] = (biu_ptr)BIU_HASH_MAP_TOMB_VALUE(skip);
    map_values(map)->value[found] = NULL; // 仅断引用（NULL 是合法值，与墓碑无关）
    bucket_set(map, foundBucket, BIU_HASH_MAP_DELETED);
    map_set_tombs(map, map_tombs(map) + 1);
    map_set_size(map, map_size(map) - 1);

    // 墓碑累积阈值 → 压缩重建（优化；失败无碍——删除已完成，仅墓碑增多）
    size_t tombstones = map_tombs(map);
    if (tombstones * 2 > entriesLen && tombstones >= 8)
        rebuild(ctx, map, false);
    return true;
}

void biu_hash_map_clear(biu_object *map)
{
    if (!valid_map(map))
        return;
    size_t capacity = map_capacity(map);
    biu_tuple *keys = map_keys(map);
    biu_tuple *values = map_values(map);
    for (size_t i = 0; i < capacity; i++)
    {
        keys->value[i] = NULL; // tag 0、NULL 键（活条目标记，非墓碑）
        values->value[i] = NULL;
        bucket_set(map, i, BIU_HASH_MAP_EMPTY);
    }
    map_set_size(map, 0);
    map_set_entries(map, 0);
    map_set_tombs(map, 0);
}

size_t biu_hash_map_size(biu_object *map)
{
    if (!valid_map(map))
        return 0;
    return map_size(map);
}

size_t biu_hash_map_first(biu_object *map)
{
    if (!valid_map(map))
        return BIU_HASH_MAP_NPOS;
    size_t entriesLen = map_entries(map);
    const biu_tuple *keys = map_keys(map);
    size_t i = 0;
    // 墓碑段按跳过数量整体跳越（O(1) 跳越，非逐槽扫描）
    while (i < entriesLen && BIU_HASH_MAP_IS_TOMB(keys->value[i]))
        i += BIU_HASH_MAP_TOMB_SKIP(keys->value[i]);
    return i < entriesLen ? i : BIU_HASH_MAP_NPOS;
}

size_t biu_hash_map_next(biu_object *map, size_t idx)
{
    if (!valid_map(map))
        return BIU_HASH_MAP_NPOS;
    size_t entriesLen = map_entries(map);
    if (idx == BIU_HASH_MAP_NPOS || idx + 1 >= entriesLen)
        return BIU_HASH_MAP_NPOS;
    const biu_tuple *keys = map_keys(map);
    size_t j = idx + 1;
    while (j < entriesLen && BIU_HASH_MAP_IS_TOMB(keys->value[j]))
        j += BIU_HASH_MAP_TOMB_SKIP(keys->value[j]);
    return j < entriesLen ? j : BIU_HASH_MAP_NPOS;
}

biu_ptr biu_hash_map_key_at(biu_object *map, size_t idx)
{
    if (!valid_map(map))
        return NULL;
    size_t entriesLen = map_entries(map);
    if (idx >= entriesLen)
        return NULL;
    const biu_tuple *keys = map_keys(map);
    if (BIU_HASH_MAP_IS_TOMB(keys->value[idx]))
        return NULL;
    return (biu_ptr)biu_field_get_ptr(keys->value[idx]); // NULL key 条目返回 NULL（有效）
}

biu_ptr biu_hash_map_value_at(biu_object *map, size_t idx)
{
    if (!valid_map(map))
        return NULL;
    if (idx >= map_entries(map))
        return NULL;
    return map_values(map)->value[idx];
}

// ---------- 格式助手（标准 BIU_FN；biu_bytes 场景传给 create） ----------

biu_ptr biu_hash_map_hash_bytes(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)ctx;
    // callee = 被操作 map（读 meta seed）；非 map 时按 seed=0 降级（助手本身不依赖 map）
    uint32_t seed = 0;
    if (callee != NULL && ((biu_object *)callee)->head.type == GC_TYPE_OBJECT &&
        ((biu_object *)callee)->extendType == BIU_HASH_MAP_EXTEND_TYPE)
        seed = map_seed((const biu_object *)callee);
    biu_ptr key = ((biu_tuple *)args)->value[0];
    uint32_t h;
    if (key == NULL)
    {
        // NULL key 按 len=0 哈希：MurmurHash3_x86_32 对 len=0 不解引用 key，安全
        MurmurHash3_x86_32(NULL, 0, seed, &h);
        return (biu_ptr)(uintptr_t)h;
    }
    const biu_bytes *kb = (const biu_bytes *)key;
    // 格式契约：非 NULL key 为 biu_bytes（hashFn/eqFn 由调用方与 key 格式一致保证）；
    // 类型不符按 len=0 处理（防御，避免读任意内存）
    if (kb->head.type != GC_TYPE_BYTES)
    {
        MurmurHash3_x86_32(NULL, 0, seed, &h);
        return (biu_ptr)(uintptr_t)h;
    }
    if (kb->size > (size_t)INT_MAX)
        return NULL; // murmur 长度参数为 int；超限返回 0（低 32 位 = 0）
    MurmurHash3_x86_32(kb->value, (int)kb->size, seed, &h);
    return (biu_ptr)(uintptr_t)h;
}

biu_ptr biu_hash_map_eq_bytes(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)ctx;
    (void)callee;
    biu_ptr a = ((biu_tuple *)args)->value[0];
    biu_ptr b = ((biu_tuple *)args)->value[1];
    if (a == NULL && b == NULL)
        return (biu_ptr)(uintptr_t)1; // 非 NULL = 相等
    if (a == NULL || b == NULL)
        return NULL;
    const biu_bytes *ba = (const biu_bytes *)a;
    const biu_bytes *bb = (const biu_bytes *)b;
    // 格式契约：两个非 NULL 参数为 biu_bytes（与 hash 助手一致由调用方保证）
    if (ba->head.type != GC_TYPE_BYTES || bb->head.type != GC_TYPE_BYTES)
        return NULL;
    if (ba->size != bb->size)
        return NULL;
    if (memcmp(ba->value, bb->value, ba->size) != 0)
        return NULL;
    return (biu_ptr)(uintptr_t)1;
}
