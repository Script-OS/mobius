// 单元测试：模块实例缓存（src/biu_rt/module_cache.h + module_cache.c）
//
// 测试基准（oracle）：docs/runtime/call.md §3.1
//   - runtime_ctx.moduleCache = biu_hash_map（pin=true），按模块名段（'.' 分隔）分层：
//     每层 key = biu_bytes 段名、路径拼接 = 完整模块名；每条目值 = size-2 biu_tuple：
//       value[0] = 该路径前缀的 module 实例（纯路径容器未导入 → NULL）
//       value[1] = 子模块 hash 表（叶子 = 空表；全部条目形状统一）
//   - biu_module_cache_put(ctx, module)：名取自 module body[0]（BIU_MODULE_NAME_FIELD）；
//     同名重 put → value[0] 更新为最新实例、value[1] 子表保留；
//   - biu_module_cache_get(ctx, name)：逐段寻径返回叶条目 value[0]；容器/未命中/降级 → NULL；
//   - ctx 契约同 hash_map：put/get 要求 ctx->callerFrame 非 NULL；降级（未 init / state NULL /
//     OOM → moduleCache NULL）→ put false、get NULL；
//   - GC：根表 pin=true 保活整树（子表与 module 实例无需各自 pin），GCCollect×2 后仍命中；
//   - pin 纪律：helpers 内新建对象一律 pin=true 创建、用毕立即 unpin——静止态全树仅根表
//     unpin==false（无 pin 泄漏、无 unpin 瞬态残留），正确性不依赖 GC 收集时机。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../src/biu_rt/module_cache.h"
#include "../src/biu_rt/hash_map.h"
#include "../src/biu_rt/layout.h"
#include "../src/biu_rt/ops.h"

namespace
{
    // RAII 夹具：独立 GCState + pin 固定底部帧 + runtime_ctx（镜像 hash_map_test 的
    // HashMapTestFixture；biu_runtime_ctx_init 顺带分配 moduleCache，本文件即消费方）
    struct ModuleCacheTestFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;

        ModuleCacheTestFixture() : state(createGCState())
        {
            frame = biu_frame_create(state, true, 8);
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = frame;
        }

