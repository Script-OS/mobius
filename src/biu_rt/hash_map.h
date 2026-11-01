#ifndef BIU_RT_HASH_MAP_H
#define BIU_RT_HASH_MAP_H

// 保序 hash 表工具类（docs/runtime/hash_map.md）。
// 定位：GC 管理的、严格保序（遍历按插入顺序）的 hash 表。接口 key 为格式无关的 biu_ptr
//（当前仅提供 biu_bytes 的哈希/判等 BIU_FN 助手）；NULL 也是有效 key。
// 哈希/判等算法不内嵌实现：由 map body 中两个函数对象（hashFn / eqFn，标准 BIU_FN 签名）
// 提供，create 时固定传入（biu_bytes 场景传 biu_hash_map_hash_bytes / biu_hash_map_eq_bytes）。
//
// 设计约束（用户修订要求，全部落实）：
//   - 句柄不是 C 结构体：map 主对象为 biu_object（extendType = BIU_HASH_MAP_EXTEND_TYPE），
//     body 6 槽（keys / values / hashIndex / meta / hashFn / eqFn），不存在自定义 C 类型持有 GC 指针；
//   - 不存储 GCState：分配/调用类函数以 runtime_ctx* 传入（state 经 ctx->state 取得），纯访问函数不分配；
//   - 所有数据存于 GC 对象：keys/values 为 biu_tuple，hashIndex/meta 为 biu_bytes，
//     hashFn/eqFn 为 biu_native（value 存 BIU_FN 代码指针，不被 GC 追踪）；
//   - 墓碑不使用 NULL：keys 槽位 tag=2（BIU_TUPLE_TAG_TOMBSTONE）标记墓碑，
//     高 32 位存储跳过数量（无位图、零额外存储）；
//   - NULL 是有效 key：由 hashFn/eqFn 判别（bytes 助手：NULL 按 len=0 哈希、NULL==NULL 相等）；
//   - meta 部分为单个 biu_bytes（body[3]，40 字节），字段经 memcpy 按偏移读写，
//     无 C 结构体、无 C 侧元数据变量。

#include "gc/gc.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // map 识别：与既有 BIU_*_EXTEND_TYPE（1-8）互异；GC 不读取该值，仅作识别。
#define BIU_HASH_MAP_EXTEND_TYPE 9u

    // map body 槽位
#define BIU_HASH_MAP_KEYS_FIELD   0u // biu_tuple，长度 = capacity；槽位为 biu_field 编码（tag 0 = 活条目 / tag 2 = 墓碑）
#define BIU_HASH_MAP_VALUES_FIELD 1u // biu_tuple，长度 = capacity；value[i] = 值（裸 biu_ptr，可为 NULL）
#define BIU_HASH_MAP_INDEX_FIELD  2u // biu_bytes，uint32[capacity] 桶数组（桶 → 条目物理下标）
#define BIU_HASH_MAP_META_FIELD   3u // biu_bytes，40 字节内嵌全部元数据（memcpy 按偏移读写）
#define BIU_HASH_MAP_HASHFN_FIELD 4u // biu_native，value = key 哈希 BIU_FN 代码指针（body 槽追踪保活，value 不追踪）
#define BIU_HASH_MAP_EQFN_FIELD   5u // biu_native，value = key 判等 BIU_FN 代码指针

    // meta（biu_bytes 内嵌字段，memcpy 访问；同 vTable 头部模式，见 type_sys.c §9.3）
#define BIU_HASH_MAP_META_SEED_OFF      0u  // uint32_t seed（murmur 种子；4-7 为填充）
#define BIU_HASH_MAP_META_CAPACITY_OFF  8u  // size_t capacity（桶数，2 的幂；keys/values/hashIndex 长度均 == capacity）
#define BIU_HASH_MAP_META_SIZE_OFF      16u // size_t size（存活条目数）
#define BIU_HASH_MAP_META_ENTRIES_OFF   24u // size_t entriesLen（物理条目数 = size + tombstones，只追加）
#define BIU_HASH_MAP_META_TOMB_OFF      32u // size_t tombstones（墓碑数）
#define BIU_HASH_MAP_META_SIZE          40u

    // 桶哨兵（hashIndex 桶数组取值）：桶级墓碑，保探测链
#define BIU_HASH_MAP_EMPTY   ((uint32_t)0xFFFFFFFFu)
#define BIU_HASH_MAP_DELETED ((uint32_t)0xFFFFFFFEu)

#define BIU_HASH_MAP_NPOS         ((size_t)-1)
#define BIU_HASH_MAP_INIT_CAPACITY 8u
#define BIU_HASH_MAP_LOAD_NUM      3u
#define BIU_HASH_MAP_LOAD_DEN      4u // 负载因子 3/4

    // 墓碑编码（keys 槽位，tag=2；BIU_TUPLE_TAG_TOMBSTONE 见 runtime.h）。
    // 无位图、零额外存储（约束⑭）：高 32 位 = 跳过数量（自该槽起连续墓碑数），低 2 位 = 2。
    // 限制：跳过数量为 uint32，要求 capacity < 2^32（需 2^29 条以上条目才会触达，实际不可达）。
