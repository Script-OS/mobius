// 单元测试：保序 hash 表工具类（src/biu_rt/hash_map.h + hash_map.c）
//
// 测试基准（oracle）：docs/runtime/hash_map.md
//   - map 主对象为 biu_object（extendType = 9），body 6 槽：
//     keys（biu_tuple，槽位 biu_field 编码：tag 0 活条目 / tag 2 墓碑，高 32 位跳过数量）、
//     values（biu_tuple，裸 biu_ptr，NULL 是有效值）、hashIndex（biu_bytes uint32 桶数组）、
//     meta（biu_bytes，40 字节内嵌全部元数据，memcpy 按 BIU_HASH_MAP_META_*_OFF 访问）、
//     hashFn/eqFn（biu_native 函数对象，value = BIU_FN 代码指针，body 槽追踪保活）；
//   - 接口 key 为格式无关 biu_ptr（NULL 是有效 key）；hash 内部经 body 中 hashFn 计算
//     （callee = map、args = (key,)、低 32 位 = 哈希），判等经 eqFn
//     （callee = map、args = (存储键, 搜索键)、非 NULL = 相等）；
//     biu_bytes 场景用 biu_hash_map_hash_bytes / biu_hash_map_eq_bytes 助手；
//   - 遍历严格按插入顺序；墓碑段按跳过数量整体跳越；
//   - 删除 O(1)：桶置 DELETED + keys 槽 tag=2 墓碑 + values 断引用；
//   - 墓碑累积（tombstones*2 > entriesLen 且 >= 8）或负载超 3/4 时重建压缩/扩容。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "../src/biu_rt/hash_map.h"
#include "../src/biu_rt/call.h"

namespace
{
    // RAII 夹具：独立 GCState（含独立 GC 堆与队列堆）+ pin 固定底部帧 + runtime_ctx
    //（帧经 value[2]（BIU_FRAME_ARGS）挂载 hash/eq 调用的 args 元组，GC 保护；
    // 参照 test/call_test.cpp 的 CallTestFixture 模式）
    struct HashMapTestFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;

        HashMapTestFixture() : state(createGCState())
        {
            frame = biu_frame_create(state, true, 8);
            biu_runtime_ctx_init(&ctx, state); // 清零 + 分配 vtableCache（本文件不消费，卫生性）
            ctx.callerFrame = frame;
        }