        ~ModuleCacheTestFixture()
        {
            releaseGCState(state);
        }
    };

    // 创建未 pin 的 biu_bytes（段名 / 查询键均用此工具）
    static biu_bytes *mkBytes(GCState *state, const std::string &s)
    {
        biu_bytes *b = createGCBytes(state, false, s.size());
        if (!s.empty())
            std::memcpy(b->value, s.data(), s.size());
        return b;
    }

    // 合成 module 对象（未 pin——GC 存活须经 moduleCache 根表可达链，见 GCSurvival）：
    // biu_object、extendType = BIU_MODULE_EXTEND_TYPE、body 2 槽、body[0] = 名
    static biu_object *makeModule(GCState *state, const std::string &name)
    {
        biu_object *mod = createGCObject(state, /*pin=*/false, nullptr, nullptr, 2);
        mod->extendType = BIU_MODULE_EXTEND_TYPE;
        biu_bytes *nameBytes = mkBytes(state, name);
        object_set_field(mod, BIU_MODULE_NAME_FIELD, nameBytes, FIELD_TAG_COMMON);
        return mod;
    }

    // 保序遍历收集某层 map 的全部 key（键为 biu_bytes 段名；自 hash_map_test 复制）
    static std::vector<std::string> iterate(biu_object *map)
    {
        std::vector<std::string> out;
        for (size_t i = biu_hash_map_first(map); i != BIU_HASH_MAP_NPOS;
             i = biu_hash_map_next(map, i))
        {
            biu_ptr k = biu_hash_map_key_at(map, i);
            const biu_bytes *kb = (const biu_bytes *)k;
            out.push_back(std::string((const char *)kb->value, kb->size));
        }
        return out;
    }

    // 白盒：某层 map 中按 key 取条目（size-2 biu_tuple；未命中返回 nullptr）
    static biu_tuple *entryAt(runtime_ctx *ctx, biu_object *map, const std::string &key)
    {
        biu_ptr v = biu_hash_map_get(ctx, map, (biu_ptr)mkBytes(ctx->state, key));
        if (v == nullptr || v->type != GC_TYPE_TUPLE)
            return nullptr;
        return (biu_tuple *)v;
    }

    // 高层 helper：put（内部构造 module）/ get（内部构造名字 bytes）
    static bool cachePut(runtime_ctx *ctx, GCState *state, const std::string &name)
    {
        return biu_module_cache_put(ctx, makeModule(state, name));
    }

    static biu_object *cacheGet(runtime_ctx *ctx, GCState *state, const std::string &name)
    {
        return biu_module_cache_get(ctx, mkBytes(state, name));
    }

    // biu_import 包根/子 module 初始化 mock：记录顺序与次数，验证缓存命中不重跑 init。
    static int g_importRootInitCalls = 0;
    static int g_importSubInitCalls = 0;
    static std::vector<std::string> g_importInitOrder;
    static biu_ptr mockImportRootInit(runtime_ctx *, biu_ptr callee, biu_ptr)
    {
        ++g_importRootInitCalls;
        g_importInitOrder.push_back("root");
        return callee;
    }
    static biu_ptr mockImportSubInit(runtime_ctx *, biu_ptr callee, biu_ptr)
    {
        ++g_importSubInitCalls;
        g_importInitOrder.push_back("sub");
        return callee;
    }

    // 白盒：递归断言静止态 pin 纪律——仅根表（moduleCache，isRoot=true）unpin==false；
    // 树内其余对象（条目 tuple / 段名 key / 子表 / 已存 module 实例）一律 unpin==true
    //（helpers 新建即 pin、用毕即 unpin → 无 pin 泄漏；module 实例由测试以 unpin 创建、
    //  经根表可达链保活）。树为 trie 无环：仅沿 map → 条目 → 子表下行，不深入 module 内部。
    static void checkTreeUnpinned(biu_object *map, bool isRoot)
    {
        CHECK(((biu_ptr)map)->gcInfo.unpin == !isRoot);
        for (size_t i = biu_hash_map_first(map); i != BIU_HASH_MAP_NPOS;
             i = biu_hash_map_next(map, i))
        {
            biu_ptr key = biu_hash_map_key_at(map, i);
            REQUIRE(key != nullptr);
            CHECK(key->type == GC_TYPE_BYTES);
            CHECK(((biu_ptr)key)->gcInfo.unpin == true); // 段名键：存于表中、非 pin

            biu_tuple *entry = (biu_tuple *)biu_hash_map_value_at(map, i);
            REQUIRE(entry != nullptr);
            CHECK(entry->head.type == GC_TYPE_TUPLE);
            CHECK(((biu_ptr)entry)->gcInfo.unpin == true); // 条目 tuple：非 pin
            REQUIRE(entry->size == 2);
            if (entry->value[0] != nullptr)
            {
                CHECK(entry->value[0]->type == GC_TYPE_OBJECT);
                CHECK(((biu_ptr)entry->value[0])->gcInfo.unpin == true); // module 实例非 pin
            }
            biu_object *child = (biu_object *)entry->value[1];
            REQUIRE(child != nullptr);
            CHECK(child->head.type == GC_TYPE_OBJECT);
            CHECK(child->extendType == BIU_HASH_MAP_EXTEND_TYPE);
            CHECK(((biu_ptr)child)->gcInfo.unpin == true); // 子表：非 pin
            checkTreeUnpinned(child, false);
        }
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. InitAllocatesRootMap：init 立即分配 pin 根表（空）；init(state=NULL) → moduleCache NULL
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.InitAllocatesRootMap", "[module_cache]")
{
    ModuleCacheTestFixture f;

    REQUIRE(f.ctx.moduleCache != nullptr);
    CHECK(f.ctx.moduleCache->head.type == GC_TYPE_OBJECT);
    CHECK(f.ctx.moduleCache->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(biu_hash_map_size(f.ctx.moduleCache) == 0);
    CHECK(biu_hash_map_first(f.ctx.moduleCache) == BIU_HASH_MAP_NPOS);

    // init(state=NULL)：moduleCache 保持 NULL（降级形态，与 vtableCache 一致）
    runtime_ctx nullState;
    biu_runtime_ctx_init(&nullState, nullptr);
    CHECK(nullState.moduleCache == nullptr);
    CHECK(nullState.vtableCache == nullptr);
    CHECK(nullState.callerFrame == nullptr);
}

// ---------------------------------------------------------------------------
// 2. PutGetSingleSegment：单段名 put/get 恒等；未导入名 → NULL
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.PutGetSingleSegment", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *m = makeModule(f.state, "foo");
    REQUIRE(biu_module_cache_put(&f.ctx, m));
    CHECK(biu_module_cache_get(&f.ctx, mkBytes(f.state, "foo")) == m);
    CHECK(cacheGet(&f.ctx, f.state, "bar") == nullptr); // 未导入
    CHECK(biu_hash_map_size(f.ctx.moduleCache) == 1);
}

// ---------------------------------------------------------------------------
// 3. PutGetMultiSegment：pkg.sub.mod 逐段建链；容器名 get = NULL；前缀歧义不命中
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.PutGetMultiSegment", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *m = makeModule(f.state, "pkg.sub.mod");
    REQUIRE(biu_module_cache_put(&f.ctx, m));

    CHECK(biu_module_cache_get(&f.ctx, mkBytes(f.state, "pkg.sub.mod")) == m);
    CHECK(cacheGet(&f.ctx, f.state, "pkg") == nullptr);       // 纯路径容器：value[0] = NULL
    CHECK(cacheGet(&f.ctx, f.state, "pkg.sub") == nullptr);   // 纯路径容器
    CHECK(cacheGet(&f.ctx, f.state, "pkg.sub.mod.extra") == nullptr); // 深一层 → 路径中断
    CHECK(cacheGet(&f.ctx, f.state, "pkg.sub.modx") == nullptr);      // 同层前缀歧义 → 段键未命中
    CHECK(cacheGet(&f.ctx, f.state, "other") == nullptr);
    CHECK(biu_hash_map_size(f.ctx.moduleCache) == 1); // 仅根一层一个键
}

