// 单元测试：biu_rt 布局层（src/biu_rt/layout.h + layout.c）
//
// 测试基准（oracle）：docs/runtime/layout.md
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
// closure 对象：biu_tuple，[0] = 父 closure（链根 = NULL），[1..] = 变量槽，槽位清零
// ---------------------------------------------------------------------------
TEST_CASE("Layout.ClosureCreate", "[layout]")
{
    LayoutTestFixture f;

    // slots = 变量槽个数 → 实际尺寸 slots + BIU_CLOSURE_VAR_BASE（父槽）
    biu_tuple *closure = biu_closure_create(f.state, false, 2);
    REQUIRE(closure != nullptr);
    CHECK(closure->head.type == GC_TYPE_TUPLE);
    CHECK(closure->size == (size_t)BIU_CLOSURE_VAR_BASE + 2);
    for (size_t i = 0; i < closure->size; ++i)
        CHECK(closure->value[i] == nullptr); // 含父槽（NULL = 链根）与两个空变量槽

    // 带父：value[0] 指向上层 closure（作用域链，docs/runtime/layout.md §4）
    biu_tuple *parent = biu_closure_create(f.state, false, 0);
    REQUIRE(parent != nullptr);
    CHECK(parent->size == (size_t)BIU_CLOSURE_VAR_BASE);
    biu_tuple *child = biu_closure_create_with_parent(f.state, false, 1, (biu_ptr)parent);
    REQUIRE(child != nullptr);
    CHECK(child->size == (size_t)BIU_CLOSURE_VAR_BASE + 1);
    CHECK(child->value[BIU_CLOSURE_PARENT_FIELD] == (biu_ptr)parent);
    CHECK(child->value[BIU_CLOSURE_VAR_BASE] == nullptr);
}

// ---------------------------------------------------------------------------
// var_desc 对象：恒 3 槽（变量名 / 类型约束 / 值），槽位清零。
// 无 size 参数——「任何时候都是 3 部分」由签名保证（layout.h）。
// ---------------------------------------------------------------------------
TEST_CASE("Layout.VarCreate", "[layout]")
{
    LayoutTestFixture f;

    biu_tuple *var = biu_var_create(f.state, false);
    REQUIRE(var != nullptr);
    CHECK(var->head.type == GC_TYPE_TUPLE);
    CHECK(var->size == BIU_VAR_SIZE);
    CHECK(BIU_VAR_NAME_FIELD == 0);
    CHECK(BIU_VAR_TYPE_FIELD == 1);
    CHECK(BIU_VAR_VALUE_FIELD == 2);
    for (size_t i = 0; i < BIU_VAR_SIZE; ++i)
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

// ---------------------------------------------------------------------------
// module 布局宏与编译产物入口宏（BIU_MODULE_*，layout.h；oracle: layout.md §6）：
// 字段索引 / 非 0 extendType 常量 / 入口符号（FN 宏展开为普通标识符，导出符号经
// asm 标签（BIU_MODULE_*_SYMBOL）强制命名为 biu_module$init$* / biu_module$macro$*，
// 与 biu_runtime$create_module 同机制，见 gc.md §6.4；**前置声明携带 asm 标签**
// （定义不可携带，GCC 禁止 asm 规格出现在函数定义上），C++ 翻译单元须 extern "C"）。
// 声明见下方、定义见文件底部。
// ---------------------------------------------------------------------------
extern "C" biu_ptr BIU_MODULE_INIT_FN(foo_bar)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(foo_bar));
extern "C" biu_ptr BIU_MODULE_MACRO_FN(foo_bar)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_MACRO_SYMBOL(foo_bar));

// 符号串宏经 #name 字符串化，编译期验证展开结果（layout.md §6.3）
static_assert(sizeof(BIU_MODULE_INIT_SYMBOL(foo_bar)) == sizeof("biu_module$init$foo_bar"));
static_assert(sizeof(BIU_MODULE_MACRO_SYMBOL(foo_bar)) == sizeof("biu_module$macro$foo_bar"));

TEST_CASE("Layout.ModuleMacros", "[layout]")
{
    // 布局常量（layout.md §6.1 / §6.3）
    CHECK(BIU_MODULE_NAME_FIELD == 0);   // body[0]: biu_bytes 完整 module 名
    CHECK(BIU_MODULE_VARS_FIELD == 1);   // body[1]: closure 变量环境
    CHECK(BIU_MODULE_EXTEND_TYPE != 0);  // 非 0 extendType（GC 不读取）

    // 入口符号宏：name 为 C 标识符形态段名（foo_bar 式，## 拼接需要）；codegen 侧符号名
    // 约定见 layout.md §6.2（模块名逐段 mangle：ASCII 段原样保留点号、非 ASCII 段 base64）
    // 取址验证宏展开后的符号已编译链接（标准 BIU_FN 接口，layout.md §6.2）
    CHECK(BIU_MODULE_INIT_FN(foo_bar) != nullptr);
    CHECK(BIU_MODULE_MACRO_FN(foo_bar) != nullptr);
}

extern "C" biu_ptr BIU_MODULE_INIT_FN(foo_bar)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)ctx;
    (void)args;
    return callee; // 返回构造好的 module 对象（即 callee 本身），见 layout.md §6.2
}

extern "C" biu_ptr BIU_MODULE_MACRO_FN(foo_bar)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)ctx;
    (void)args;
    return callee; // 宏入口：callee 为已初始化 module，args 含指向编译器上下文的 biu_native
}
