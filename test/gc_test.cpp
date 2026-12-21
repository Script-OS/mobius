// 单元测试：biu_rt GC（src/biu_rt/gc/gc.h + gc.c + mm.c + queue.c）
//
// 测试基准（oracle）：
//   docs/runtime/gc.md §2（对象结构）/ §3（三色标记语义）/ §4（pin-unpin 协议）
//
// 关键语义（与 gc.md §3 一致）：
//   - 新建对象在创建时即入灰队列（addGCItem）→ 首个 GC 周期被保护（第一周期保护）；
//     不可达对象在第二个周期才被清扫回收。
//   - currentWhite 在每次 GCCollect 翻转 ^GC_MARKING；偶数次收集后回到 GC_UNMARK_0，
//     存活对象标记为 GC_MARKED_0。
//   - 存活判定：本轮标记为黑（mark == cw ^ GC_MARK）或 pin 固定（unpin==false）则存活；
//     其余（白/灰/旧黑）且未固定则回收。finalizer 在回收时经 releaseGCItem 调用一次。
//   - releaseGCState 含 1s 有界等待（GCLoop join 属未来工作），每个用例拆解约 1s。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>

#include "../src/biu_rt/gc/gc.h"

namespace
{
    // finalizer 计数目标：终结器为三参 BIU_FN（runtime_ctx*, callee, args），其 ctx 即
    // GCCollect 传入的 context（透传，见 call.md §2.2）——本文件所有 GCCollect 均传
    // &finalizes，测试经静态目标指针计数并断言 ctx 透传（单线程、每用例独立 fixture，安全）。
    struct FinalizeCount
    {
        int value = 0;
    };
    FinalizeCount *g_finalizeTarget = nullptr;

    // 计数 finalizer：每次调用（= 每个被回收对象）将 value +1。
    // 验证调用契约：ctx == GCCollect 传入的 context（即 &finalizes，非 NULL）；
    // args 非 NULL（GC 以 (context, obj, emptyTuple) 调用终结器，emptyTuple 为
    // GCState 持有的固定空 biu_tuple，见 call.md）——每个 GC 用例都验证该保证。
    static biu_ptr countFinalizer(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        CHECK(ctx == (runtime_ctx *)g_finalizeTarget);
        (void)callee;
        CHECK(args != nullptr);
        if (g_finalizeTarget != nullptr)
        {
            g_finalizeTarget->value++;
        }
        return nullptr;
    }

    // RAII 夹具：独立 GCState（含独立 GC 堆与队列堆），析构 releaseGCState（含 1s 有界等待）
    struct GCTestFixture
    {
        GCState *state;
        FinalizeCount finalizes;

        GCTestFixture() : state(createGCState())
        {
            g_finalizeTarget = &finalizes;
        }

        ~GCTestFixture()
        {
            g_finalizeTarget = nullptr;
            releaseGCState(state);
        }
    };
} // namespace

// ---------------------------------------------------------------------------
// 状态生命周期与周期翻转：初始字段、GCCollect 后 currentWhite 翻转、stage 复位
// ---------------------------------------------------------------------------
TEST_CASE("GC.StateLifecycle", "[gc]")
{
    GCState *state = createGCState();
    REQUIRE(state != nullptr);
    CHECK(state->heap != nullptr);
    CHECK(state->queueHeap != nullptr);
    CHECK(state->stage == GC_STAGE_BLANK);
    CHECK(state->currentWhite == GC_UNMARK_0);

    uint8_t cw0 = state->currentWhite;
    GCCollect(state, nullptr);
    CHECK(state->currentWhite == (cw0 ^ GC_MARKING)); // 0 → 1
    CHECK(state->stage == GC_STAGE_BLANK);            // 收集结束后复位

    GCCollect(state, nullptr);
    CHECK(state->currentWhite == cw0); // 1 → 0

    releaseGCState(state);
}

