// 单元测试：运行期异常状态与 builtin.Exception（docs/runtime/exception.md）

#include <catch2/catch_all.hpp>

#include <cstring>

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/exception.h"
#include "../src/biu_rt/ops.h"
#include "../src/biu_rt/str.h"
#include "../src/biu_rt/type_sys.h"

extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    struct ExceptionFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *mod;

        ExceptionFixture()
            : state(createGCState()),
              frame(biu_frame_create(state, true, BIU_FRAME_VAR_BASE)),
              ctx(),
              mod(nullptr)
        {
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = frame;
            mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
        }
        ~ExceptionFixture() { releaseGCState(state); }
        biu_ptr keep(biu_ptr p)
        {
            if (p != nullptr)
                pinGCItem(state, p);
            return p;
        }
        biu_ptr intVal(int64_t v) { return keep(biu_int_from_i64(&ctx, v)); }
    };
} // namespace

TEST_CASE("Exception.Class", "[Exception]")
{
    ExceptionFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr cls = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_EXCEPTION);
    REQUIRE(cls != nullptr);
    CHECK(((biu_object *)cls)->extendType == BIU_CLASS_EXTEND_TYPE);
    biu_ptr inst = f.keep(biu_new(&f.ctx, cls, (biu_ptr)f.state->emptyTuple, nullptr));
    REQUIRE(inst != nullptr);
    // message 默认空 Str；trace 默认 None
    biu_ptr msg = biu_slot_ptr(((biu_object *)inst)->body[0]);
    REQUIRE(msg != nullptr);
    const biu_bytes *mb = biu_str_impl_of(&f.ctx, msg);
    REQUIRE(mb != nullptr);
    CHECK(mb->size == 0);
    CHECK(biu_slot_ptr(((biu_object *)inst)->body[1]) == nullptr);
}

TEST_CASE("Exception.RaiseTake", "[Exception]")
{
    ExceptionFixture f;
    biu_ptr ex = f.intVal(7);
    f.ctx.entryDepth = 1;
    biu_exception_raise(&f.ctx, ex, "test.biu", 3, 5);
    CHECK(biu_exception_pending(&f.ctx));
    CHECK(biu_exception_current(&f.ctx) == ex);
    CHECK(biu_exception_trace(&f.ctx) != nullptr);
    CHECK(biu_exception_take(&f.ctx) == ex);
    CHECK(!biu_exception_pending(&f.ctx));
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Exception.Legacy", "[Exception]")
{
    ExceptionFixture f;
    f.ctx.entryDepth = 1;
    biu_exception_set_legacy(&f.ctx);
    CHECK(biu_exception_pending(&f.ctx));
    biu_ptr ex = biu_exception_current(&f.ctx);
    REQUIRE(ex != nullptr);
    CHECK(biu_obj_is_type(&f.ctx, ex, biu_builtin_var_at(&f.ctx, BIU_BUILTIN_EXCEPTION)));
    biu_exception_take(&f.ctx);
    CHECK(!biu_exception_pending(&f.ctx));
}

namespace
{
    biu_ptr raisingInit(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)args;
        biu_ptr ex = biu_int_from_i64(ctx, 9);
        biu_exception_raise(ctx, ex, "imported.biu", 1, 1);
        // 被导入 init 即使调用入口边界，也不能清空异常（entryDepth > 0）。
        biu_exception_entry_boundary(ctx);
        return callee;
    }
} // namespace

TEST_CASE("Exception.ImportDepth", "[Exception]")
{
    ExceptionFixture f;
    // 合法的 biu_bytes 模块名
    biu_bytes *b = createGCBytes(f.state, true, 4);
    memcpy(b->value, "imp", 3);
    biu_ptr imported = biu_import(&f.ctx, nullptr, b, raisingInit);
    CHECK(imported == nullptr);
    CHECK(biu_exception_pending(&f.ctx));
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_exception_take(&f.ctx) != nullptr);
}