// ---------------------------------------------------------------------------
// 3b. PackageIsolation：缓存树首层 = package 名（规范模块全名的首段，
//     docs/module.md §5.4）→ 跨包同名 module 落在不同子树，互不共享/互不可见
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.PackageIsolation", "[module_cache]")
{
    ModuleCacheTestFixture f;

    // 两个 package 下各有一个同名叶段 module（规范名 pkgA.mod / pkgB.mod）
    biu_object *modA = makeModule(f.state, "pkgA.mod");
    biu_object *modB = makeModule(f.state, "pkgB.mod");
    REQUIRE(biu_module_cache_put(&f.ctx, modA));
    REQUIRE(biu_module_cache_put(&f.ctx, modB));

    // 根层两个 package 键（互不覆盖），各自子树独立
    REQUIRE(biu_hash_map_size(f.ctx.moduleCache) == 2);
    CHECK(iterate(f.ctx.moduleCache) == std::vector<std::string>{"pkgA", "pkgB"});
    CHECK(cacheGet(&f.ctx, f.state, "pkgA.mod") == modA);
    CHECK(cacheGet(&f.ctx, f.state, "pkgB.mod") == modB);
    CHECK(cacheGet(&f.ctx, f.state, "pkgA.mod") != cacheGet(&f.ctx, f.state, "pkgB.mod"));
    // 叶段本身不是根层键（无「裸 mod」条目 → 不会跨包串味）
    CHECK(cacheGet(&f.ctx, f.state, "mod") == nullptr);

    // 包根容器：各 package 的首层条目 value[0] = NULL（纯路径容器）
    CHECK(cacheGet(&f.ctx, f.state, "pkgA") == nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkgB") == nullptr);

    // 同一 package 下再挂一个同名叶段以外的 module：只落在该 package 子树
    biu_object *other = makeModule(f.state, "pkgA.other");
    REQUIRE(biu_module_cache_put(&f.ctx, other));
    CHECK(cacheGet(&f.ctx, f.state, "pkgA.other") == other);
    CHECK(cacheGet(&f.ctx, f.state, "pkgB.other") == nullptr);
    CHECK(biu_hash_map_size(f.ctx.moduleCache) == 2); // 根层键数不变

    // GC×2：两条路径均经根表保活
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkgA.mod") == modA);
    CHECK(cacheGet(&f.ctx, f.state, "pkgB.mod") == modB);
}

// ---------------------------------------------------------------------------
// 4. ContainerModuleOrders（先深后容器）：put pkg.a.b 产生中间容器条目（value[0]=NULL），
//    随后 put module pkg.a → value[0] 补上、子表（b）保留
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.ContainerModuleOrders", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *ab = makeModule(f.state, "pkg.a.b");
    REQUIRE(biu_module_cache_put(&f.ctx, ab));
    CHECK(cacheGet(&f.ctx, f.state, "pkg") == nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a") == nullptr); // 纯路径容器（此时未导入）
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.b") == ab);

    biu_object *a = makeModule(f.state, "pkg.a");
    REQUIRE(biu_module_cache_put(&f.ctx, a));
    CHECK(cacheGet(&f.ctx, f.state, "pkg") == nullptr); // pkg 仍未导入
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a") == a);     // value[0] 补上
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.b") == ab);  // 既有子表条目保留
}

// ---------------------------------------------------------------------------
// 4b. ContainerModuleReverseOrder（先容器后深）：先 put pkg.a 再 put pkg.a.b，
//     子表由 put 顺带预建、深条目随后挂入
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.ContainerModuleReverseOrder", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *a = makeModule(f.state, "pkg.a");
    REQUIRE(biu_module_cache_put(&f.ctx, a));
    CHECK(cacheGet(&f.ctx, f.state, "pkg") == nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a") == a);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.b") == nullptr); // 尚未导入

    biu_object *ab = makeModule(f.state, "pkg.a.b");
    REQUIRE(biu_module_cache_put(&f.ctx, ab));
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a") == a);    // 容器实例不受影响
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.b") == ab);
}

