// 单元测试：函数定义与闭包定义槽（docs/grammar/def.md + src/biu_rt/ops.h §13）
//
// 覆盖：
//   1. biu_native_new：裸指针 → biu_native；NULL → 置错
//   2. biu_func_new：函数描述对象 6 槽布局 / extendType / 函数对象 self 槽为空 /
//      定义处 closure 写入；各非法入参分支
//   3. biu_arg_at：取位置实参；NULL 元素 = builtin.None（合法）；越界 / 非元组 → 置错
//   4. biu_func_param：从 callee 描述对象读第 i 个参数的声明约束（普通 / 类型特化取 raw）
//   5. biu_callee_closure：函数对象 → 描述对象的 closure 槽（NULL = 无，不置错）
//   6. biu_closure_var_def：往 closure 已分配槽写 var_desc；const 标记 / 槽占用 / 越界
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdio>
#include <cstring>
#include <string>

#include "../src/biu_rt/call.h" // 完整 runtime_ctx 定义
#include "../src/biu_rt/ops.h"  // §13 五原语 + §7.1 closure 访问
#include "../src/biu_rt/type_sys.h"
#include "../src/biu_rt/bigint.h" // biu_int_from_i64（值载体）

extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    biu_bytes *mkBytes(GCState *state, const char *text)
    {
        const size_t len = std::strlen(text);
        biu_bytes *b = createGCBytes(state, /*pin=*/true, len);
        std::memcpy(b->value, text, len);
        return b;
    }

    // 一个可调用的 BIU_FN（返回 args 原样，便于验证函数指针确实被调用）
    biu_ptr passthrough(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        (void)callee;
        return args;
    }

    biu_ptr retNone(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        (void)callee;
        (void)args;
        return nullptr; // builtin.None
    }

    struct FuncFixture
    {
        GCState *state;
        biu_tuple *bottom;
        runtime_ctx ctx;
        biu_object *builtinMod;

        FuncFixture() : state(createGCState())
        {
            bottom = biu_frame_create(state, /*pin=*/true, 8);
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = bottom;
            loadBuiltin();
        }
        ~FuncFixture() { releaseGCState(state); }

        void loadBuiltin()
        {
            biu_object *mod = createGCObject(state, /*pin=*/true, nullptr, nullptr, 2);
            REQUIRE(mod != nullptr);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)mkBytes(state, "builtin"), FIELD_TAG_COMMON);
            biu_ptr r = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            REQUIRE(r == (biu_ptr)mod);
            REQUIRE(ctx.exception == nullptr);
            builtinMod = mod;
        }

        biu_ptr builtinVar(const char *name)
        {
            biu_ptr got = biu_builtin_var(&ctx, name);
            REQUIRE(got != nullptr);
            return got;
        }

        // 参数描述表：count 组 (名, 约束, 默认值工厂)
        biu_tuple *makeParams(size_t count, biu_ptr constraint)
        {
            biu_tuple *params = createGCTuple(state, /*pin=*/true, count * BIU_PARAM_STRIDE);
            for (size_t i = 0; i < count; ++i)
            {
                char name[16];
                std::snprintf(name, sizeof(name), "p%zu", i);
                params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(state, name);
                params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = constraint;
                params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = nullptr;
            }
            return params;
        }
    };
} // namespace