        ~HashMapTestFixture()
        {
            releaseGCState(state);
        }
    };

    // 创建未 pin 的 biu_bytes（键 / 值均用此工具；内容拷贝进 value）
    static biu_bytes *mkBytes(GCState *state, const std::string &s)
    {
        biu_bytes *b = createGCBytes(state, false, s.size());
        if (!s.empty())
            std::memcpy(b->value, s.data(), s.size());
        return b;
    }

    // meta 字段读取（经 biu_bytes + BIU_HASH_MAP_META_*_OFF，memcpy 同实现）
    static uint32_t metaU32(biu_object *map, size_t off)
    {
        biu_bytes *meta = (biu_bytes *)object_get_field(map, BIU_HASH_MAP_META_FIELD);
        uint32_t v;
        std::memcpy(&v, meta->value + off, sizeof(v));
        return v;
    }

    static size_t metaSize(biu_object *map, size_t off)
    {
        biu_bytes *meta = (biu_bytes *)object_get_field(map, BIU_HASH_MAP_META_FIELD);
        size_t v;
        std::memcpy(&v, meta->value + off, sizeof(v));
        return v;
    }

    // 保序遍历收集（NULL key 条目以 "<null>" 表示）
    static std::vector<std::string> iterate(biu_object *map)
    {
        std::vector<std::string> out;
        for (size_t i = biu_hash_map_first(map); i != BIU_HASH_MAP_NPOS;
             i = biu_hash_map_next(map, i))
        {
            biu_ptr k = biu_hash_map_key_at(map, i);
            if (k == nullptr)
                out.push_back("<null>");
            else
            {
                const biu_bytes *kb = (const biu_bytes *)k;
                out.push_back(std::string((const char *)kb->value, kb->size));
            }
        }
        return out;
    }

    // 自写 hash/eq 的观测记录（文件级 static；单线程测试安全，每用例起始重置）
    struct FnRecord
    {
        int hashCalls = 0;
        int eqCalls = 0;
        biu_ptr hashCallee = nullptr;
        biu_ptr hashArgs = nullptr;
        biu_ptr eqCallee = nullptr;
        biu_ptr eqArg0 = nullptr; // 最近一次 eq 的「存储键」
        biu_ptr eqArg1 = nullptr; // 最近一次 eq 的「搜索键」
        bool eqResult = false;
        bool intact = true; // gcHash/gcEq 内 GC×2 后搜索键仍为完整 biu_bytes（mount 保护）
    };
    static FnRecord g_rec;

    // hash：key 指针低位作桶位（确定性、可复算验证「返回低 32 位被用作桶位」）
    static biu_ptr ptrLowHash(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        g_rec.hashCalls++;
        g_rec.hashCallee = callee;
        g_rec.hashArgs = args;
        biu_ptr key = ((biu_tuple *)args)->value[0];
        return (biu_ptr)(uintptr_t)((uintptr_t)key >> 4);
    }

    // hash：恒返回 42（强制全 key 同桶 → 线性探测链压力）
    static biu_ptr constHash(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        (void)callee;
        (void)args;
        return (biu_ptr)(uintptr_t)42;
    }

    // eq：指针恒等（非 NULL = 相等）；记录调用约定（callee / args / 结果）
    static biu_ptr identityEq(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        g_rec.eqCalls++;
        g_rec.eqCallee = callee;
        g_rec.eqArg0 = ((biu_tuple *)args)->value[0];
        g_rec.eqArg1 = ((biu_tuple *)args)->value[1];
        g_rec.eqResult = (g_rec.eqArg0 == g_rec.eqArg1);
        return g_rec.eqResult ? (biu_ptr)(uintptr_t)1 : nullptr;
    }

    // hash：内部 GC×2 → 读 key 内容计算哈希；校验搜索键未被回收（mount 保护）
    static biu_ptr gcHash(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        biu_ptr key = ((biu_tuple *)args)->value[0];
        if (key == NULL)
            return (biu_ptr)(uintptr_t)0;
        const biu_bytes *kb = (const biu_bytes *)key;
        size_t len = kb->size;
        uint8_t copy[64];
        std::memcpy(copy, kb->value, len < sizeof(copy) ? len : sizeof(copy));
        uint8_t typeBefore = kb->head.type;
        GCCollect(ctx->state, nullptr);
        GCCollect(ctx->state, nullptr);
        // 若挂载失效，key 已被回收：同尺寸分配会复用其块（calloc 清零 + 覆写）→ 下方校验失败
        biu_bytes *scratch = createGCBytes(ctx->state, false, len);
        if (scratch != NULL)
            std::memset(scratch->value, 0xCC, len);
        kb = (const biu_bytes *)key;
        bool intact = kb->head.type == typeBefore && kb->head.type == GC_TYPE_BYTES &&
                      (len == 0 || std::memcmp(kb->value, copy, len) == 0);
        g_rec.intact = g_rec.intact && intact;
        if (!intact || kb->size > sizeof(copy))
            return (biu_ptr)(uintptr_t)0xBAD; // 已损坏：返回错乱桶位（查找必然失败）
        // 内容确定性哈希（FNV-1a）
        uint32_t h = 2166136261u;
        for (size_t i = 0; i < kb->size; i++)
            h = (h ^ kb->value[i]) * 16777619u;
        return (biu_ptr)(uintptr_t)h;
    }

    // eq：内部 GC×2 → 内容比较；校验两键未被回收（mount 保护）
    static biu_ptr gcEq(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        biu_ptr a = ((biu_tuple *)args)->value[0];
        biu_ptr b = ((biu_tuple *)args)->value[1];
        GCCollect(ctx->state, nullptr);
        GCCollect(ctx->state, nullptr);
        bool okA = a == NULL || ((const biu_bytes *)a)->head.type == GC_TYPE_BYTES;
        bool okB = b == NULL || ((const biu_bytes *)b)->head.type == GC_TYPE_BYTES;
        g_rec.intact = g_rec.intact && okA && okB;
        g_rec.eqCalls++;
        if (a == NULL && b == NULL)
            return (biu_ptr)(uintptr_t)1;
        if (a == NULL || b == NULL)
            return nullptr;
        const biu_bytes *ba = (const biu_bytes *)a;
        const biu_bytes *bb = (const biu_bytes *)b;
        if (ba->size != bb->size || ba->size > 64)
            return nullptr;
        return std::memcmp(ba->value, bb->value, ba->size) == 0 ? (biu_ptr)(uintptr_t)1 : nullptr;
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. CreateEmpty：结构、extendType、meta 初值（经 biu_bytes 偏移读取）、函数对象槽位
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.CreateEmpty", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0x12345678u,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);
    CHECK(map->head.type == GC_TYPE_OBJECT);
    CHECK(map->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(map->extendType == 9);
    CHECK(map->size == 6); // body 6 槽

    // keys / values：biu_tuple，长度 == INIT_CAPACITY
    biu_tuple *keys = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_KEYS_FIELD);
    biu_tuple *values = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_VALUES_FIELD);
    REQUIRE(keys != nullptr);
    REQUIRE(values != nullptr);
    CHECK(keys->head.type == GC_TYPE_TUPLE);
    CHECK(keys->size == BIU_HASH_MAP_INIT_CAPACITY);
    CHECK(values->head.type == GC_TYPE_TUPLE);
    CHECK(values->size == BIU_HASH_MAP_INIT_CAPACITY);

    // hashIndex：biu_bytes uint32 桶数组，全部 EMPTY
    biu_bytes *index = (biu_bytes *)object_get_field(map, BIU_HASH_MAP_INDEX_FIELD);
    REQUIRE(index != nullptr);
    CHECK(index->head.type == GC_TYPE_BYTES);
    CHECK(index->size == BIU_HASH_MAP_INIT_CAPACITY * sizeof(uint32_t));
    for (size_t b = 0; b < BIU_HASH_MAP_INIT_CAPACITY; b++)
    {
        uint32_t v;
        std::memcpy(&v, index->value + b * sizeof(uint32_t), sizeof(v));
        CHECK(v == BIU_HASH_MAP_EMPTY);
    }

    // meta：biu_bytes，逐字段断言
    biu_bytes *meta = (biu_bytes *)object_get_field(map, BIU_HASH_MAP_META_FIELD);
    REQUIRE(meta != nullptr);
    CHECK(meta->head.type == GC_TYPE_BYTES);
    CHECK(meta->size == BIU_HASH_MAP_META_SIZE);
    CHECK(metaU32(map, BIU_HASH_MAP_META_SEED_OFF) == 0x12345678u);
    CHECK(metaSize(map, BIU_HASH_MAP_META_CAPACITY_OFF) == BIU_HASH_MAP_INIT_CAPACITY);
    CHECK(metaSize(map, BIU_HASH_MAP_META_SIZE_OFF) == 0);
    CHECK(metaSize(map, BIU_HASH_MAP_META_ENTRIES_OFF) == 0);
    CHECK(metaSize(map, BIU_HASH_MAP_META_TOMB_OFF) == 0);

    // hashFn / eqFn：biu_native 函数对象（value = 传入的 BIU_FN 代码指针）
    biu_native *hashNative = (biu_native *)object_get_field(map, BIU_HASH_MAP_HASHFN_FIELD);
    biu_native *eqNative = (biu_native *)object_get_field(map, BIU_HASH_MAP_EQFN_FIELD);
    REQUIRE(hashNative != nullptr);
    REQUIRE(eqNative != nullptr);
    CHECK(hashNative->head.type == GC_TYPE_NATIVE);
    CHECK(eqNative->head.type == GC_TYPE_NATIVE);
    CHECK(hashNative->value == (uintptr_t)biu_hash_map_hash_bytes);
    CHECK(eqNative->value == (uintptr_t)biu_hash_map_eq_bytes);

    CHECK(biu_hash_map_size(map) == 0);
    CHECK(biu_hash_map_first(map) == BIU_HASH_MAP_NPOS);
}

// ---------------------------------------------------------------------------
// 2. SetGetContains：插入取回、contains 真/假
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.SetGetContains", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 42,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *k = mkBytes(f.state, "hello");
    biu_bytes *v = mkBytes(f.state, "world");
    CHECK(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)v));
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k));
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)k) == (biu_ptr)v);
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, (biu_ptr)mkBytes(f.state, "nope")));
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)mkBytes(f.state, "nope")) == nullptr);
    CHECK(biu_hash_map_size(map) == 1);
}

// ---------------------------------------------------------------------------
// 3. SetOrder：first/next 遍历严格按插入顺序
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.SetOrder", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *a = mkBytes(f.state, "A");
    biu_bytes *b = mkBytes(f.state, "B");
    biu_bytes *c = mkBytes(f.state, "C");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)a, (biu_ptr)a));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)b, (biu_ptr)b));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)c, (biu_ptr)c));

    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 3);
    CHECK(order[0] == "A");
    CHECK(order[1] == "B");
    CHECK(order[2] == "C");
}