// ---------------------------------------------------------------------------
// 六类对象创建：类型、字段初值、pin 语义、初始标记（cw ^ GC_MARKING，即灰）
// ---------------------------------------------------------------------------
TEST_CASE("GC.CreateObjectFields", "[gc]")
{
    GCTestFixture f;

    biu_native *n = createGCNative(f.state, true, 42);
    CHECK(n->head.type == GC_TYPE_NATIVE);
    CHECK(n->value == 42);
    CHECK(n->head.gcInfo.unpin == false); // pin=true → 固定
    CHECK(n->head.gcInfo.mark == (f.state->currentWhite ^ GC_MARKING));

    biu_bytes *b = createGCBytes(f.state, true, 16);
    CHECK(b->head.type == GC_TYPE_BYTES);
    CHECK(b->size == 16);
    for (int i = 0; i < 16; ++i)
    {
        CHECK(b->value[i] == 0); // 柔性数组零初始化
    }

    biu_tuple *t = createGCTuple(f.state, true, 3);
    CHECK(t->head.type == GC_TYPE_TUPLE);
    CHECK(t->size == 3);
    for (int i = 0; i < 3; ++i)
    {
        CHECK(t->value[i] == nullptr); // 指针数组零初始化
    }

    biu_ref *r = createGCRef(f.state, true, (biu_ptr)n, (biu_ptr)b);
    CHECK(r->head.type == GC_TYPE_REF);
    CHECK(r->getter == (biu_ptr)n);
    CHECK(r->setter == (biu_ptr)b);

    biu_object *o = createGCObject(f.state, true, (biu_ptr)t, countFinalizer, 4);
    CHECK(o->head.type == GC_TYPE_OBJECT);
    CHECK(o->extendType == 0);
    CHECK(o->size == 4);
    CHECK(o->type == (biu_ptr)t);
    CHECK(o->finalizer == countFinalizer);
    for (int i = 0; i < 4; ++i)
    {
        CHECK(biu_field_get_ptr(o->body[i]) == 0); // body 字段零初始化
    }

    // 内部扩展对象（extendType != 0）：body[0] 为原生指针 n。本用例只断言字段、不触发收集——
    // 统一遍历（gc.md §3.4）下原生 body[0] 若在收集期间可达会被当作 GC 指针（见 GC.ExtendTypeUniformTraversal）。
    biu_object *io = createInternalObject(f.state, true, 7, countFinalizer, (biu_ptr)n);
    CHECK(io->head.type == GC_TYPE_OBJECT);
    CHECK(io->extendType == 7);
    CHECK(io->size == 1);
    CHECK((biu_ptr)biu_field_get_ptr(io->body[0]) == (biu_ptr)n);

    biu_iface *ifc = createGCIface(f.state, true, b, o);
    CHECK(ifc->head.type == GC_TYPE_IFACE);
    CHECK(ifc->vTable == b);
    CHECK(ifc->data == o);

    // pin=false → 未固定（unpin==true）
    biu_native *g = createGCNative(f.state, false, 0);
    CHECK(g->head.gcInfo.unpin == true);
}

// ---------------------------------------------------------------------------
// 统一遍历：extendType != 0 的对象与 extendType == 0 的标记方式一致（gc.md §3.4、layout.md §6）——
// module 对象（extendType != 0、body[0]=biu_bytes 名、body[1]=closure 变量环境）依赖此语义。
// 经 createInternalObject 构造 extendType != 0、body[0] 指向 GC 对象的对象，两轮收集后
// body[0] 引用必须存活（finalizer 未触发）；若 MARK 跳过 extendType != 0 的 body 则被回收。
// ---------------------------------------------------------------------------
TEST_CASE("GC.ExtendTypeUniformTraversal", "[gc]")
{
    GCTestFixture f;

    biu_object *x = createGCObject(f.state, false, nullptr, countFinalizer, 0); // 仅经 io.body[0] 可达
    biu_object *io = createInternalObject(f.state, true, 7, nullptr, (biu_ptr)x); // extendType != 0，pin 固定根
    REQUIRE(x != nullptr);
    REQUIRE(io != nullptr);
    REQUIRE((biu_ptr)biu_field_get_ptr(io->body[0]) == (biu_ptr)x);

    // 两周期：io 每轮经 PREPARE 重标（pinned）；x 必须经 io.body[0] 的遍历存活
    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    CHECK(f.finalizes.value == 0);                       // x 未被回收（finalizer 未调用）
    CHECK((biu_ptr)biu_field_get_ptr(io->body[0]) == (biu_ptr)x); // io.body[0] 引用保持
}