#define BIU_HASH_MAP_TOMB_VALUE(skip) \
    ((biu_ptr)(((uint64_t)(uint32_t)(skip) << 32) | BIU_TUPLE_TAG_TOMBSTONE))
#define BIU_HASH_MAP_TOMB_SKIP(field) \
    ((size_t)((uint64_t)(field) >> 32))
#define BIU_HASH_MAP_IS_TOMB(field) \
    (biu_field_get_tag((biu_field)(field)) == BIU_TUPLE_TAG_TOMBSTONE)

    // 空表；失败（OOM / hashFn 或 eqFn 为 NULL）返回 NULL。pin=true 时 map 每轮 PREPARE
    // 重新置灰、不被清扫（vTable 缓存等挂 GCState/全局的场合用 pin=true；否则由持有方保持可达）。
    // hashFn/eqFn 为 key 哈希/判等函数（标准 BIU_FN，见文件尾部两个格式助手）：
    //   hashFn：callee = 被操作 map（读 meta seed）；args = (key,) 1 槽；返回低 32 位 = 哈希；
    //   eqFn：callee = 被操作 map；args = (存储键, 搜索键) 2 槽；非 NULL = 相等。
    // 两函数均不得修改被操作 map；hash 结果须对同一 key 稳定（rebuild 重哈希依赖）。
    // ctx 契约：仅需 ctx != NULL（create 不调用 BIU_FN，state 经 ctx->state 用于分配）。
    biu_object *biu_hash_map_create(runtime_ctx *ctx, bool pin, uint32_t seed, BIU_FN hashFn, BIU_FN eqFn);

    // key 可为 NULL（NULL 是有效 key，由 hashFn/eqFn 判别）。命中 → 仅更新 value（键对象
    // 保持原样、位置不变）；未命中 → 追加（严格保序，不复用洞）。失败（OOM / 入参非法）
    // 返回 false。ctx 须非 NULL 且 ctx->callerFrame 非 NULL（内部 hash/判等调用挂载 args 用）。
    bool biu_hash_map_set(runtime_ctx *ctx, biu_object *map, biu_ptr key, biu_ptr value);

    // key 可为 NULL；返回 NULL = 不存在或值为 NULL（存在性用 contains 判别）。ctx 契约同 set。
    biu_ptr biu_hash_map_get(runtime_ctx *ctx, biu_object *map, biu_ptr key);
    bool biu_hash_map_contains(runtime_ctx *ctx, biu_object *map, biu_ptr key);

    // key 可为 NULL；false = 键不存在或入参非法。ctx 契约同 set。
    bool biu_hash_map_remove(runtime_ctx *ctx, biu_object *map, biu_ptr key);

    // 清空（保留存储）：槽全 NULL（tag 0）、桶全 EMPTY、meta 计数归零。
    void biu_hash_map_clear(biu_object *map);

    size_t biu_hash_map_size(biu_object *map);

    // 保序遍历：first 返回首个活条目物理下标（空表 = NPOS）；next(idx) 返回 idx 之后的
    // 下一个活条目物理下标。遍历严格按插入顺序（墓碑段经跳过数量整体跳越）。
    // 注意：遍历期间不得 insert/remove/clear（重建会重编号）；下标仅对当前状态有效。
    size_t biu_hash_map_first(biu_object *map);
    size_t biu_hash_map_next(biu_object *map, size_t idx);

    // 活条目键/值：NULL key 条目 key_at 返回 NULL（有效）；值可为 NULL。
    biu_ptr biu_hash_map_key_at(biu_object *map, size_t idx);
    biu_ptr biu_hash_map_value_at(biu_object *map, size_t idx);

    // —— 格式助手（标准 BIU_FN；biu_bytes 场景显式传给 create；key 格式由调用方
    //    与 hashFn/eqFn 一致保证）——
    // key 哈希：callee = 被操作 map（读 meta seed；非 map 时按 seed=0 降级）；args = (key,) 1 槽；
    // NULL key 按 len=0 哈希；非 NULL key 须为 biu_bytes（size > INT_MAX → 返回 0，
    // murmur 长度参数为 int 的上限检查）；返回低 32 位 = 哈希。
    biu_ptr biu_hash_map_hash_bytes(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);
    // key 判等：args = (a, b) 2 槽；NULL==NULL 相等、一 NULL 一非 NULL 不等、两个非 NULL
    // biu_bytes 按 size + 内容相等；非 NULL = 相等。
    biu_ptr biu_hash_map_eq_bytes(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_HASH_MAP_H