// ---------------------------------------------------------------------------
// 5. SharedPrefixTree：pkg.a / pkg.a.b / pkg.a.c / pkg.x → 前缀共享同一中间表；
//    白盒断言各层 key、条目 value[0]、叶子 value[1] = 空表
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.SharedPrefixTree", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *ma = makeModule(f.state, "pkg.a");
    biu_object *mab = makeModule(f.state, "pkg.a.b");
    biu_object *mac = makeModule(f.state, "pkg.a.c");
    biu_object *mx = makeModule(f.state, "pkg.x");
    REQUIRE(biu_module_cache_put(&f.ctx, ma));
    REQUIRE(biu_module_cache_put(&f.ctx, mab));
    REQUIRE(biu_module_cache_put(&f.ctx, mac));
    REQUIRE(biu_module_cache_put(&f.ctx, mx));

    // 根表：单键 "pkg"
    REQUIRE(biu_hash_map_size(f.ctx.moduleCache) == 1);
    CHECK(iterate(f.ctx.moduleCache) == std::vector<std::string>{"pkg"});

    // 根条目：size-2 tuple、value[0] = NULL（pkg 未导入）、value[1] = pkg 子表
    biu_tuple *pkgEntry = entryAt(&f.ctx, f.ctx.moduleCache, "pkg");
    REQUIRE(pkgEntry != nullptr);
    CHECK(pkgEntry->size == 2);
    CHECK(pkgEntry->value[0] == nullptr);
    biu_object *pkgMap = (biu_object *)pkgEntry->value[1];
    REQUIRE(pkgMap != nullptr);
    CHECK(pkgMap->head.type == GC_TYPE_OBJECT);
    CHECK(pkgMap->extendType == BIU_HASH_MAP_EXTEND_TYPE);

    // pkg 子表：键 "a"、"x"（插入序）
    CHECK(biu_hash_map_size(pkgMap) == 2);
    CHECK(iterate(pkgMap) == std::vector<std::string>{"a", "x"});

    // a 条目：value[0] = module pkg.a（容器已导入）；a 子表键 "b"、"c"
    biu_tuple *aEntry = entryAt(&f.ctx, pkgMap, "a");
    REQUIRE(aEntry != nullptr);
    CHECK(aEntry->size == 2);
    CHECK(aEntry->value[0] == (biu_ptr)ma);
    biu_object *aMap = (biu_object *)aEntry->value[1];
    REQUIRE(aMap != nullptr);
    CHECK(aMap->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(biu_hash_map_size(aMap) == 2);
    CHECK(iterate(aMap) == std::vector<std::string>{"b", "c"});

    // 深条目与叶子：b / c 条目 value[0] = 实例、value[1] = 空表
    biu_tuple *bEntry = entryAt(&f.ctx, aMap, "b");
    REQUIRE(bEntry != nullptr);
    CHECK(bEntry->value[0] == (biu_ptr)mab);
    CHECK(biu_hash_map_size((biu_object *)bEntry->value[1]) == 0);
    biu_tuple *cEntry = entryAt(&f.ctx, aMap, "c");
    REQUIRE(cEntry != nullptr);
    CHECK(cEntry->value[0] == (biu_ptr)mac);
    CHECK(biu_hash_map_size((biu_object *)cEntry->value[1]) == 0);

    // x 条目：value[0] = module pkg.x、value[1] = 空表（叶子）
    biu_tuple *xEntry = entryAt(&f.ctx, pkgMap, "x");
    REQUIRE(xEntry != nullptr);
    CHECK(xEntry->value[0] == (biu_ptr)mx);
    CHECK(biu_hash_map_size((biu_object *)xEntry->value[1]) == 0);

    // 高层 get 一致性
    CHECK(cacheGet(&f.ctx, f.state, "pkg") == nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a") == ma);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.b") == mab);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.c") == mac);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.x") == mx);
}