// ---------------------------------------------------------------------------
// tuple 槽位 biu_field 标记回归（gc.md §3.4 五步顺序：哨兵[原始值] → 墓碑
// tag[原始值] → 掩码 → NULL[掩码后] → gc_gray）：
//   ① 全 F 哨兵（BIU_PTR_UNFILLED）→ 掩码前排除（哨兵判断基于原始未掩码值），
//      不产生 0xFF..FFFC 误标、不崩溃；
//   ② hash_map 墓碑槽位（tag=2 = BIU_TUPLE_TAG_TOMBSTONE，高 32 位为跳过数量）
//      → 掩码前按 tag 排除（墓碑不是指针，掩码后高 32 位会变形为垃圾指针）；
//   ③ 带 tag 的真实指针（FIELD_TAG_CONST，tag=1——tuple 槽位既有契约）→ 掩码后
//      标记存活；
//   ④ 带 tag 的 NULL 指针（tag=1 ptr=0 → 原始值 0b01）→ 掩码后 NULL 判断生效，
//      不标记、不崩溃（「先处理掩码再判断是否是 NULL」）；
//   ⑤ 通过后 gc_gray。
// ---------------------------------------------------------------------------
TEST_CASE("GC.TupleSlotBiFieldMarking", "[gc]")
{
    GCTestFixture f;

    biu_object *x = createGCObject(f.state, false, nullptr, countFinalizer, 0); // 仅经槽位③可达
    biu_tuple *root = createGCTuple(f.state, true, 4); // pin 固定根
    root->value[0] = (biu_ptr)(((uint64_t)3u << 32) | BIU_TUPLE_TAG_TOMBSTONE); // ② tag=2 墓碑（跳过数量 3）
    root->value[1] = (biu_ptr)biu_field_create((biu_ptr)x, FIELD_TAG_CONST);    // ③ tag=1 + 真实指针
    root->value[2] = (biu_ptr)biu_field_create(nullptr, FIELD_TAG_CONST);       // ④ tag=1 + NULL → 0b01
    root->value[3] = BIU_PTR_UNFILLED;                                   // ① 全 F 哨兵

    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    // x 经掩码后的指针被标记 → 存活；无对象被回收（最终器未触发）
    CHECK(f.finalizes.value == 0);
    CHECK((biu_ptr)biu_field_get_ptr(root->value[1]) == (biu_ptr)x);
    CHECK(x->head.gcInfo.mark == GC_MARKED_0);
    // ② ④ ① 原值保持（墓碑未被掩码误判为指针 / tagged-NULL 未被误标 / 哨兵未被改写）
    CHECK(root->value[0] == (biu_ptr)(((uint64_t)3u << 32) | BIU_TUPLE_TAG_TOMBSTONE));
    CHECK(root->value[2] == (biu_ptr)biu_field_create(nullptr, FIELD_TAG_CONST));
    CHECK(root->value[3] == BIU_PTR_UNFILLED);
}

// ---------------------------------------------------------------------------
// 回收语义：pin 固定根存活；不可达垃圾在第二个周期被回收（finalizer 恰好一次）
// ---------------------------------------------------------------------------
TEST_CASE("GC.CollectReclaimsGarbage", "[gc]")
{
    GCTestFixture f;

    biu_object *root = createGCObject(f.state, true, nullptr, countFinalizer, 2);    // 固定根
    biu_object *garbage = createGCObject(f.state, false, nullptr, countFinalizer, 1); // 不可达垃圾

    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    // 只有垃圾被回收：finalizer 恰好触发一次
    CHECK(f.finalizes.value == 1);
    // 根存活、保持固定、两周期后（cw=0）标记为黑
    CHECK(root->head.gcInfo.unpin == false);
    CHECK(root->head.gcInfo.mark == GC_MARKED_0);
}