// ---------------------------------------------------------------------------
// 4. UpdateExisting：同内容不同对象再插入 → 仅 value 更新、size 不变、
//    位置/顺序不变、键对象保持原对象
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.UpdateExisting", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 7,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *key1 = mkBytes(f.state, "k");
    biu_bytes *key2 = mkBytes(f.state, "k"); // 同内容、不同对象
    biu_bytes *v1 = mkBytes(f.state, "v1");
    biu_bytes *v2 = mkBytes(f.state, "v2");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)key1, (biu_ptr)v1));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)key2, (biu_ptr)v2));

    CHECK(biu_hash_map_size(map) == 1); // 未新增条目
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)key1) == (biu_ptr)v2); // 值已更新
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)key2) == (biu_ptr)v2);

    // 键对象保持原对象（key1），位置/顺序不变
    size_t i = biu_hash_map_first(map);
    REQUIRE(i != BIU_HASH_MAP_NPOS);
    CHECK(biu_hash_map_key_at(map, i) == (biu_ptr)key1);
    CHECK(biu_hash_map_key_at(map, i) != (biu_ptr)key2);
    CHECK(biu_hash_map_value_at(map, i) == (biu_ptr)v2);
    CHECK(biu_hash_map_next(map, i) == BIU_HASH_MAP_NPOS);
}

// ---------------------------------------------------------------------------
// 5. NullKeySemantics：NULL 是有效 key（插入/contains/get/remove 全链路）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.NullKeySemantics", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 3,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *v = mkBytes(f.state, "null-key-value");
    CHECK(biu_hash_map_set(&f.ctx, map, nullptr, (biu_ptr)v));
    CHECK(biu_hash_map_size(map) == 1);
    CHECK(biu_hash_map_contains(&f.ctx, map, nullptr));
    CHECK(biu_hash_map_get(&f.ctx, map, nullptr) == (biu_ptr)v);

    // NULL key 条目在遍历中可见（key_at 返回 NULL）
    size_t i = biu_hash_map_first(map);
    REQUIRE(i != BIU_HASH_MAP_NPOS);
    CHECK(biu_hash_map_key_at(map, i) == nullptr);
    CHECK(biu_hash_map_value_at(map, i) == (biu_ptr)v);

    // remove(NULL key) → true；size 正确追踪
    CHECK(biu_hash_map_remove(&f.ctx, map, nullptr));
    CHECK(biu_hash_map_size(map) == 0);
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, nullptr));
    CHECK_FALSE(biu_hash_map_remove(&f.ctx, map, nullptr)); // 已删除 → false
}

// ---------------------------------------------------------------------------
// 6. NullKeyAndEmptyBytesCoexist：NULL key 与空 biu_bytes key 同哈希桶链，
//    互为不同条目，删除互不影响
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.NullKeyAndEmptyBytesCoexist", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *empty = mkBytes(f.state, ""); // size=0，与 NULL key 同 len=0 哈希
    biu_bytes *vNull = mkBytes(f.state, "v-null");
    biu_bytes *vEmpty = mkBytes(f.state, "v-empty");
    REQUIRE(biu_hash_map_set(&f.ctx, map, nullptr, (biu_ptr)vNull));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)empty, (biu_ptr)vEmpty));

    CHECK(biu_hash_map_size(map) == 2); // 互为不同条目
    CHECK(biu_hash_map_contains(&f.ctx, map, nullptr));
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)empty));
    CHECK(biu_hash_map_get(&f.ctx, map, nullptr) == (biu_ptr)vNull);
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)empty) == (biu_ptr)vEmpty);

    // 删除 NULL key 不影响空 bytes 条目（同链，桶级 DELETED 保链）
    CHECK(biu_hash_map_remove(&f.ctx, map, nullptr));
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, nullptr));
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)empty));
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)empty) == (biu_ptr)vEmpty);
    CHECK(biu_hash_map_size(map) == 1);

    // 反向：删除空 bytes 后 NULL key 条目也不受影响
    REQUIRE(biu_hash_map_set(&f.ctx, map, nullptr, (biu_ptr)vNull));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)empty));
    CHECK(biu_hash_map_contains(&f.ctx, map, nullptr));
    CHECK(biu_hash_map_get(&f.ctx, map, nullptr) == (biu_ptr)vNull);
}

// ---------------------------------------------------------------------------
// 7. NullValueSemantics：value=NULL 是有效值（与墓碑无关）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.NullValueSemantics", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *k = mkBytes(f.state, "k");
    CHECK(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, nullptr)); // NULL 值
    CHECK(biu_hash_map_size(map) == 1);
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k));
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)k) == nullptr); // 存在但值为 NULL

    // 删除该条目 → 墓碑创建、遍历正确跳过（NULL 值 ≠ 墓碑）
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k));
    CHECK(biu_hash_map_size(map) == 0);
    CHECK(biu_hash_map_first(map) == BIU_HASH_MAP_NPOS);
    CHECK(metaSize(map, BIU_HASH_MAP_META_TOMB_OFF) == 1);

    // 再插入同键正常
    CHECK(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)mkBytes(f.state, "again")));
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)k) != nullptr);
}

// ---------------------------------------------------------------------------
// 8. RemoveTombstone：删 B → 遍历保序 A,C；B 槽为 tag=2 墓碑且跳过数量==1；
//    values[B] 断引用为 NULL
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.RemoveTombstone", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *a = mkBytes(f.state, "A");
    biu_bytes *b = mkBytes(f.state, "B");
    biu_bytes *c = mkBytes(f.state, "C");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)a, (biu_ptr)a));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)b, (biu_ptr)b));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)c, (biu_ptr)c));

    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)b));
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, (biu_ptr)b));
    CHECK(biu_hash_map_size(map) == 2);
    CHECK(metaSize(map, BIU_HASH_MAP_META_TOMB_OFF) == 1);
    CHECK(metaSize(map, BIU_HASH_MAP_META_ENTRIES_OFF) == 3); // 物理条目仍 3（墓碑不回收洞）

    // B 槽内部断言：tag=2 墓碑 + 跳过数量 1 + values 断引用
    biu_tuple *keys = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_KEYS_FIELD);
    biu_tuple *values = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_VALUES_FIELD);
    CHECK(BIU_HASH_MAP_IS_TOMB(keys->value[1]));
    CHECK(BIU_HASH_MAP_TOMB_SKIP(keys->value[1]) == 1);
    CHECK(values->value[1] == nullptr);

    // 遍历保序 A,C
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 2);
    CHECK(order[0] == "A");
    CHECK(order[1] == "C");
}

// ---------------------------------------------------------------------------
// 9. RemoveAbsent：删不存在键 → false
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.RemoveAbsent", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    CHECK_FALSE(biu_hash_map_remove(&f.ctx, map, (biu_ptr)mkBytes(f.state, "x")));
    CHECK_FALSE(biu_hash_map_remove(&f.ctx, map, nullptr));

    biu_bytes *k = mkBytes(f.state, "k");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, nullptr));
    CHECK_FALSE(biu_hash_map_remove(&f.ctx, map, (biu_ptr)mkBytes(f.state, "other")));
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k));
}