// ---------------------------------------------------------------------------
// 6. RePutUpdatesInstanceKeepsChildren：同名重 put 不同实例 → value[0] 更新为最新、
//    子表条目保留（不整体替换条目）
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.RePutUpdatesInstanceKeepsChildren", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *m1 = makeModule(f.state, "pkg.m");
    REQUIRE(biu_module_cache_put(&f.ctx, m1));
    biu_object *kid = makeModule(f.state, "pkg.m.kid");
    REQUIRE(biu_module_cache_put(&f.ctx, kid));
    CHECK(cacheGet(&f.ctx, f.state, "pkg.m") == m1);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.m.kid") == kid);

    // 同名重 put（新实例）：value[0] 覆盖、value[1] 子表保留
    biu_object *m2 = makeModule(f.state, "pkg.m");
    REQUIRE(biu_module_cache_put(&f.ctx, m2));
    CHECK(cacheGet(&f.ctx, f.state, "pkg.m") == m2);      // 更新为最新实例
    CHECK(cacheGet(&f.ctx, f.state, "pkg.m.kid") == kid); // 子表条目仍在

    // 白盒：pkg.m 条目 value[0] == m2；子表键 "kid" 未受影响
    biu_tuple *rootEntry = entryAt(&f.ctx, f.ctx.moduleCache, "pkg");
    REQUIRE(rootEntry != nullptr);
    biu_object *pkgMap = (biu_object *)rootEntry->value[1];
    REQUIRE(pkgMap != nullptr);
    biu_tuple *mEntry = entryAt(&f.ctx, pkgMap, "m");
    REQUIRE(mEntry != nullptr);
    CHECK(mEntry->value[0] == (biu_ptr)m2);
    CHECK(mEntry->value[1] != nullptr);
    biu_object *mMap = (biu_object *)mEntry->value[1];
    CHECK(biu_hash_map_size(mMap) == 1);
    CHECK(iterate(mMap) == std::vector<std::string>{"kid"});
    CHECK(biu_hash_map_size(f.ctx.moduleCache) == 1);
}