// ---------------------------------------------------------------------------
// 1. biu_native_new
// ---------------------------------------------------------------------------
TEST_CASE("Func.NativeNew", "[func]")
{
    FuncFixture f;

    biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&passthrough);
    REQUIRE(native != nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(((biu_object *)native)->head.type == GC_TYPE_NATIVE);
    CHECK(((biu_native *)native)->value == reinterpret_cast<uintptr_t>(&passthrough));

    // NULL 函数指针 → 置错 + NULL
    f.ctx.exception = nullptr;
    CHECK(biu_native_new(&f.ctx, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 2. biu_func_new：对象布局
// ---------------------------------------------------------------------------
TEST_CASE("Func.FuncNewLayout", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr name = (biu_ptr)mkBytes(f.state, "demo.f");
    biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&retNone);
    REQUIRE(native != nullptr);

    biu_tuple *args = f.makeParams(2, anyT);
    biu_ptr fnObj = biu_func_new(&f.ctx, name, /*spec_desc=*/nullptr, (biu_ptr)args, native, anyT,
                                 /*closure=*/nullptr);
    REQUIRE(fnObj != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    // 函数对象：BIU_FUNC_OBJ_SIZE 槽（self / Self 上下文均零初始化 = NULL）、
    // type → 函数描述对象
    biu_object *obj = (biu_object *)fnObj;
    CHECK(obj->size == BIU_FUNC_OBJ_SIZE);
    CHECK(biu_slot_ptr(obj->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
    CHECK(biu_slot_ptr(obj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);

    biu_object *desc = (biu_object *)obj->type;
    REQUIRE(desc != nullptr);
    CHECK(desc->head.type == GC_TYPE_OBJECT);
    CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
    CHECK(desc->size == 6);
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_NAME_FIELD]) == name);
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_CLOSURE_FIELD]) == nullptr); // 非成员函数：定义处无 closure
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_SPEC_DESC_FIELD]) == nullptr); // 非泛型
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_PTR_FIELD]) == native);
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD]) == anyT);
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]) == (biu_ptr)args);
}