// ---------------------------------------------------------------------------
// 10. ReinsertAfterRemove：删 B 后插 D → 追加（不复用洞），遍历 A,C,D
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.ReinsertAfterRemove", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *a = mkBytes(f.state, "A");
    biu_bytes *b = mkBytes(f.state, "B");
    biu_bytes *c = mkBytes(f.state, "C");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)a, (biu_ptr)a));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)b, (biu_ptr)b));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)c, (biu_ptr)c));
    REQUIRE(biu_hash_map_remove(&f.ctx, map, (biu_ptr)b));

    biu_bytes *d = mkBytes(f.state, "D");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)d, (biu_ptr)d));

    CHECK(biu_hash_map_size(map) == 3);
    CHECK(metaSize(map, BIU_HASH_MAP_META_ENTRIES_OFF) == 4); // 追加到物理尾
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 3);
    CHECK(order[0] == "A");
    CHECK(order[1] == "C");
    CHECK(order[2] == "D");
}

// ---------------------------------------------------------------------------
// 11. TombstoneSkipMerge：连续删除 h+3..h（从右向左）→ 单墓碑段合并，
//     TOMB_SKIP(keys[h]) == 4，遍历一次性跳过整段
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.TombstoneSkipMerge", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *k[4];
    for (int i = 0; i < 4; i++)
    {
        k[i] = mkBytes(f.state, std::string(1, 'A' + i));
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k[i], (biu_ptr)k[i]));
    }

    // 从右向左删除：D,C,B,A
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[3]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[2]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[1]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[0]));

    // 单墓碑段：keys[0] 跳过数量 == 4，中间槽位均为墓碑
    biu_tuple *keys = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_KEYS_FIELD);
    CHECK(BIU_HASH_MAP_IS_TOMB(keys->value[0]));
    CHECK(BIU_HASH_MAP_TOMB_SKIP(keys->value[0]) == 4);
    for (int i = 1; i < 4; i++)
        CHECK(BIU_HASH_MAP_IS_TOMB(keys->value[i]));

    CHECK(biu_hash_map_size(map) == 0);
    CHECK(biu_hash_map_first(map) == BIU_HASH_MAP_NPOS); // 一次跳越越过整段
}

// ---------------------------------------------------------------------------
// 12. TombstoneSkipAdjacent：连续删除 h..h+3（从左向右）→ 相邻子段（不合并），
//     各段 S 值正确、遍历仍严格正确（过时 S 落点再跳）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.TombstoneSkipAdjacent", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *k[4];
    for (int i = 0; i < 4; i++)
    {
        k[i] = mkBytes(f.state, std::string(1, 'A' + i));
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k[i], (biu_ptr)k[i]));
    }

    // 从左向右删除：A,B,C,D
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[0]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[1]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[2]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[3]));

    // 相邻子段（不合并）：各槽独立墓碑，跳过数量各为 1
    biu_tuple *keys = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_KEYS_FIELD);
    for (int i = 0; i < 4; i++)
    {
        CHECK(BIU_HASH_MAP_IS_TOMB(keys->value[i]));
        CHECK(BIU_HASH_MAP_TOMB_SKIP(keys->value[i]) == 1);
    }

    // 遍历严格正确：从 keys[0] 起每次跳 1，全部跳过 → NPOS
    CHECK(biu_hash_map_size(map) == 0);
    CHECK(biu_hash_map_first(map) == BIU_HASH_MAP_NPOS);

    // 混合场景：先删 D（S=1），再删 B（后继 C 活 → S=1），再删 C（后继 D 墓碑
    // S=1 → S=2）：B 的 S=1 过时（落点 C 是新墓碑），遍历落点再跳仍正确。
    biu_object *map2 = biu_hash_map_create(&f.ctx, true, 0,
                                           biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map2 != nullptr);
    for (int i = 0; i < 4; i++)
    {
        biu_bytes *kk = mkBytes(f.state, std::string(1, 'A' + i));
        REQUIRE(biu_hash_map_set(&f.ctx, map2, (biu_ptr)kk, (biu_ptr)kk));
    }
    REQUIRE(biu_hash_map_remove(&f.ctx, map2, (biu_ptr)mkBytes(f.state, "D")));
    REQUIRE(biu_hash_map_remove(&f.ctx, map2, (biu_ptr)mkBytes(f.state, "B")));
    REQUIRE(biu_hash_map_remove(&f.ctx, map2, (biu_ptr)mkBytes(f.state, "C")));
    biu_tuple *keys2 = (biu_tuple *)object_get_field(map2, BIU_HASH_MAP_KEYS_FIELD);
    CHECK(BIU_HASH_MAP_IS_TOMB(keys2->value[1])); // B：S=1（创建时后继 C 活）
    CHECK(BIU_HASH_MAP_TOMB_SKIP(keys2->value[1]) == 1);
    CHECK(BIU_HASH_MAP_IS_TOMB(keys2->value[2])); // C：S=2（吸收 D）
    CHECK(BIU_HASH_MAP_TOMB_SKIP(keys2->value[2]) == 2);
    // 遍历：A 活 → B 跳过 1 落到 C（新墓碑）→ 再跳 2 → 越界 → 仅剩 A
    std::vector<std::string> order = iterate(map2);
    REQUIRE(order.size() == 1);
    CHECK(order[0] == "A");
}

// ---------------------------------------------------------------------------
// 13. Clear：清空后计数归零、槽非墓碑、再插入正常且顺序重排
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.Clear", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *a = mkBytes(f.state, "A");
    biu_bytes *b = mkBytes(f.state, "B");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)a, (biu_ptr)a));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)b, (biu_ptr)b));
    REQUIRE(biu_hash_map_remove(&f.ctx, map, (biu_ptr)a)); // 制造墓碑，验证清空一并清除

    biu_hash_map_clear(map);
    CHECK(biu_hash_map_size(map) == 0);
    CHECK(biu_hash_map_first(map) == BIU_HASH_MAP_NPOS);
    CHECK(metaSize(map, BIU_HASH_MAP_META_SIZE_OFF) == 0);
    CHECK(metaSize(map, BIU_HASH_MAP_META_ENTRIES_OFF) == 0);
    CHECK(metaSize(map, BIU_HASH_MAP_META_TOMB_OFF) == 0);
    biu_tuple *keys = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_KEYS_FIELD);
    for (size_t i = 0; i < BIU_HASH_MAP_INIT_CAPACITY; i++)
        CHECK_FALSE(BIU_HASH_MAP_IS_TOMB(keys->value[i])); // 槽全非墓碑

    // 再插入正常、顺序重排（从 0 重新编号）
    CHECK(biu_hash_map_set(&f.ctx, map, (biu_ptr)b, (biu_ptr)b));
    CHECK(biu_hash_map_set(&f.ctx, map, (biu_ptr)a, (biu_ptr)a));
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 2);
    CHECK(order[0] == "B");
    CHECK(order[1] == "A");
}