// ---------------------------------------------------------------------------
// 7. LeafShape：叶子条目 value[1] = 预建空表（extendType == 9、size == 0），
//    单段与深路径均形状统一
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.LeafShape", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *solo = makeModule(f.state, "solo");
    REQUIRE(biu_module_cache_put(&f.ctx, solo));
    biu_object *deep = makeModule(f.state, "p.q.r");
    REQUIRE(biu_module_cache_put(&f.ctx, deep));

    // 单段叶子：根条目即叶子
    biu_tuple *soloEntry = entryAt(&f.ctx, f.ctx.moduleCache, "solo");
    REQUIRE(soloEntry != nullptr);
    CHECK(soloEntry->size == 2);
    CHECK(soloEntry->value[0] == (biu_ptr)solo);
    biu_object *soloChild = (biu_object *)soloEntry->value[1];
    REQUIRE(soloChild != nullptr);
    CHECK(soloChild->head.type == GC_TYPE_OBJECT);
    CHECK(soloChild->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(biu_hash_map_size(soloChild) == 0); // 叶子 [1] = 空表

    // 深路径叶子：r 条目 value[1] 同样为空表（形状统一）
    biu_tuple *pEntry = entryAt(&f.ctx, f.ctx.moduleCache, "p");
    REQUIRE(pEntry != nullptr);
    biu_tuple *qEntry = entryAt(&f.ctx, (biu_object *)pEntry->value[1], "q");
    REQUIRE(qEntry != nullptr);
    biu_tuple *rEntry = entryAt(&f.ctx, (biu_object *)qEntry->value[1], "r");
    REQUIRE(rEntry != nullptr);
    CHECK(rEntry->value[0] == (biu_ptr)deep);
    CHECK(biu_hash_map_size((biu_object *)rEntry->value[1]) == 0);

    // 中间路径条目（p / q 容器）：value[0] = NULL、value[1] = 非空表（形状仍统一）
    CHECK(pEntry->value[0] == nullptr);
    CHECK(qEntry->value[0] == nullptr);
    CHECK(biu_hash_map_size((biu_object *)pEntry->value[1]) == 1);
    CHECK(biu_hash_map_size((biu_object *)qEntry->value[1]) == 1);
}

// ---------------------------------------------------------------------------
// 8. InvalidInputs：非法名（空 / 空段）/ 非 module / 缺名 / NULL ctx / callerFrame NULL
//    → put false、get NULL；表不被污染
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.InvalidInputs", "[module_cache]")
{
    ModuleCacheTestFixture f;

    // NULL ctx / NULL module
    biu_object *ok = makeModule(f.state, "ok");
    CHECK_FALSE(biu_module_cache_put(nullptr, ok));
    CHECK_FALSE(biu_module_cache_put(&f.ctx, nullptr));
    CHECK(biu_module_cache_get(nullptr, mkBytes(f.state, "ok")) == nullptr);
    CHECK(biu_module_cache_get(&f.ctx, nullptr) == nullptr);

    // 非法名（空名 / 空段）→ put false
    CHECK_FALSE(biu_module_cache_put(&f.ctx, makeModule(f.state, "")));
    CHECK_FALSE(biu_module_cache_put(&f.ctx, makeModule(f.state, ".a")));
    CHECK_FALSE(biu_module_cache_put(&f.ctx, makeModule(f.state, "a.")));
    CHECK_FALSE(biu_module_cache_put(&f.ctx, makeModule(f.state, "a..b")));
    CHECK_FALSE(biu_module_cache_put(&f.ctx, makeModule(f.state, "pkg..sub")));
    CHECK(biu_hash_map_size(f.ctx.moduleCache) == 0); // 非法 put 不污染表

    // 非法名 → get NULL
    CHECK(cacheGet(&f.ctx, f.state, "") == nullptr);
    CHECK(cacheGet(&f.ctx, f.state, ".a") == nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "a.") == nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "a..b") == nullptr);

    // 非 module 对象（biu_bytes）→ put false
    CHECK_FALSE(biu_module_cache_put(&f.ctx, (biu_object *)mkBytes(f.state, "not-a-module")));

    // module 对象但缺名槽（body 0 槽 → 读名 NULL）→ put false
    biu_object *noName = createGCObject(f.state, false, nullptr, nullptr, 0);
    noName->extendType = BIU_MODULE_EXTEND_TYPE;
    CHECK_FALSE(biu_module_cache_put(&f.ctx, noName));

    // module 对象但 body[0] 非 biu_bytes（tuple）→ put false
    biu_object *tupleName = createGCObject(f.state, false, nullptr, nullptr, 2);
    tupleName->extendType = BIU_MODULE_EXTEND_TYPE;
    biu_tuple *t = createGCTuple(f.state, false, 1);
    object_set_field(tupleName, BIU_MODULE_NAME_FIELD, t, FIELD_TAG_COMMON);
    CHECK_FALSE(biu_module_cache_put(&f.ctx, tupleName));

    // callerFrame NULL（moduleCache 已分配）→ put false、get NULL（hash_map ctx 契约）
    runtime_ctx noFrame;
    biu_runtime_ctx_init(&noFrame, f.state);
    REQUIRE(noFrame.moduleCache != nullptr);
    CHECK(noFrame.callerFrame == nullptr);
    CHECK_FALSE(biu_module_cache_put(&noFrame, ok));
    CHECK(biu_module_cache_get(&noFrame, mkBytes(f.state, "ok")) == nullptr);
}