// ---------------------------------------------------------------------------
// 第一周期保护 + 多周期回收时序：新建垃圾保护一个周期，之后每周期回收一批
// ---------------------------------------------------------------------------
TEST_CASE("GC.FirstCycleProtectionAndMultiCycle", "[gc]")
{
    GCTestFixture f;

    biu_object *a = createGCObject(f.state, false, nullptr, countFinalizer, 0);
    GCCollect(f.state, &f.finalizes);
    CHECK(f.finalizes.value == 0); // 周期1：新建对象被保护（创建即入灰队列 → 本轮标黑）

    biu_object *b = createGCObject(f.state, false, nullptr, countFinalizer, 0);
    GCCollect(f.state, &f.finalizes);
    CHECK(f.finalizes.value == 1); // 周期2：a 回收

    biu_object *c = createGCObject(f.state, false, nullptr, countFinalizer, 0);
    GCCollect(f.state, &f.finalizes);
    CHECK(f.finalizes.value == 2); // 周期3：b 回收

    GCCollect(f.state, &f.finalizes);
    CHECK(f.finalizes.value == 3); // 周期4：c 回收
}

// ---------------------------------------------------------------------------
// 可达性：根 → tuple → native/bytes 链全部存活；无关垃圾被回收
// ---------------------------------------------------------------------------
TEST_CASE("GC.ReachabilitySurvives", "[gc]")
{
    GCTestFixture f;

    biu_native *native = createGCNative(f.state, false, 42);
    biu_bytes *bytes = createGCBytes(f.state, false, 8);
    biu_tuple *tuple = createGCTuple(f.state, false, 2);
    biu_object *root = createGCObject(f.state, true, nullptr, countFinalizer, 1);
    biu_object *garbage = createGCObject(f.state, false, nullptr, countFinalizer, 0);

    // 布线：root.body[0] 持有 tuple（object_set_field_unpin 同时解除 tuple 固定）
    object_set_field_unpin(root, 0, (biu_ptr)tuple, FIELD_TAG_COMMON);
    tuple->value[0] = (biu_ptr)native;
    tuple->value[1] = (biu_ptr)bytes;

    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    // 只有无关垃圾被回收
    CHECK(f.finalizes.value == 1);
    // 可达链全部存活且引用保持
    CHECK((biu_ptr)biu_field_get_ptr(root->body[0]) == (biu_ptr)tuple);
    CHECK(tuple->value[0] == (biu_ptr)native);
    CHECK(tuple->value[1] == (biu_ptr)bytes);
    CHECK(native->value == 42);
    CHECK(bytes->size == 8);
    // 可达对象两周期后均标记为黑（cw=0 → GC_MARKED_0）
    CHECK(root->head.gcInfo.mark == GC_MARKED_0);
    CHECK(tuple->head.gcInfo.mark == GC_MARKED_0);
    CHECK(native->head.gcInfo.mark == GC_MARKED_0);
    CHECK(bytes->head.gcInfo.mark == GC_MARKED_0);
}

// ---------------------------------------------------------------------------
// 标记传播覆盖各类型子引用：object→{type, body}、iface→{vTable, data}、ref→{getter, setter}
// ---------------------------------------------------------------------------
TEST_CASE("GC.MarkPropagationThroughTypes", "[gc]")
{
    GCTestFixture f;

    biu_native *type = createGCNative(f.state, false, 3);
    biu_bytes *vtable = createGCBytes(f.state, false, 4);
    biu_object *ifdata = createGCObject(f.state, false, nullptr, countFinalizer, 0);
    biu_iface *ifc = createGCIface(f.state, false, vtable, ifdata);
    biu_native *getter = createGCNative(f.state, false, 1);
    biu_native *setter = createGCNative(f.state, false, 2);
    biu_ref *ref = createGCRef(f.state, false, (biu_ptr)getter, (biu_ptr)setter);

    biu_object *root = createGCObject(f.state, true, (biu_ptr)type, countFinalizer, 4);
    object_set_field_unpin(root, 0, (biu_ptr)ifc, FIELD_TAG_CONST);
    object_set_field_unpin(root, 1, (biu_ptr)ref, FIELD_TAG_REF);
    // body[2]/body[3] 留空

    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    // 全部可达 → 无对象被回收
    CHECK(f.finalizes.value == 0);
    // 各类型子引用保持
    CHECK(root->type == (biu_ptr)type);
    CHECK((biu_ptr)biu_field_get_ptr(root->body[0]) == (biu_ptr)ifc);
    CHECK((biu_ptr)biu_field_get_ptr(root->body[1]) == (biu_ptr)ref);
    CHECK(ifc->vTable == vtable);
    CHECK(ifc->data == ifdata);
    CHECK(ref->getter == (biu_ptr)getter);
    CHECK(ref->setter == (biu_ptr)setter);
    // 两周期后全部标黑
    CHECK(ifc->head.gcInfo.mark == GC_MARKED_0);
    CHECK(vtable->head.gcInfo.mark == GC_MARKED_0);
    CHECK(ifdata->head.gcInfo.mark == GC_MARKED_0);
    CHECK(getter->head.gcInfo.mark == GC_MARKED_0);
    CHECK(ref->head.gcInfo.mark == GC_MARKED_0);
}