// ---------------------------------------------------------------------------
// 14. Grow：插 1000 键 → 全部可取、遍历序 = 插入序、capacity 为 2 的幂且增长
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.Grow", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0x9e3779b9u,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    std::vector<biu_bytes *> keys;
    for (int i = 0; i < 1000; i++)
    {
        biu_bytes *k = mkBytes(f.state, "key-" + std::to_string(i));
        keys.push_back(k);
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)(uintptr_t)(i + 1)));
    }

    CHECK(biu_hash_map_size(map) == 1000);
    for (int i = 0; i < 1000; i++)
    {
        CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)keys[i]));
        CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)keys[i]) == (biu_ptr)(uintptr_t)(i + 1));
    }

    size_t capacity = metaSize(map, BIU_HASH_MAP_META_CAPACITY_OFF);
    CHECK(capacity >= 1024); // 已扩容
    CHECK((capacity & (capacity - 1)) == 0); // 2 的幂

    // 遍历序 = 插入序
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 1000);
    for (int i = 0; i < 1000; i++)
        CHECK(order[i] == "key-" + std::to_string(i));
}

// ---------------------------------------------------------------------------
// 15. TombstoneCompaction：插 100 删 90 → 压缩重建触发（entriesLen 100→11）、
//     剩余 + 新插入正确、顺序保持、墓碑压至极低（最后一次删除的边界墓碑不满足阈值）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.TombstoneCompaction", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 1,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    std::vector<biu_bytes *> keys;
    for (int i = 0; i < 100; i++)
    {
        biu_bytes *k = mkBytes(f.state, "k" + std::to_string(i));
        keys.push_back(k);
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)k));
    }

    // 删 90 个（tombstones 累积远超阈值 → 压缩重建触发）
    for (int i = 0; i < 90; i++)
        REQUIRE(biu_hash_map_remove(&f.ctx, map, (biu_ptr)keys[i]));

    CHECK(biu_hash_map_size(map) == 10);
    // 压缩确已触发：entriesLen 由 100 压至 11（<< 100，且远小于 capacity=256）
    size_t entriesLen = metaSize(map, BIU_HASH_MAP_META_ENTRIES_OFF);
    CHECK(entriesLen < 100);
    // 第 90 次删除自身产生的新墓碑不满足压缩阈值（tombstones*2 > entriesLen
    // 即 2 > 11 为假），属阈值压缩的正常边界；整体墓碑数已被压至极低（=1）
    size_t tombs = metaSize(map, BIU_HASH_MAP_META_TOMB_OFF);
    CHECK(tombs <= 1);
    // 物理一致性：entriesLen == size + tombstones（表内无洞、无游离墓碑）
    CHECK(entriesLen == metaSize(map, BIU_HASH_MAP_META_SIZE_OFF) + tombs);

    // 剩余 10 个可取、顺序保持
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 10);
    for (int i = 0; i < 10; i++)
        CHECK(order[i] == "k" + std::to_string(90 + i));
    for (int i = 90; i < 100; i++)
        CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)keys[i]));

    // 新插入正确
    biu_bytes *n = mkBytes(f.state, "new");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)n, (biu_ptr)n));
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)n));
    CHECK(biu_hash_map_size(map) == 11);
}

// ---------------------------------------------------------------------------
// 15b. RebuildBatchSkipsTombstones：删除构造含过时跳过数量的墓碑段 [0..3]
//      skip=[1,3,2,1] → 新插入触发压缩重建 → 重建按 TOMB_SKIP 批量跳越
//      （同 first/next 机理：i+=1 落点 k1 槽 S=3 再 i+=3，段整体跳过），
//      活条目保序压缩、计数一致
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.RebuildBatchSkipsTombstones", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *k[7];
    for (int i = 0; i < 6; i++)
    {
        k[i] = mkBytes(f.state, "k" + std::to_string(i));
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k[i], (biu_ptr)k[i]));
    }

    // 构造墓碑段 [0..3]，跳过数量 [1,3,2,1]（k0 槽 S=1 过时——删 k1 后实际
    // 段长为 4，但 k0 在 k1 变墓碑前写入 S=1）：
    //   删 k3（后继活 → S=1）→ 删 k2（后继墓碑 S=1 → S=2）→
    //   删 k0（后继活 → S=1，过时）→ 删 k1（后继墓碑 S=2 → S=3）
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[3]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[2]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[0]));
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)k[1]));
    CHECK(biu_hash_map_size(map) == 2); // 存活 k4,k5

    // 内部断言：段 [0..3] 全为墓碑、跳过数量 [1,3,2,1]
    biu_tuple *keys = (biu_tuple *)object_get_field(map, BIU_HASH_MAP_KEYS_FIELD);
    const size_t expectSkip[4] = {1, 3, 2, 1};
    for (int i = 0; i < 4; i++)
    {
        CHECK(BIU_HASH_MAP_IS_TOMB(keys->value[i]));
        CHECK(BIU_HASH_MAP_TOMB_SKIP(keys->value[i]) == expectSkip[i]);
    }
    // 遍历（批量跳越）已正确：跳过段后取 k4,k5（tombstones=4 < 8，未触发压缩）
    std::vector<std::string> expect = {"k4", "k5"};
    CHECK(iterate(map) == expect);

    // 第 7 次插入：entriesLen+1=7 > 8*3/4=6 → 触发重建；size+1=3 ≤ 6 → 压缩（newCap=8）
    k[6] = mkBytes(f.state, "k6");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k[6], (biu_ptr)k[6]));

    // 压缩重建按 TOMB_SKIP 批量跳越墓碑段 → 活条目 k4,k5 保序压缩 + k6 追加
    CHECK(biu_hash_map_size(map) == 3);
    CHECK(metaSize(map, BIU_HASH_MAP_META_ENTRIES_OFF) == 3);
    CHECK(metaSize(map, BIU_HASH_MAP_META_TOMB_OFF) == 0);
    CHECK(metaSize(map, BIU_HASH_MAP_META_CAPACITY_OFF) == 8); // 压缩未扩容
    std::vector<std::string> expectAfter = {"k4", "k5", "k6"};
    CHECK(iterate(map) == expectAfter);
    for (int i = 4; i <= 6; i++)
        CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k[i]));
    for (int i = 0; i < 4; i++)
        CHECK(!biu_hash_map_contains(&f.ctx, map, (biu_ptr)k[i]));
}

// ---------------------------------------------------------------------------
// 16. GCKeepsLiveEntries：map pin=true、key/value 未 pin → GCCollect×2 后
//     get/遍历仍正常（body 追踪保证存活）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.GCKeepsLiveEntries", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    std::vector<biu_bytes *> keys;
    std::vector<biu_bytes *> vals;
    for (int i = 0; i < 20; i++)
    {
        biu_bytes *k = mkBytes(f.state, "k" + std::to_string(i));
        biu_bytes *v = mkBytes(f.state, "v" + std::to_string(i));
        keys.push_back(k);
        vals.push_back(v);
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)v));
    }

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    CHECK(biu_hash_map_size(map) == 20);
    for (int i = 0; i < 20; i++)
        CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)keys[i]) == (biu_ptr)vals[i]);

    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 20);
    for (int i = 0; i < 20; i++)
        CHECK(order[i] == "k" + std::to_string(i));
}