// ---------------------------------------------------------------------------
// 9. DegradedNoInit：moduleCache 为 NULL（未 init / init(state=NULL)）→ put false、
//    get NULL（降级契约，消费方按缓存不可用处理）
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.DegradedNoInit", "[module_cache]")
{
    ModuleCacheTestFixture f;

    runtime_ctx zero{}; // 零值 ctx（从未 init：moduleCache / state / callerFrame 全 NULL）
    CHECK(zero.moduleCache == nullptr);
    biu_object *m = makeModule(f.state, "x");
    CHECK_FALSE(biu_module_cache_put(&zero, m));
    CHECK(biu_module_cache_get(&zero, mkBytes(f.state, "x")) == nullptr);

    // init(state=NULL) 变体：字段清零、moduleCache 保持 NULL
    runtime_ctx nullState;
    biu_runtime_ctx_init(&nullState, nullptr);
    CHECK(nullState.moduleCache == nullptr);
    CHECK_FALSE(biu_module_cache_put(&nullState, m));
    CHECK(biu_module_cache_get(&nullState, mkBytes(f.state, "x")) == nullptr);
}

// ---------------------------------------------------------------------------
// 10. GCSurvival：深链 + 多模块 put 后 GCCollect×2 → 全部 get 仍命中、结构完好
//     （pin=true 根表保活整树；module 实例未 pin、仅经缓存树可达）
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.GCSurvival", "[module_cache]")
{
    ModuleCacheTestFixture f;

    biu_object *m1 = makeModule(f.state, "pkg");
    biu_object *m2 = makeModule(f.state, "pkg.a.b");
    biu_object *m3 = makeModule(f.state, "pkg.a.c");
    REQUIRE(biu_module_cache_put(&f.ctx, m1));
    REQUIRE(biu_module_cache_put(&f.ctx, m2));
    REQUIRE(biu_module_cache_put(&f.ctx, m3));

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    // 整树存活：全部 get 命中且实例恒等
    CHECK(cacheGet(&f.ctx, f.state, "pkg") == m1);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.b") == m2);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.c") == m3);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a") == nullptr); // 纯容器仍未导入

    // 结构完好：根表单键、各层键保序
    REQUIRE(biu_hash_map_size(f.ctx.moduleCache) == 1);
    CHECK(iterate(f.ctx.moduleCache) == std::vector<std::string>{"pkg"});
    biu_tuple *pkgEntry = entryAt(&f.ctx, f.ctx.moduleCache, "pkg");
    REQUIRE(pkgEntry != nullptr);
    biu_object *pkgMap = (biu_object *)pkgEntry->value[1];
    REQUIRE(pkgMap != nullptr);
    CHECK(iterate(pkgMap) == std::vector<std::string>{"a"});
    biu_tuple *aEntry = entryAt(&f.ctx, pkgMap, "a");
    REQUIRE(aEntry != nullptr);
    CHECK(aEntry->value[0] == nullptr); // 容器未导入
    CHECK(iterate((biu_object *)aEntry->value[1]) == std::vector<std::string>{"b", "c"});
}

