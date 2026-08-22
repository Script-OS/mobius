// 单元测试：biu_rt 布局层（src/biu_rt/layout.h + layout.c）
//
// 测试基准（oracle）：docs/grammar/layout.md
//   - 虚拟栈帧 = biu_tuple，固定大小（size >= BIU_FRAME_VAR_BASE），槽位零初始化；
//   - value[0]=下一个栈帧（调用期间挂链/复位）、value[1]=closure、value[2]=args 临时、
//     value[3] 起 = var_desc 变量存储；
//   - closure / var_desc 均为 biu_tuple；
//   - 帧链从 pin 底部帧起整链可被 GC 追踪；断链后不可达帧在后续周期被回收。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>

#include "../src/biu_rt/layout.h"

namespace
{
    // RAII 夹具：独立 GCState（含独立 GC 堆与队列堆），析构 releaseGCState（含 1s 有界等待）
    struct LayoutTestFixture
    {
        GCState *state;

        LayoutTestFixture() : state(createGCState()) {}

        ~LayoutTestFixture()
        {
            releaseGCState(state);
        }
    };
} // namespace

// ---------------------------------------------------------------------------
// 虚拟栈帧：创建 / 槽位清零 / 非法尺寸 / 槽位常量约定
// ---------------------------------------------------------------------------
TEST_CASE("Layout.FrameCreateAndZeroed", "[layout]")
{
    LayoutTestFixture f;

    biu_tuple *frame = biu_frame_create(f.state, true, 5);
    REQUIRE(frame != nullptr);
    CHECK(frame->head.type == GC_TYPE_TUPLE);
    CHECK(frame->size == 5);
    for (size_t i = 0; i < 5; ++i)
    {
        CHECK(frame->value[i] == nullptr); // 槽位零初始化
    }

    // 槽位常量约定
    CHECK(BIU_FRAME_NEXT == 0);
    CHECK(BIU_FRAME_CLOSURE == 1);
    CHECK(BIU_FRAME_ARGS == 2);
    CHECK(BIU_FRAME_VAR_BASE == 3);

    // size < VAR_BASE → NULL
    CHECK(biu_frame_create(f.state, true, 0) == nullptr);
    CHECK(biu_frame_create(f.state, true, 2) == nullptr);
    CHECK(biu_frame_create(f.state, true, 3) != nullptr); // 最小合法帧
}

// ---------------------------------------------------------------------------
// 帧链接：caller->value[0] 挂向被调用方帧，断链复位 NULL
// ---------------------------------------------------------------------------
TEST_CASE("Layout.FrameLinkUnlink", "[layout]")
{
    LayoutTestFixture f;

    biu_tuple *caller = biu_frame_create(f.state, true, 4);
    biu_tuple *callee = biu_frame_create(f.state, false, 4);
    REQUIRE(caller != nullptr);
    REQUIRE(callee != nullptr);

    CHECK(caller->value[BIU_FRAME_NEXT] == nullptr);
    biu_frame_link(caller, callee);
    CHECK(caller->value[BIU_FRAME_NEXT] == (biu_ptr)callee);
    biu_frame_unlink(caller);
    CHECK(caller->value[BIU_FRAME_NEXT] == nullptr);
}

// ---------------------------------------------------------------------------
// closure 对象：biu_tuple，槽位清零
// ---------------------------------------------------------------------------
TEST_CASE("Layout.ClosureCreate", "[layout]")
{
    LayoutTestFixture f;

    biu_tuple *closure = biu_closure_create(f.state, false, 2);
    REQUIRE(closure != nullptr);
    CHECK(closure->head.type == GC_TYPE_TUPLE);
    CHECK(closure->size == 2);
    CHECK(closure->value[0] == nullptr);
    CHECK(closure->value[1] == nullptr);
}

// ---------------------------------------------------------------------------
// var_desc 对象：biu_tuple（定义细节暂时保留），槽位清零
// ---------------------------------------------------------------------------
TEST_CASE("Layout.VarCreate", "[layout]")
{
    LayoutTestFixture f;

    biu_tuple *var = biu_var_create(f.state, false, 3);
    REQUIRE(var != nullptr);
    CHECK(var->head.type == GC_TYPE_TUPLE);
    CHECK(var->size == 3);
    for (size_t i = 0; i < 3; ++i)
    {
        CHECK(var->value[i] == nullptr);
    }
}

// ---------------------------------------------------------------------------
// 帧链 GC 可达性：从 pin 底部帧挂链 → 两周期存活；断链后 → 回收（heap->used 记账）
// ---------------------------------------------------------------------------
TEST_CASE("Layout.FrameChainGC", "[layout]")
{
    LayoutTestFixture f;

    // 基线（含固定 emptyTuple，见 gc.md §6.1）
    size_t baseline = f.state->heap->used;
    CHECK(baseline > 0);

    biu_tuple *bottom = biu_frame_create(f.state, true, 4); // 固定底部帧
    REQUIRE(bottom != nullptr);
    size_t afterBottom = f.state->heap->used;
    CHECK(afterBottom > baseline);

    biu_tuple *inner = biu_frame_create(f.state, false, 4);
    REQUIRE(inner != nullptr);
    biu_frame_link(bottom, inner);
    CHECK(f.state->heap->used > afterBottom);

    // 帧链从 pin 底部帧可被 GC 整链追踪：两周期后 inner 仍存活
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(bottom->value[BIU_FRAME_NEXT] == (biu_ptr)inner);

    // 断链后 inner 不可达 → 后续周期回收，堆回到「底部帧 + emptyTuple」水平
    biu_frame_unlink(bottom);
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(bottom->value[BIU_FRAME_NEXT] == nullptr);
    CHECK(f.state->heap->used == afterBottom);
}