// ---------------------------------------------------------------------------
// 17. GCCollectsRemovedItems：仅表引用的未 pin 键删除 → GCCollect×2 →
//     heap->used 回落（墓碑槽 tag=2 不被追踪、不崩溃；断引用生效）——关键 GC 用例
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.GCCollectsRemovedItems", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    std::vector<biu_bytes *> keys;
    std::vector<biu_bytes *> vals;
    for (int i = 0; i < 5; i++)
    {
        biu_bytes *k = mkBytes(f.state, "k" + std::to_string(i));
        biu_bytes *v = mkBytes(f.state, "v" + std::to_string(i));
        keys.push_back(k);
        vals.push_back(v);
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)v));
    }
    size_t afterInsert = f.state->heap->used;

    // 删除全部 5 个（tombstones=5 < 8，不触发压缩；表内留有墓碑槽 tag=2）
    for (int i = 0; i < 5; i++)
        REQUIRE(biu_hash_map_remove(&f.ctx, map, (biu_ptr)keys[i]));
    CHECK(metaSize(map, BIU_HASH_MAP_META_TOMB_OFF) == 5);

    // 墓碑槽位在 GC 标记中被 tag=2 排除（gc_mark_step TUPLE 分支步骤②）、
    // 键/值引用已断 → 被删对象回收，heap->used 回落
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(f.state->heap->used < afterInsert);

    // map + 存储（pin 经 body 追踪）仍存活
    CHECK(biu_hash_map_size(map) == 0);
    CHECK(f.state->heap->used > 0);
}

// ---------------------------------------------------------------------------
// 18. DropReclaimsAll：map pin=false 插入后断 C 引用 → GCCollect×2 →
//     heap->used == 基线（map + 存储 + 内容整体回收）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.DropReclaimsAll", "[hash_map]")
{
    HashMapTestFixture f;

    size_t baseline = f.state->heap->used;
    CHECK(baseline > 0);

    {
        biu_object *map = biu_hash_map_create(&f.ctx, false, 0,
                                              biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
        REQUIRE(map != nullptr);
        for (int i = 0; i < 10; i++)
        {
            biu_bytes *k = mkBytes(f.state, "k" + std::to_string(i));
            biu_bytes *v = mkBytes(f.state, "v" + std::to_string(i));
            REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)v));
        }
        CHECK(f.state->heap->used > baseline);
        // map 出作用域：无 pin、无其他引用 → 不可达
    }

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(f.state->heap->used == baseline);
}

// ---------------------------------------------------------------------------
// 19. CollisionStress：多键自然冲突 → 查找/遍历全对
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.CollisionStress", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0xdeadbeefu,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    std::vector<biu_bytes *> keys;
    for (int i = 0; i < 64; i++)
    {
        // 短键（1-2 字节）+ 固定高熵种子 → 桶内自然冲突
        biu_bytes *k = mkBytes(f.state, std::string(1, (char)('a' + (i % 26))) +
                                             std::string(1, (char)('0' + (i / 26))));
        keys.push_back(k);
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)(uintptr_t)i));
    }

    CHECK(biu_hash_map_size(map) == 64);
    for (int i = 0; i < 64; i++)
    {
        CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)keys[i]));
        CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)keys[i]) == (biu_ptr)(uintptr_t)i);
    }
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 64);
    for (int i = 0; i < 64; i++)
    {
        CHECK(order[i] == std::string(1, (char)('a' + (i % 26))) +
                             std::string(1, (char)('0' + (i / 26))));
    }
}

// ---------------------------------------------------------------------------
// 20. IterationStableAcrossGC：GCCollect 后遍历顺序不变
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.IterationStableAcrossGC", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 2,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    biu_bytes *a = mkBytes(f.state, "A");
    biu_bytes *b = mkBytes(f.state, "B");
    biu_bytes *c = mkBytes(f.state, "C");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)a, (biu_ptr)a));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)b, (biu_ptr)b));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)c, (biu_ptr)c));

    std::vector<std::string> before = iterate(map);
    REQUIRE(before.size() == 3);

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    std::vector<std::string> after = iterate(map);
    REQUIRE(after.size() == 3);
    CHECK(after == before);
    CHECK(after[0] == "A");
    CHECK(after[1] == "B");
    CHECK(after[2] == "C");
}