// ---------------------------------------------------------------------------
// 11. NoUnpinnedTransients（pin 纪律）：helpers 新建对象一律 pin=true 创建、用毕立即
//     unpin——操作后静止态全树仅根表 unpin==false（无 pin 泄漏 / 无 unpin 瞬态残留）；
//     GCCollect×2 后整树仍存活（unpin 后经 pin 根表可达链保活，正确性不依赖收集时机）
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.NoUnpinnedTransients", "[module_cache]")
{
    ModuleCacheTestFixture f;

    // 覆盖 helper 全部分支路径：叶子 miss（pkg）/ 叶子 hit 重 put（写 value[0]）、
    // 中间层 miss（pkg.a.b → pkg、a 均新建容器条目）、前缀 hit 下行（pkg.a.c 的
    // pkg→a 命中）、同层兄弟（pkg.x）、get 命中与 get 未命中（查询键创建路径）
    REQUIRE(cachePut(&f.ctx, f.state, "pkg"));
    REQUIRE(cachePut(&f.ctx, f.state, "pkg")); // 重 put：命中末段 → value[0] 更新
    REQUIRE(cachePut(&f.ctx, f.state, "pkg.a.b"));
    REQUIRE(cachePut(&f.ctx, f.state, "pkg.a.c"));
    REQUIRE(cachePut(&f.ctx, f.state, "pkg.x"));
    REQUIRE(cacheGet(&f.ctx, f.state, "pkg.a.c") != nullptr);   // get 命中
    REQUIRE(cacheGet(&f.ctx, f.state, "nope.deep") == nullptr); // get 未命中（路径中断）

    // 静止态 pin 纪律：全树遍历——仅根表 unpin==false，其余（键/条目/子表/实例）unpin==true
    checkTreeUnpinned(f.ctx.moduleCache, /*isRoot=*/true);

    // GC×2：unpin 后对象经 pin 根表可达链保活 → 整树存活、结构完好
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    CHECK(cacheGet(&f.ctx, f.state, "pkg") != nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.b") != nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a.c") != nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.x") != nullptr);
    CHECK(cacheGet(&f.ctx, f.state, "pkg.a") == nullptr); // 纯容器仍未导入
    checkTreeUnpinned(f.ctx.moduleCache, /*isRoot=*/true); // 收尾静止态仍合规
}

// ---------------------------------------------------------------------------
// 12. PackageRootInitCache：包根带 init 导入先于子 module；重复导入命中缓存不重跑
//     init；无实现的包根（init = NULL）同样缓存命中
// ---------------------------------------------------------------------------
TEST_CASE("ModuleCache.PackageRootInitCache", "[module_cache]")
{
    ModuleCacheTestFixture f;
    g_importRootInitCalls = 0;
    g_importSubInitCalls = 0;
    g_importInitOrder.clear();

    biu_object *root =
        (biu_object *)biu_import(&f.ctx, nullptr, mkBytes(f.state, "ui"), mockImportRootInit);
    REQUIRE(root != nullptr);
    CHECK(g_importRootInitCalls == 1);
    biu_object *sub = (biu_object *)biu_import(&f.ctx, (biu_ptr)root, mkBytes(f.state, "sub"),
                                               mockImportSubInit);
    REQUIRE(sub != nullptr);
    CHECK(g_importSubInitCalls == 1);
    CHECK(g_importInitOrder == std::vector<std::string>{"root", "sub"});

    // 重复导入：moduleCache 命中，包根与子 module init 都不再执行。
    biu_object *rootAgain =
        (biu_object *)biu_import(&f.ctx, nullptr, mkBytes(f.state, "ui"), mockImportRootInit);
    biu_object *subAgain = (biu_object *)biu_import(&f.ctx, (biu_ptr)root, mkBytes(f.state, "sub"),
                                                    mockImportSubInit);
    CHECK(rootAgain == root);
    CHECK(subAgain == sub);
    CHECK(g_importRootInitCalls == 1);
    CHECK(g_importSubInitCalls == 1);
    CHECK(g_importInitOrder == std::vector<std::string>{"root", "sub"});

    // 无实现文件的包根：init = NULL；重复导入仍返回同一缓存实例。
    biu_object *plain1 = (biu_object *)biu_import(&f.ctx, nullptr, mkBytes(f.state, "plain"), nullptr);
    biu_object *plain2 = (biu_object *)biu_import(&f.ctx, nullptr, mkBytes(f.state, "plain"), nullptr);
    REQUIRE(plain1 != nullptr);
    CHECK(plain2 == plain1);
    CHECK(g_importRootInitCalls == 1);
}