TEST_CASE("Func.FuncNewWithClosure", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr name = (biu_ptr)mkBytes(f.state, "demo.g");
    biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&retNone);
    REQUIRE(native != nullptr);

    // 定义处 closure = 一个真实的 closure 元组
    biu_ptr closure = biu_frame_open_closure(&f.ctx, (biu_ptr)f.bottom, /*parent=*/nullptr, 1);
    REQUIRE(closure != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr fnObj = biu_func_new(&f.ctx, name, nullptr, nullptr, native, anyT, closure);
    REQUIRE(fnObj != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(biu_slot_ptr(((biu_object *)((biu_object *)fnObj)->type)->body[BIU_FUNC_CLOSURE_FIELD]) == closure);
}

TEST_CASE("Func.FuncNewRejectsBadInput", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr name = (biu_ptr)mkBytes(f.state, "demo.bad");
    biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&retNone);
    REQUIRE(native != nullptr);
    biu_tuple *args = f.makeParams(1, anyT);

    // 函数名不是 biu_bytes
    f.ctx.exception = nullptr;
    CHECK(biu_func_new(&f.ctx, (biu_ptr)args, nullptr, (biu_ptr)args, native, anyT, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 描述表不是元组
    f.ctx.exception = nullptr;
    CHECK(biu_func_new(&f.ctx, name, name, (biu_ptr)args, native, anyT, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 描述表长度不是 stride 的整数倍
    f.ctx.exception = nullptr;
    biu_tuple *badTable = createGCTuple(f.state, /*pin=*/true, 4);
    CHECK(biu_func_new(&f.ctx, name, nullptr, (biu_ptr)badTable, native, anyT, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 函数指针缺失 / 不是 biu_native
    f.ctx.exception = nullptr;
    CHECK(biu_func_new(&f.ctx, name, nullptr, (biu_ptr)args, nullptr, anyT, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_func_new(&f.ctx, name, nullptr, (biu_ptr)args, (biu_ptr)args, anyT, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 返回值约束不是类型对象
    f.ctx.exception = nullptr;
    CHECK(biu_func_new(&f.ctx, name, nullptr, (biu_ptr)args, native, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 3. biu_arg_at
// ---------------------------------------------------------------------------
TEST_CASE("Func.ArgAt", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr i1 = biu_int_from_i64(&f.ctx, 11);
    REQUIRE(i1 != nullptr);
    biu_ptr i2 = biu_int_from_i64(&f.ctx, 22);
    REQUIRE(i2 != nullptr);

    biu_tuple *args = createGCTuple(f.state, /*pin=*/true, 3);
    args->value[0] = i1;
    args->value[1] = i2;
    args->value[2] = nullptr; // 显式 builtin.None
    (void)anyT;

    CHECK(biu_arg_at(&f.ctx, (biu_ptr)args, 0) == i1);
    CHECK(biu_arg_at(&f.ctx, (biu_ptr)args, 1) == i2);
    CHECK(biu_arg_at(&f.ctx, (biu_ptr)args, 2) == nullptr); // None 是合法值
    CHECK(f.ctx.exception == nullptr);

    // 越界
    f.ctx.exception = nullptr;
    CHECK(biu_arg_at(&f.ctx, (biu_ptr)args, 3) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_arg_at(&f.ctx, (biu_ptr)args, -1) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非元组
    f.ctx.exception = nullptr;
    CHECK(biu_arg_at(&f.ctx, i1, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 4. biu_func_param
// ---------------------------------------------------------------------------
TEST_CASE("Func.FuncParam", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr intT = f.builtinVar("Int");
    biu_ptr name = (biu_ptr)mkBytes(f.state, "demo.p");
    biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&retNone);
    REQUIRE(native != nullptr);

    // 参数表：p0 → Int、p1 → Any
    biu_tuple *args = createGCTuple(f.state, /*pin=*/true, 2 * BIU_PARAM_STRIDE);
    args->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "p0");
    args->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = intT;
    args->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "p1");
    args->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyT;

    biu_ptr fnObj = biu_func_new(&f.ctx, name, nullptr, (biu_ptr)args, native, anyT, nullptr);
    REQUIRE(fnObj != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    CHECK(biu_func_param(&f.ctx, fnObj, 0) == intT);
    CHECK(biu_func_param(&f.ctx, fnObj, 1) == anyT);
    CHECK(f.ctx.exception == nullptr);

    // 越界 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_func_param(&f.ctx, fnObj, 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非函数对象（用 builtin 的 Int 类型对象）→ 置错
    f.ctx.exception = nullptr;
    CHECK(biu_func_param(&f.ctx, intT, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 无参数表的函数对象 → 置错
    biu_ptr bare = biu_func_new(&f.ctx, name, nullptr, nullptr, native, anyT, nullptr);
    REQUIRE(bare != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_func_param(&f.ctx, bare, 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// Self 上下文解析（docs/runtime/call.md §4.1 / ops.h §13）：
// 参数表里的裸 Self（无名 type_var）按 callee 的 body[1]（类方法 = 所属 class）解析；
// env 传 NULL → 其它类型原样返回。
TEST_CASE("Func.FuncParamSelfContext", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr name = (biu_ptr)mkBytes(f.state, "demo.p_self");
    biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&retNone);
    REQUIRE(native != nullptr);

    // 裸 Self：不带名字的 type_var
    biu_object *selfVar = createGCObject(f.state, /*pin=*/true, f.builtinVar("TypeVar"), nullptr, 1);
    REQUIRE(selfVar != nullptr);
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;

    // 所属 class（仅需 extendType 结构；Self 解析结果为该对象）
    biu_object *cls = createGCObject(f.state, /*pin=*/true, nullptr, nullptr, 0);
    REQUIRE(cls != nullptr);
    cls->extendType = BIU_CLASS_EXTEND_TYPE;

    biu_tuple *args = createGCTuple(f.state, /*pin=*/true, 2 * BIU_PARAM_STRIDE);
    args->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "v");
    args->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = (biu_ptr)selfVar;
    args->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "w");
    args->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyT;

    biu_ptr fnObj = biu_func_new(&f.ctx, name, nullptr, (biu_ptr)args, native, anyT, nullptr);
    REQUIRE(fnObj != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    // 无 Self 上下文 → 裸 Self 原样返回（既有失败路径）
    CHECK(biu_func_param(&f.ctx, fnObj, 0) == (biu_ptr)selfVar);
    CHECK(biu_func_param(&f.ctx, fnObj, 1) == anyT);

    // body[1] = class → 裸 Self 解析为该 class；其它约束仍原样
    biu_func_obj_bind_self_type(&f.ctx, fnObj, (biu_ptr)cls);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(biu_func_param(&f.ctx, fnObj, 0) == (biu_ptr)cls);
    CHECK(biu_func_param(&f.ctx, fnObj, 1) == anyT);

    // body[0] = 实例 → 从实例推导其 class
    biu_object *inst = createGCObject(f.state, /*pin=*/true, (biu_ptr)cls, nullptr, 0);
    REQUIRE(inst != nullptr);
    f.ctx.exception = nullptr;
    biu_func_obj_bind_self_type(&f.ctx, fnObj, nullptr); // 清 Self 上下文
    REQUIRE(f.ctx.exception == nullptr);
    biu_func_obj_bind_self(&f.ctx, fnObj, (biu_ptr)inst);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(biu_func_param(&f.ctx, fnObj, 0) == (biu_ptr)cls);
}

// ---------------------------------------------------------------------------
// 5. biu_callee_closure 对函数对象
// ---------------------------------------------------------------------------
TEST_CASE("Func.CalleeClosureOfFunctionObject", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr name = (biu_ptr)mkBytes(f.state, "demo.c");
    biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&retNone);
    REQUIRE(native != nullptr);

    // 定义处无 closure：返回 NULL 且**不置错**
    biu_ptr plain = biu_func_new(&f.ctx, name, nullptr, nullptr, native, anyT, nullptr);
    REQUIRE(plain != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_callee_closure(&f.ctx, plain) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 定义处有 closure：原样返回
    biu_ptr closure = biu_frame_open_closure(&f.ctx, (biu_ptr)f.bottom, /*parent=*/nullptr, 2);
    REQUIRE(closure != nullptr);
    biu_ptr nested = biu_func_new(&f.ctx, name, nullptr, nullptr, native, anyT, closure);
    REQUIRE(nested != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_callee_closure(&f.ctx, nested) == closure);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// 6. biu_closure_var_def
// ---------------------------------------------------------------------------
TEST_CASE("Func.ClosureVarDef", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr value = biu_int_from_i64(&f.ctx, 7);
    REQUIRE(value != nullptr);

    biu_ptr closure = biu_frame_open_closure(&f.ctx, (biu_ptr)f.bottom, /*parent=*/nullptr, 2);
    REQUIRE(closure != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    // 正常写入 → 可经 biu_closure_var_at 读回
    REQUIRE(biu_closure_var_def(&f.ctx, closure, 0, (biu_ptr)mkBytes(f.state, "x"), anyT, value,
                                /*isConst=*/false));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_closure_var_at(&f.ctx, closure, 0) == value);

    // 同一槽再定义一个 → 置错
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_def(&f.ctx, closure, 0, (biu_ptr)mkBytes(f.state, "y"), anyT, value, false));
    CHECK(f.ctx.exception != nullptr);

    // 越界 → 置错
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_def(&f.ctx, closure, 2, (biu_ptr)mkBytes(f.state, "z"), anyT, value, false));
    CHECK(f.ctx.exception != nullptr);

    // 名字不是 biu_bytes → 置错
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_def(&f.ctx, closure, 1, value, anyT, value, false));
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Func.ClosureVarDefConstIsReadOnly", "[func]")
{
    FuncFixture f;
    biu_ptr anyT = f.builtinVar("Any");
    biu_ptr value = biu_int_from_i64(&f.ctx, 1);
    biu_ptr other = biu_int_from_i64(&f.ctx, 2);
    REQUIRE(value != nullptr);
    REQUIRE(other != nullptr);

    biu_ptr closure = biu_frame_open_closure(&f.ctx, (biu_ptr)f.bottom, /*parent=*/nullptr, 1);
    REQUIRE(closure != nullptr);

    REQUIRE(biu_closure_var_def(&f.ctx, closure, 0, (biu_ptr)mkBytes(f.state, "k"), anyT, value,
                                /*isConst=*/true));
    REQUIRE(f.ctx.exception == nullptr);

    // const 变量：写被拒绝（值槽带 FIELD_TAG_CONST）
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_set(&f.ctx, closure, 0, other));
    CHECK(f.ctx.exception != nullptr);
    // 原值不变
    f.ctx.exception = nullptr;
    CHECK(biu_closure_var_at(&f.ctx, closure, 0) == value);
}

TEST_CASE("Func.ClosureVarDefChecksConstraint", "[func]")
{
    FuncFixture f;
    biu_ptr intT = f.builtinVar("Int");
    biu_ptr boolT = f.builtinVar("Bool");
    biu_ptr value = biu_int_from_i64(&f.ctx, 3);
    REQUIRE(value != nullptr);

    biu_ptr closure = biu_frame_open_closure(&f.ctx, (biu_ptr)f.bottom, /*parent=*/nullptr, 1);
    REQUIRE(closure != nullptr);

    // 值与约束不符（Int 值 + Bool 约束）→ 置错
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_closure_var_def(&f.ctx, closure, 0, (biu_ptr)mkBytes(f.state, "v"), boolT, value, false));
    CHECK(f.ctx.exception != nullptr);
}