// ---------------------------------------------------------------------------
// 21. InvalidInput：NULL map / NULL ctx / 无 callerFrame 的 ctx / 错误 extendType 的 map /
//     create 传 NULL ctx / 传 NULL 函数对象 / 超大 size key（bytes 助手返回 0）→ 返回 false 或 NULL
//     （NULL key 已由用例 5/6 覆盖其合法性；key 格式无关后不再有「非 bytes key 拒绝」语义）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.InvalidInput", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0,
                                          biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    // NULL map
    CHECK_FALSE(biu_hash_map_set(&f.ctx, nullptr, nullptr, nullptr));
    CHECK(biu_hash_map_get(&f.ctx, nullptr, nullptr) == nullptr);
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, nullptr, nullptr));
    CHECK_FALSE(biu_hash_map_remove(&f.ctx, nullptr, nullptr));
    CHECK(biu_hash_map_size(nullptr) == 0);
    CHECK(biu_hash_map_first(nullptr) == BIU_HASH_MAP_NPOS);

    // NULL ctx / 无 callerFrame 的 ctx → false / NULL（内部 hash/判等调用需帧挂载）
    CHECK_FALSE(biu_hash_map_set(nullptr, map, nullptr, nullptr));
    CHECK(biu_hash_map_get(nullptr, map, nullptr) == nullptr);
    CHECK_FALSE(biu_hash_map_contains(nullptr, map, nullptr));
    CHECK_FALSE(biu_hash_map_remove(nullptr, map, nullptr));
    runtime_ctx noFrame{};
    noFrame.state = f.state;
    noFrame.callerFrame = nullptr;
    CHECK_FALSE(biu_hash_map_set(&noFrame, map, nullptr, nullptr));
    CHECK(biu_hash_map_get(&noFrame, map, nullptr) == nullptr);
    CHECK_FALSE(biu_hash_map_contains(&noFrame, map, nullptr));
    CHECK_FALSE(biu_hash_map_remove(&noFrame, map, nullptr));

    // 错误 extendType 的 map（普通 biu_object）→ false / NULL
    biu_object *fake = createGCObject(f.state, false, nullptr, nullptr, 6);
    REQUIRE(fake != nullptr);
    CHECK(fake->extendType != BIU_HASH_MAP_EXTEND_TYPE);
    CHECK_FALSE(biu_hash_map_set(&f.ctx, fake, (biu_ptr)mkBytes(f.state, "k"), nullptr));
    CHECK(biu_hash_map_get(&f.ctx, fake, nullptr) == nullptr);
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, fake, nullptr));
    CHECK_FALSE(biu_hash_map_remove(&f.ctx, fake, nullptr));
    CHECK(biu_hash_map_size(fake) == 0);
    CHECK(biu_hash_map_first(fake) == BIU_HASH_MAP_NPOS);

    // create 拒绝 NULL hashFn / eqFn
    CHECK(biu_hash_map_create(&f.ctx, true, 0, nullptr, biu_hash_map_eq_bytes) == nullptr);
    CHECK(biu_hash_map_create(&f.ctx, true, 0, biu_hash_map_hash_bytes, nullptr) == nullptr);

    // create 的 ctx 契约：ctx == NULL → NULL（create 不调用 BIU_FN，仅经 ctx->state 分配）
    CHECK(biu_hash_map_create(nullptr, true, 0, biu_hash_map_hash_bytes, biu_hash_map_eq_bytes) == nullptr);

    // 超大 size key：bytes 哈希助手返回 0（murmur 长度参数为 int 的上限检查）
    biu_bytes *big = mkBytes(f.state, "big!");
    size_t saved = big->size;
    big->size = (size_t)std::numeric_limits<int>::max() + 1;
    biu_tuple *bigArgs = createGCTuple(f.state, false, 1);
    bigArgs->value[0] = (biu_ptr)big;
    CHECK(biu_hash_map_hash_bytes(&f.ctx, (biu_ptr)map, (biu_ptr)bigArgs) == nullptr); // 低 32 位 = 0
    big->size = saved; // 恢复真实 size，保证 GC 释放大小正确

    // 合法表不受上述失败调用影响
    CHECK(biu_hash_map_size(map) == 0);
    CHECK(biu_hash_map_set(&f.ctx, map, (biu_ptr)mkBytes(f.state, "ok"), nullptr));
    CHECK(biu_hash_map_size(map) == 1);
}

// ---------------------------------------------------------------------------
// 22. HashFnContract：自写 hash 函数 → callee == map、args == (key,) 1 槽、
//     返回低 32 位被用作桶位
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.HashFnContract", "[hash_map]")
{
    HashMapTestFixture f;
    g_rec = FnRecord{};

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0x1234u, ptrLowHash, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);
    biu_bytes *k1 = mkBytes(f.state, "k1");
    biu_bytes *v1 = mkBytes(f.state, "v1");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k1, (biu_ptr)v1));

    // hash 调用约定：callee = 被操作 map、args = (key,) 1 槽
    CHECK(g_rec.hashCalls == 1);
    CHECK(g_rec.hashCallee == (biu_ptr)map);
    REQUIRE(g_rec.hashArgs != nullptr);
    CHECK(((biu_tuple *)g_rec.hashArgs)->size == 1);
    CHECK(((biu_tuple *)g_rec.hashArgs)->value[0] == (biu_ptr)k1);

    // 返回低 32 位被用作桶位：h = (uintptr_t)k1 >> 4，桶 = h & (capacity-1) → 物理下标 0
    uint32_t h = (uint32_t)((uintptr_t)k1 >> 4);
    size_t b = h & (BIU_HASH_MAP_INIT_CAPACITY - 1);
    biu_bytes *index = (biu_bytes *)object_get_field(map, BIU_HASH_MAP_INDEX_FIELD);
    uint32_t slot;
    std::memcpy(&slot, index->value + b * sizeof(uint32_t), sizeof(slot));
    CHECK(slot == 0); // 唯一条目落在物理下标 0

    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k1));
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)k1) == (biu_ptr)v1);
    CHECK(biu_hash_map_size(map) == 1);
}

// ---------------------------------------------------------------------------
// 23. EqFnContract：自写恒等判等函数（常数哈希强制同桶）→ callee == map、
//     args == (存储键, 搜索键)、非 NULL = 相等、命中路径被调用
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.EqFnContract", "[hash_map]")
{
    HashMapTestFixture f;
    g_rec = FnRecord{};

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0, constHash, identityEq);
    REQUIRE(map != nullptr);
    biu_bytes *k1 = mkBytes(f.state, "k1");
    biu_bytes *k2 = mkBytes(f.state, "k2");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k1, (biu_ptr)(uintptr_t)1));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k2, (biu_ptr)(uintptr_t)2));
    // 第二次插入的探测已调用一次 eq（k1 vs k2，不等）
    CHECK(g_rec.eqCalls == 1);
    CHECK(g_rec.eqArg0 == (biu_ptr)k1);
    CHECK(g_rec.eqArg1 == (biu_ptr)k2);
    CHECK_FALSE(g_rec.eqResult);

    // contains(k1)：同桶 → 探测候选 k1 → eq(k1, k1) → 非 NULL = 相等 → 命中
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k1));
    CHECK(g_rec.eqCalls == 2);
    CHECK(g_rec.eqCallee == (biu_ptr)map); // callee = map
    CHECK(g_rec.eqArg0 == (biu_ptr)k1);    // args = (存储键, 搜索键)
    CHECK(g_rec.eqArg1 == (biu_ptr)k1);
    CHECK(g_rec.eqResult);

    // contains(k2)：候选 k1 不等 → 候选 k2 相等 → 命中
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k2));
    CHECK(g_rec.eqCalls == 4);
    CHECK(g_rec.eqArg0 == (biu_ptr)k2);
    CHECK(g_rec.eqArg1 == (biu_ptr)k2);
    CHECK(g_rec.eqResult);

    // 不存在的键：整条探测链均不等 → false；末次 eq 为 (k2, k3) 不等
    biu_bytes *k3 = mkBytes(f.state, "k3");
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, (biu_ptr)k3));
    CHECK(g_rec.eqCalls == 6);
    CHECK(g_rec.eqArg0 == (biu_ptr)k2);
    CHECK(g_rec.eqArg1 == (biu_ptr)k3);
    CHECK_FALSE(g_rec.eqResult);
}