// 语言层接口视图的 interfaceType 必须经 iface 遍历保活（接口成员标记查询依赖它）。
TEST_CASE("GC.InterfaceViewTypeTraversal", "[gc]")
{
    GCTestFixture f;

    biu_bytes *vtable = createGCBytes(f.state, false, 4);
    biu_object *ifdata = createGCObject(f.state, false, nullptr, countFinalizer, 0);
    biu_object *ifaceType = createGCObject(f.state, false, nullptr, countFinalizer, 0);
    biu_iface *view = createGCIface(f.state, false, vtable, ifdata);
    view->interfaceType = ifaceType;

    biu_object *root = createGCObject(f.state, true, nullptr, nullptr, 1);
    object_set_field_unpin(root, 0, (biu_ptr)view, FIELD_TAG_COMMON);

    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    CHECK(f.finalizes.value == 0);
    CHECK(view->vTable == vtable);
    CHECK(view->data == ifdata);
    CHECK(view->interfaceType == ifaceType);
    CHECK(view->head.gcInfo.mark == GC_MARKED_0);
    CHECK(vtable->head.gcInfo.mark == GC_MARKED_0);
    CHECK(ifdata->head.gcInfo.mark == GC_MARKED_0);
    CHECK(ifaceType->head.gcInfo.mark == GC_MARKED_0);
}

// ---------------------------------------------------------------------------
// pin-unpin 协议：pinGCItem 固定存活；unpinGCItem 解除固定后两周期被回收
// ---------------------------------------------------------------------------
TEST_CASE("GC.PinUnpinProtocol", "[gc]")
{
    GCTestFixture f;

    // 初始未固定 → pinGCItem 固定
    biu_object *pinned = createGCObject(f.state, false, nullptr, countFinalizer, 0);
    CHECK(pinned->head.gcInfo.unpin == true);
    pinGCItem(f.state, (biu_ptr)pinned); // pinGCItem 参数为 biu_ptr（gc_head*），需显式转换
    CHECK(pinned->head.gcInfo.unpin == false);

    // 初始固定 → unpinGCItem 解除固定
    biu_object *unpinned = createGCObject(f.state, true, nullptr, countFinalizer, 0);
    CHECK(unpinned->head.gcInfo.unpin == false);
    unpinGCItem(unpinned);
    CHECK(unpinned->head.gcInfo.unpin == true);

    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    // 仅 unpinned 被回收；pinned 保持固定且存活
    CHECK(f.finalizes.value == 1);
    CHECK(pinned->head.gcInfo.unpin == false);
    CHECK(pinned->head.gcInfo.mark == GC_MARKED_0);
}

// ---------------------------------------------------------------------------
// 堆记账：GC 堆 used 随对象创建增长、垃圾回收后回到基线（mm 封装与 releaseGCItem 对齐）
// ---------------------------------------------------------------------------
TEST_CASE("GC.HeapUsageAccounting", "[gc]")
{
    GCTestFixture f;

    // 新建 GCState 的 GC 堆含固定空 biu_tuple（emptyTuple：终结器 args 参数，pin 固定，见 call.md）
    size_t baseline = f.state->heap->used;
    CHECK(baseline > 0);

    createGCObject(f.state, false, nullptr, countFinalizer, 3);
    createGCObject(f.state, false, nullptr, countFinalizer, 3);
    size_t afterCreate = f.state->heap->used;
    CHECK(afterCreate > baseline);

    GCCollect(f.state, &f.finalizes);
    GCCollect(f.state, &f.finalizes);

    CHECK(f.finalizes.value == 2);          // 两个垃圾对象均回收
    CHECK(f.state->heap->used == baseline); // 仅剩固定 emptyTuple（pin 固定，永不回收）
}