TEST_CASE("Exception.LegacyErrorPath", "[Exception]")
{
    ExceptionFixture f;
    biu_bytes *key = createGCBytes(f.state, true, 1);
    key->value[0] = 'k';
    biu_ptr keyPtr = (biu_ptr)key;
    // 旧路径：hash map 没有 class 元表，按名 get 失败 → 直接写入 exception。
    CHECK(biu_get(&f.ctx, (biu_ptr)f.ctx.moduleCache, key) == nullptr);
    REQUIRE(biu_exception_pending(&f.ctx));
    biu_ptr ex = biu_exception_current(&f.ctx);
    REQUIRE(ex != nullptr);
    CHECK(biu_obj_is_type(&f.ctx, ex, biu_builtin_var_at(&f.ctx, BIU_BUILTIN_EXCEPTION)));

    // 粘性：成功的一般 ops 调用不清除已有异常。
    biu_ptr same = biu_exception_current(&f.ctx);
    biu_bytes *b = biu_bytes_new(&f.ctx, "x", 1, false);
    REQUIRE(b != nullptr);
    CHECK(biu_exception_current(&f.ctx) == same);
    CHECK(f.ctx.exception == same);

    // 第二次旧错误不覆盖已有异常。
    CHECK(biu_get(&f.ctx, (biu_ptr)f.ctx.moduleCache, key) == nullptr);
    CHECK(biu_exception_current(&f.ctx) == same);

    // GC 根：异常挂起期间两轮 GC，对象与 trace 仍有效。
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_exception_pending(&f.ctx));
    CHECK(biu_exception_current(&f.ctx) == same);
    CHECK(biu_obj_is_type(&f.ctx, same, biu_builtin_var_at(&f.ctx, BIU_BUILTIN_EXCEPTION)));

    biu_exception_clear(&f.ctx);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Exception.TraceGC", "[Exception]")
{
    ExceptionFixture f;
    biu_ptr ex = f.intVal(11);
    f.ctx.entryDepth = 1;
    biu_exception_raise(&f.ctx, ex, "trace.biu", 7, 9);
    biu_ptr trace = biu_exception_trace(&f.ctx);
    REQUIRE(trace != nullptr);
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_exception_current(&f.ctx) == ex);
    CHECK(biu_exception_trace(&f.ctx) == trace);
    biu_tuple *t = (biu_tuple *)trace;
    REQUIRE(t->size == 4);
    biu_ptr file = biu_slot_ptr(t->value[0]);
    REQUIRE(file != nullptr);
    CHECK(biu_str_impl_of(&f.ctx, file) != nullptr);
    biu_exception_clear(&f.ctx);
}

TEST_CASE("Exception.SuspendNoPending", "[Exception]")
{
    ExceptionFixture f;
    CHECK(biu_exception_suspend(&f.ctx) == nullptr);
    CHECK(!biu_exception_pending(&f.ctx));
    CHECK(f.ctx.entryDepth == 0);
}

TEST_CASE("Exception.SuspendResume", "[Exception]")
{
    ExceptionFixture f;
    biu_ptr ex = f.intVal(21);
    f.ctx.entryDepth = 1;
    biu_exception_raise(&f.ctx, ex, "suspend.biu", 2, 4);
    biu_ptr trace = biu_exception_trace(&f.ctx);
    REQUIRE(trace != nullptr);

    biu_ptr saved = f.keep(biu_exception_suspend(&f.ctx));
    REQUIRE(saved != nullptr);
    CHECK(!biu_exception_pending(&f.ctx));
    CHECK(f.ctx.exceptionTrace == nullptr);

    // suspend 返回的句柄由调用方挂根（f.keep）后，跨 GC 仍保持异常与 trace。
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(!biu_exception_pending(&f.ctx));
    biu_exception_resume(&f.ctx, saved);
    CHECK(biu_exception_pending(&f.ctx));
    CHECK(biu_exception_current(&f.ctx) == ex);
    CHECK(biu_exception_trace(&f.ctx) == trace);

    biu_exception_clear(&f.ctx);
}

TEST_CASE("Exception.SuspendNewExceptionWins", "[Exception]")
{
    ExceptionFixture f;
    biu_ptr original = f.intVal(22);
    biu_ptr newer = f.intVal(23);
    f.ctx.entryDepth = 1;
    biu_exception_raise(&f.ctx, original, "original.biu", 1, 1);
    biu_ptr saved = f.keep(biu_exception_suspend(&f.ctx));
    REQUIRE(saved != nullptr);

    biu_exception_raise(&f.ctx, newer, "newer.biu", 5, 6);
    biu_ptr newerTrace = biu_exception_trace(&f.ctx);
    REQUIRE(newerTrace != nullptr);
    biu_exception_resume(&f.ctx, saved);
    CHECK(biu_exception_current(&f.ctx) == newer);
    CHECK(biu_exception_trace(&f.ctx) == newerTrace);

    biu_exception_clear(&f.ctx);
}

TEST_CASE("Exception.SuspendBootstrapMarker", "[Exception]")
{
    GCState *state = createGCState();
    biu_tuple *frame = biu_frame_create(state, true, BIU_FRAME_VAR_BASE);
    runtime_ctx ctx;
    biu_runtime_ctx_init(&ctx, state);
    ctx.callerFrame = frame;

    // 尚无 builtin.Exception 可用时，旧错误路径只能留下内部 bootstrap 标记。
    biu_exception_set_legacy(&ctx);
    REQUIRE(ctx.exception != nullptr);

    // 之后才完成 builtin 初始化；suspend 必须先把标记物化为真实异常对象，再保存。
    biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
    mod->extendType = BIU_MODULE_EXTEND_TYPE;
    BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);

    biu_ptr saved = biu_exception_suspend(&ctx);
    REQUIRE(saved != nullptr);
    CHECK(!biu_exception_pending(&ctx));
    pinGCItem(state, saved);
    GCCollect(state, nullptr);
    GCCollect(state, nullptr);
    biu_exception_resume(&ctx, saved);
    CHECK(biu_exception_pending(&ctx));
    biu_ptr current = biu_exception_current(&ctx);
    REQUIRE(current != nullptr);
    CHECK(biu_obj_is_type(&ctx, current,
                          biu_builtin_var_at(&ctx, BIU_BUILTIN_EXCEPTION)));
    biu_exception_clear(&ctx);
    releaseGCState(state);
}