// ---------------------------------------------------------------------------
// 24. FormatAgnosticKeys：key 为任意 GC 对象（biu_tuple）+ 指针低位哈希 + 恒等判等
//     → insert/get/contains/remove 全链路（证明格式无关）
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.FormatAgnosticKeys", "[hash_map]")
{
    HashMapTestFixture f;
    g_rec = FnRecord{};

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0, ptrLowHash, identityEq);
    REQUIRE(map != nullptr);

    biu_tuple *tk1 = createGCTuple(f.state, false, 2);
    biu_tuple *tk2 = createGCTuple(f.state, false, 2);
    tk1->value[0] = (biu_ptr)mkBytes(f.state, "tuple-key-1");
    tk1->value[1] = nullptr;
    tk2->value[0] = (biu_ptr)mkBytes(f.state, "tuple-key-2");
    tk2->value[1] = nullptr;

    biu_bytes *v1 = mkBytes(f.state, "v1");
    biu_bytes *v2 = mkBytes(f.state, "v2");
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)tk1, (biu_ptr)v1));
    REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)tk2, (biu_ptr)v2));
    CHECK(biu_hash_map_size(map) == 2);

    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)tk1));
    CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)tk2) == (biu_ptr)v2);

    // 遍历：key_at 返回原始 tuple 对象（格式无关）
    size_t i = biu_hash_map_first(map);
    REQUIRE(i != BIU_HASH_MAP_NPOS);
    CHECK(biu_hash_map_key_at(map, i) == (biu_ptr)tk1);
    CHECK(biu_hash_map_value_at(map, i) == (biu_ptr)v1);
    i = biu_hash_map_next(map, i);
    REQUIRE(i != BIU_HASH_MAP_NPOS);
    CHECK(biu_hash_map_key_at(map, i) == (biu_ptr)tk2);
    CHECK(biu_hash_map_next(map, i) == BIU_HASH_MAP_NPOS);

    // 删除：恒等判等按对象身份区分
    CHECK(biu_hash_map_remove(&f.ctx, map, (biu_ptr)tk1));
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, (biu_ptr)tk1));
    CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)tk2));
    CHECK(biu_hash_map_size(map) == 1);
}

// ---------------------------------------------------------------------------
// 25. ConstantHashCollision：hash 恒返回常量 → 全 key 同桶 → 线性探测满负载
//     → insert/contains/get/遍历序全对（eq 判别压力）+ 删除后链上查找仍正确
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.ConstantHashCollision", "[hash_map]")
{
    HashMapTestFixture f;

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0, constHash, biu_hash_map_eq_bytes);
    REQUIRE(map != nullptr);

    std::vector<biu_bytes *> keys;
    for (int i = 0; i < 64; i++)
    {
        biu_bytes *k = mkBytes(f.state, "ck" + std::to_string(i));
        keys.push_back(k);
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)(uintptr_t)(i + 1)));
    }
    CHECK(biu_hash_map_size(map) == 64);
    CHECK(metaSize(map, BIU_HASH_MAP_META_CAPACITY_OFF) >= 128); // 同桶链下的扩容已触发

    for (int i = 0; i < 64; i++)
    {
        CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)keys[i]));
        CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)keys[i]) == (biu_ptr)(uintptr_t)(i + 1));
    }

    // 遍历仍按插入顺序（满负载同桶下 eq 判别正确）
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 64);
    for (int i = 0; i < 64; i++)
        CHECK(order[i] == "ck" + std::to_string(i));

    // 删除前 16 个（同桶链上的墓碑 + DELETED 桶）：剩余可取、被删不可取
    for (int i = 0; i < 16; i++)
        REQUIRE(biu_hash_map_remove(&f.ctx, map, (biu_ptr)keys[i]));
    CHECK(biu_hash_map_size(map) == 48);
    for (int i = 16; i < 64; i++)
        CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)keys[i]));
    for (int i = 0; i < 16; i++)
        CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, (biu_ptr)keys[i]));
}

// ---------------------------------------------------------------------------
// 26. HashEqSurviveGC：hash/eq 函数内 GCCollect×2 → 搜索键仅经 callerFrame 挂载存活
//     （函数内 GC 后内容完整校验 + 查找/遍历正确）；body 中函数对象经 GC 后仍可用
// ---------------------------------------------------------------------------
TEST_CASE("HashMap.HashEqSurviveGC", "[hash_map]")
{
    HashMapTestFixture f;
    g_rec = FnRecord{};

    biu_object *map = biu_hash_map_create(&f.ctx, true, 0, gcHash, gcEq);
    REQUIRE(map != nullptr);

    // 边建边插（每次插入时 hash/eq 内各 GC×2；key 在插入完成前仅经挂载 args 存活；
    // value 尚未写入 map、经测试夹具帧空闲槽 value[3] 保活——真实调用方的局部量由
    // 其自身帧持有，语义一致；values 槽位被 GC 追踪，值必须为 GC 对象或 NULL）
    std::vector<biu_bytes *> keys;
    std::vector<biu_bytes *> vals;
    for (int i = 0; i < 5; i++)
    {
        biu_bytes *k = mkBytes(f.state, "k" + std::to_string(i));
        biu_bytes *v = mkBytes(f.state, "v" + std::to_string(i));
        keys.push_back(k);
        vals.push_back(v);
        f.frame->value[3] = (biu_ptr)v; // 插入期间 GC 保护值对象（挂载槽 value[2] 另有用途）
        REQUIRE(biu_hash_map_set(&f.ctx, map, (biu_ptr)k, (biu_ptr)v));
        f.frame->value[3] = nullptr;
    }
    CHECK(biu_hash_map_size(map) == 5);
    CHECK(g_rec.intact); // 插入全程 mount 保护生效（无一次 key 被回收）

    // 显式 GC：存储的键经 map body 存活；hashFn/eqFn（biu_native）经 body 存活
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    // 查找（每次查找 hash/eq 内各 GC×2）：搜索键与存储键同对象 → 经 map 与挂载双保险存活
    for (int i = 0; i < 5; i++)
    {
        CHECK(biu_hash_map_contains(&f.ctx, map, (biu_ptr)keys[i]));
        CHECK(biu_hash_map_get(&f.ctx, map, (biu_ptr)keys[i]) == (biu_ptr)vals[i]);
    }
    CHECK(g_rec.intact);

    // 不存在的键：GC 期间该键仅靠挂载存活 → 判别为不存在（intact 仍须为真）
    CHECK_FALSE(biu_hash_map_contains(&f.ctx, map, (biu_ptr)mkBytes(f.state, "absent")));
    CHECK(g_rec.intact);

    // 遍历正确（内容读取经 key_at）
    std::vector<std::string> order = iterate(map);
    REQUIRE(order.size() == 5);
    for (int i = 0; i < 5; i++)
        CHECK(order[i] == "k" + std::to_string(i));

    // body 中函数对象经多轮 GC 后仍可用
    biu_native *hashNative = (biu_native *)object_get_field(map, BIU_HASH_MAP_HASHFN_FIELD);
    biu_native *eqNative = (biu_native *)object_get_field(map, BIU_HASH_MAP_EQFN_FIELD);
    CHECK(hashNative->head.type == GC_TYPE_NATIVE);
    CHECK(hashNative->value == (uintptr_t)gcHash);
    CHECK(eqNative->head.type == GC_TYPE_NATIVE);
    CHECK(eqNative->value == (uintptr_t)gcEq);
}
