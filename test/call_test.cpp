// 单元测试：biu_rt 函数调用协议（src/biu_rt/call.h + call.c）
//
// 测试基准（oracle）：docs/runtime/call.md
//   - BIU_FN 标准接口：biu_ptr (*BIU_FN)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
//   - biu_call 辅助函数：位置填充（不越界）→ 命名填充（不覆盖）→ 默认值工厂补齐；
//     每个参数按参数描述做类型检查（约束槽经 biu_slot_ptr 读取：NULL = builtin.None
//     严格约束，仅 NULL 实参通过；无约束显式写 Any；经 biu_obj_is_type 判定，
//     见 docs/type_sys.md §16.1）；特化调用（env 非空）约束先经
//     biu_resolve_param_constraint 惰性消解；
//     最终参数对象自装配开始挂载于 callerFrame->value[BIU_FRAME_ARGS]，装配与调用期间全程可被 GC 标记；
//   - 函数对象 = biu_object（type→函数描述对象；body[0]=self）；函数对象不属于类型系统
//     （docs/runtime/layout.md §5.1）；函数描述对象 / 参数描述对象布局见
//     docs/type_sys.md §2 / §4（函数描述对象 body[0]=biu_bytes 完整类型名、body[1]=closure、
//     body[2]=类型特化参数描述（NULL=无）、body[3]=biu_native 函数指针、body[4]=返回值类型、
//     body[5]=参数描述对象；参数描述对象 = biu_tuple，value 长度 3 的倍数）。
//   - 虚拟栈帧的创建/挂链/复位由被调用方（BIU_FN）实现；临时 callee/self 的挂载由调用方实现。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <vector>

#include "../src/biu_rt/call.h"
#include "../src/biu_rt/bigint.h"  // biu_int_from_i64 / biu_int_impl_of（返回值约束校验用例）
#include "../src/biu_rt/hash_map.h" // biu_hash_map_size（Call.CtxInit 用例断言）

namespace
{
    // 被调用方记录：callee/args/挂载值/返回值与调用次数；默认值工厂的记录（factoryMounted = 装配期帧挂载值）
    struct CallRecord
    {
        biu_ptr callee = nullptr;
        biu_ptr args = nullptr;
        biu_ptr mounted = nullptr; // 调用期间 callerFrame->value[BIU_FRAME_ARGS]
        biu_ptr linked = nullptr;  // 调用期间 callerFrame->value[BIU_FRAME_NEXT]
        int calls = 0;
        int factoryCalls = 0;
        biu_ptr factoryArgs = nullptr;
        biu_ptr factoryMounted = nullptr; // 装配期（默认值工厂执行期间）帧挂载的 final
    };
    CallRecord *g_record = nullptr;

    // 普通测试函数：记录调用信息，返回一个新 native 对象（验证返回值透传）
    static biu_ptr testFn(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        if (g_record != nullptr)
        {
            g_record->calls++;
            g_record->callee = callee;
            g_record->args = args;
            g_record->mounted = ctx->callerFrame->value[BIU_FRAME_ARGS];
        }
        return (biu_ptr)createGCNative(ctx->state, false, 42);
    }

    // 默认值工厂：以 (ctx, NULL, args=emptyTuple) 调用（协议要求 args 非 NULL 空元组）
    static biu_ptr defaultFactory(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        if (g_record != nullptr)
        {
            g_record->factoryCalls++;
            g_record->factoryArgs = args;
        }
        return (biu_ptr)createGCNative(ctx->state, false, 4242);
    }

    // 装配期间执行两次 GCCollect 的默认值工厂：验证 final 中其余「未填」槽位的
    // 全 F 哨兵（BIU_PTR_UNFILLED）在标记阶段被 GC_TYPE_TUPLE 分支显式跳过
    // （gc_mark_step）、不被解引用。
    static biu_ptr gcingFactory(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        GCCollect(ctx->state, nullptr);
        GCCollect(ctx->state, nullptr);
        if (g_record != nullptr)
        {
            g_record->factoryCalls++;
            g_record->factoryArgs = args;
            // 装配期观测：两次 GC 后帧仍持有 final（自步骤 4 起挂载，经受住回收）
            g_record->factoryMounted = ctx->callerFrame->value[BIU_FRAME_ARGS];
        }
        return (biu_ptr)createGCNative(ctx->state, false, 7);
    }

    // 中途执行两次 GCCollect 的函数：验证调用期间 args（经 value[2]）与
    // 挂载于调用方帧 var 槽的临时 callee/self 可被 GC 标记、不被回收。
    static biu_ptr gcingFn(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        GCCollect(ctx->state, nullptr);
        GCCollect(ctx->state, nullptr);
        if (g_record != nullptr)
        {
            g_record->calls++;
            g_record->callee = callee;
            g_record->args = args;
            g_record->mounted = ctx->callerFrame->value[BIU_FRAME_ARGS];
        }
        return nullptr;
    }

    // 被调用方职责演示：入口创建自己的虚拟栈帧并挂链，出口断链复位 NULL
    static biu_ptr frameFn(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        if (g_record != nullptr)
        {
            biu_tuple *myFrame = biu_frame_create(ctx->state, false, 4);
            biu_frame_link(ctx->callerFrame, myFrame);
            g_record->calls++;
            g_record->callee = callee;
            g_record->args = args;
            g_record->mounted = ctx->callerFrame->value[BIU_FRAME_ARGS];
            g_record->linked = ctx->callerFrame->value[BIU_FRAME_NEXT]; // == myFrame
            biu_frame_unlink(ctx->callerFrame);
        }
        return (biu_ptr)createGCNative(ctx->state, false, 8);
    }

    // 工具：按文本构造 biu_bytes（pin 固定）
    biu_bytes *makeBytes(GCState *state, const char *text)
    {
        size_t len = strlen(text);
        biu_bytes *b = createGCBytes(state, true, len);
        memcpy(b->value, text, len);
        return b;
    }

    // 工具：构造参数描述对象（biu_tuple，value 长度 3 * 参数数）。
    // 参数名 → biu_bytes；类型描述：NULL = builtin.None（严格约束），无约束显式用 Any；
    // 默认值工厂 → biu_native 或 NULL。
    biu_tuple *makeParamDesc(GCState *state, const std::vector<const char *> &names,
                             const std::vector<biu_ptr> &types,
                             const std::vector<biu_ptr> &factories)
    {
        size_t n = names.size();
        biu_tuple *pd = createGCTuple(state, true, n * 3);
        for (size_t i = 0; i < n; ++i)
        {
            pd->value[i * 3] = (biu_ptr)makeBytes(state, names[i]);
            pd->value[i * 3 + 1] = types[i]; // 类型约束槽（NULL = None 严格；无约束 = Any）
            pd->value[i * 3 + 2] = factories[i];
        }
        return pd;
    }

    // 工具：构造函数描述对象（biu_object；type→builtinFunc；布局见 docs/type_sys.md §2：
    // body[0]=biu_bytes 完整类型名、body[1]=closure（NULL）、body[2]=类型特化参数描述
    // （specDesc，默认 NULL）、body[3]=biu_native 函数指针、body[4]=返回值类型、
    // body[5]=参数描述对象）
    //
    // body[4] 必须由构造方显式声明（docs/runtime/call.md §4 第 9 步）：调用协议在返回点
    // 用「消解 → biu_obj_is_type」校验返回值，而 NULL 表示**严格 builtin.None**。本文件的
    // 夹具不关心返回类型 → 统一传 builtin.Any（传 NULL 会把「无约束」误表达成「必须是 None」）。
    biu_object *makeDescriptor(GCState *state, BIU_FN fn, biu_ptr builtinFunc, biu_tuple *paramDesc,
                               biu_ptr specDesc = nullptr, biu_ptr retDesc = nullptr)
    {
        biu_object *desc = createGCObject(state, true, builtinFunc, nullptr, 6);
        desc->extendType = BIU_FUNC_EXTEND_TYPE; // 函数描述对象是类型（extendType ≠ 0，见 type_sys.md §2）
        object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)makeBytes(state, "testFn"), FIELD_TAG_COMMON);
        // body[1] closure：本阶段留空（NULL）
        object_set_field(desc, BIU_FUNC_SPEC_DESC_FIELD, specDesc, FIELD_TAG_COMMON);
        biu_native *nativeFn = createGCNative(state, true, reinterpret_cast<uintptr_t>(fn));
        object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)nativeFn, FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_RET_FIELD, retDesc, FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)paramDesc, FIELD_TAG_COMMON);
        return desc;
    }

    // 工具：构造函数对象（biu_object；type→函数描述对象；body[0]=self，body[1]=Self
    // 上下文来源；二者可为 NULL）
    biu_object *makeFunction(GCState *state, biu_object *desc, biu_ptr self,
                             biu_ptr selfType = nullptr, bool pin = true)
    {
        biu_object *fn = createGCObject(state, pin, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
        if (self != nullptr)
        {
            object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, self, FIELD_TAG_COMMON);
        }
        if (selfType != nullptr)
        {
            object_set_field(fn, BIU_FUNC_OBJ_SELF_TYPE_FIELD, selfType, FIELD_TAG_COMMON);
        }
        return fn;
    }

    // RAII 夹具：独立 GCState + pin 固定底部帧 + runtime_ctx
    // （builtin 锚点经 ctx->builtins = 合成 builtin module 对象按名解析，builtin.md §4；
    // 无约束参数类型槽统一用 Any）
    struct CallTestFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        CallRecord record;
        biu_object *any;          // builtin.Any（class 元类型对象；无约束参数的类型槽）
        biu_object *typeSpecType; // builtin.TypeSpec（class 元类型对象；biu_type_spec 锚点）

        CallTestFixture()
            : state(createGCState()),
              frame(biu_frame_create(state, true, 8)),
              ctx()
        {
            biu_runtime_ctx_init(&ctx, state); // 清零 + 分配 vtableCache（本文件不消费，卫生性）
            ctx.callerFrame = frame;

            // builtin.Class：自身也是 class（type → 自身）；Any/TypeSpec 为其实例
            biu_object *classType = createGCObject(state, true, nullptr, nullptr, 0);
            classType->extendType = BIU_CLASS_EXTEND_TYPE;
            classType->type = (biu_ptr)classType;
            auto makeMeta = [this, classType]() {
                biu_object *o = createGCObject(state, true, (biu_ptr)classType, nullptr, 0);
                o->extendType = BIU_CLASS_EXTEND_TYPE;
                return o;
            };
            any = makeMeta();
            typeSpecType = makeMeta();

            // builtin 锚点经合成 module 对象（builtin.md §4）：ctx->builtins = module 对象，
            // 判定函数经其 closure 变量环境按名解析锚点（Any / TypeSpec）。
            // （ctx->builtins 是普通指针字段，GC 不追踪——module 对象 pin=true 保持存活）
            biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(state, "builtin"), FIELD_TAG_COMMON);
            // closure 布局（layout.md §4）：[0] = 父 closure，变量从 BIU_CLOSURE_VAR_BASE 起
            biu_tuple *vars = createGCTuple(state, true, 2 + BIU_CLOSURE_VAR_BASE);
            for (size_t i = 0; i < 2; ++i)
            {
                biu_tuple *vd = biu_var_create(state, true); // 恒 3 槽（layout.md §4）
                vd->value[BIU_VAR_NAME_FIELD] = (biu_ptr)makeBytes(state, i == 0 ? "Any" : "TypeSpec");
                vd->value[BIU_VAR_VALUE_FIELD] = i == 0 ? (biu_ptr)any : (biu_ptr)typeSpecType;
                vars->value[BIU_CLOSURE_VAR_BASE + i] = (biu_ptr)vd;
            }
            object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)vars, FIELD_TAG_COMMON);
            ctx.builtins = (biu_ptr)mod;
            g_record = &record;
        }

        ~CallTestFixture()
        {
            g_record = nullptr;
            releaseGCState(state);
        }
    };
} // namespace

// ---------------------------------------------------------------------------
// 运行时上下文初始化（docs/runtime/call.md §3）
// ---------------------------------------------------------------------------
TEST_CASE("Call.CtxInit", "[call]")
{
    // 正常初始化：清零 + 设置 state + 立即分配 vTable 缓存（pin=true 空 hash_map）
    GCState *state = createGCState();
    runtime_ctx ctx;
    biu_runtime_ctx_init(&ctx, state);
    CHECK(ctx.state == state);
    CHECK(ctx.callerFrame == nullptr);
    CHECK(ctx.builtins == nullptr);
    CHECK(ctx.exception == nullptr);
    REQUIRE(ctx.vtableCache != nullptr);
    CHECK(((biu_object *)ctx.vtableCache)->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(biu_hash_map_size(ctx.vtableCache) == 0);
    releaseGCState(state);

    // state 为 NULL → 无法分配，vtableCache 保持 NULL（vtable_get 降级不缓存）
    runtime_ctx ctx2;
    biu_runtime_ctx_init(&ctx2, nullptr);
    CHECK(ctx2.state == nullptr);
    CHECK(ctx2.callerFrame == nullptr);
    CHECK(ctx2.builtins == nullptr);
    CHECK(ctx2.exception == nullptr);
    CHECK(ctx2.vtableCache == nullptr);
}

// ---------------------------------------------------------------------------
// 函数对象 / 函数描述对象 / 参数描述对象：布局导航
// ---------------------------------------------------------------------------
TEST_CASE("Call.FunctionObjectLayout", "[call]")
{
    CallTestFixture f;
    biu_object *builtinFunc = createGCObject(f.state, true, nullptr, nullptr, 0); // builtin.Func 标记
    biu_tuple *paramDesc = makeParamDesc(f.state, {"a", "b"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, (biu_ptr)builtinFunc, paramDesc, nullptr, (biu_ptr)f.any);
    biu_object *self = createGCObject(f.state, true, nullptr, nullptr, 0);
    biu_object *callee = makeFunction(f.state, desc, (biu_ptr)self);

    // 函数对象：biu_object，type → 函数描述对象；body[0] = self
    CHECK(callee->head.type == GC_TYPE_OBJECT);
    CHECK(callee->type == (biu_ptr)desc);
    CHECK(biu_field_get_ptr(callee->body[BIU_FUNC_OBJ_SELF_FIELD]) == reinterpret_cast<uintptr_t>(self));

    // 函数描述对象：type → builtin.Func；6 槽布局（docs/type_sys.md §2）
    CHECK(desc->head.type == GC_TYPE_OBJECT);
    CHECK(desc->type == (biu_ptr)builtinFunc);
    CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
    // body[0] 完整类型名（biu_bytes）
    biu_bytes *fnName = reinterpret_cast<biu_bytes *>(biu_field_get_ptr(desc->body[BIU_FUNC_NAME_FIELD]));
    REQUIRE(fnName != nullptr);
    CHECK(fnName->head.type == GC_TYPE_BYTES);
    // body[1] closure：本阶段 NULL
    CHECK(biu_field_get_ptr(desc->body[BIU_FUNC_CLOSURE_FIELD]) == 0);
    // body[2] 类型特化参数描述：本阶段 NULL
    CHECK(biu_field_get_ptr(desc->body[BIU_FUNC_SPEC_DESC_FIELD]) == 0);
    // body[3] = biu_native 函数指针
    biu_native *nativeFn = reinterpret_cast<biu_native *>(biu_field_get_ptr(desc->body[BIU_FUNC_PTR_FIELD]));
    REQUIRE(nativeFn != nullptr);
    CHECK(nativeFn->head.type == GC_TYPE_NATIVE);
    CHECK(nativeFn->value == reinterpret_cast<uintptr_t>(testFn));
    // body[4] 返回值约束：由构造方**显式声明**（docs/runtime/call.md §4 第 9 步）。
    // 该槽为 NULL 时语义是「严格 builtin.None」，因此「不关心返回类型」必须写 Any，
    // 不能留空 —— 本夹具因此把它设为 Any。
    CHECK(biu_field_get_ptr(desc->body[BIU_FUNC_RET_FIELD]) == reinterpret_cast<uintptr_t>(f.any));
    // body[5] → 参数描述对象（biu_tuple，value 长度 3 的倍数）
    biu_tuple *pd = reinterpret_cast<biu_tuple *>(biu_field_get_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]));
    CHECK(pd == paramDesc);
    CHECK(paramDesc->head.type == GC_TYPE_TUPLE);
    CHECK(paramDesc->size == 6); // 2 参数 × 3
}

// ---------------------------------------------------------------------------
// biu_call：位置填充（无命名参数且数量恰合 → 复用 args，免分配）
// ---------------------------------------------------------------------------
TEST_CASE("Call.PositionalFill", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b", "c"}, {(biu_ptr)f.any, (biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr, nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_native *v0 = createGCNative(f.state, true, 10);
    biu_native *v1 = createGCNative(f.state, true, 20);
    biu_native *v2 = createGCNative(f.state, true, 30);
    biu_tuple *args = createGCTuple(f.state, true, 3);
    args->value[0] = (biu_ptr)v0;
    args->value[1] = (biu_ptr)v1;
    args->value[2] = (biu_ptr)v2;

    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(result->type == GC_TYPE_NATIVE);
    CHECK(((biu_native *)result)->value == 42); // 返回被调用函数的返回值
    CHECK(f.record.calls == 1);
    CHECK(f.record.callee == (biu_ptr)callee);
    CHECK(f.record.args == (biu_ptr)args); // kw==NULL && size==N → 复用（免分配）
    CHECK(f.record.mounted == (biu_ptr)args); // 调用期间 value[2] 持有 args（可被 GC 标记）
    CHECK(((biu_tuple *)f.record.args)->value[0] == (biu_ptr)v0);
    CHECK(((biu_tuple *)f.record.args)->value[1] == (biu_ptr)v1);
    CHECK(((biu_tuple *)f.record.args)->value[2] == (biu_ptr)v2);
    // 调用结束：value[2] 复位 NULL（不用时保持 NULL）
    CHECK(f.frame->value[BIU_FRAME_ARGS] == nullptr);
}

// ---------------------------------------------------------------------------
// 越界：位置参数数量超过参数描述 → 报错（可变参数→列表对象暂不支持）
// ---------------------------------------------------------------------------
TEST_CASE("Call.OutOfRangeError", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr}); // N=2
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 3); // 3 个位置参数 > 2
    args->value[0] = (biu_ptr)createGCNative(f.state, true, 1);
    args->value[1] = (biu_ptr)createGCNative(f.state, true, 2);
    args->value[2] = (biu_ptr)createGCNative(f.state, true, 3);

    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0); // 被调用函数未被调用
    CHECK(f.frame->value[BIU_FRAME_ARGS] == nullptr); // 装配失败后挂载复位（不悬挂遗弃 final）
}

// ---------------------------------------------------------------------------
// 命名填充：位置参数 + 命名参数按名落位
// ---------------------------------------------------------------------------
TEST_CASE("Call.NamedFill", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b", "c"}, {(biu_ptr)f.any, (biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr, nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_native *a0 = createGCNative(f.state, true, 10);
    biu_native *b0 = createGCNative(f.state, true, 20);
    biu_native *c0 = createGCNative(f.state, true, 30);
    biu_tuple *args = createGCTuple(f.state, true, 2);
    args->value[0] = (biu_ptr)a0;
    args->value[1] = (biu_ptr)b0;
    biu_tuple *kw = createGCTuple(f.state, true, 2); // 成对：(名字, 值)
    kw->value[0] = (biu_ptr)makeBytes(f.state, "c");
    kw->value[1] = (biu_ptr)c0;

    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, (biu_ptr)kw);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    CHECK(f.record.args != (biu_ptr)args); // kwargs 非 NULL → 新 tuple（N=3）
    CHECK(((biu_tuple *)f.record.args)->size == 3);
    CHECK(((biu_tuple *)f.record.args)->value[0] == (biu_ptr)a0);
    CHECK(((biu_tuple *)f.record.args)->value[1] == (biu_ptr)b0);
    CHECK(((biu_tuple *)f.record.args)->value[2] == (biu_ptr)c0); // 命名参数按名落位
}

// ---------------------------------------------------------------------------
// 未知名参数 → 报错（命名可变参数→字典对象暂不支持）
// ---------------------------------------------------------------------------
TEST_CASE("Call.UnknownNamedError", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 1);
    args->value[0] = (biu_ptr)createGCNative(f.state, true, 1);
    biu_tuple *kw = createGCTuple(f.state, true, 2);
    kw->value[0] = (biu_ptr)makeBytes(f.state, "zzz"); // 参数描述中不存在
    kw->value[1] = (biu_ptr)createGCNative(f.state, true, 9);

    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, (biu_ptr)kw) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0);
}

// ---------------------------------------------------------------------------
// 命名参数覆盖已填项 → 报错（不允许覆盖）
// ---------------------------------------------------------------------------
TEST_CASE("Call.NamedOverwriteError", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 2); // 位置参数已填 a、b
    args->value[0] = (biu_ptr)createGCNative(f.state, true, 1);
    args->value[1] = (biu_ptr)createGCNative(f.state, true, 2);
    biu_tuple *kw = createGCTuple(f.state, true, 2);
    kw->value[0] = (biu_ptr)makeBytes(f.state, "b"); // 试图覆盖已填的 b
    kw->value[1] = (biu_ptr)createGCNative(f.state, true, 9);

    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, (biu_ptr)kw) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0);
}

// ---------------------------------------------------------------------------
// 默认值：未填槽位由默认值工厂补齐；工厂以 (ctx, NULL, emptyTuple) 调用（args 非 NULL 空元组）
// ---------------------------------------------------------------------------
TEST_CASE("Call.Defaults", "[call]")
{
    CallTestFixture f;
    biu_native *facA = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(defaultFactory));
    biu_native *facB = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(defaultFactory));
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {(biu_ptr)facA, (biu_ptr)facB});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_native *a0 = createGCNative(f.state, true, 10);
    biu_tuple *args = createGCTuple(f.state, true, 1); // 只填 a
    args->value[0] = (biu_ptr)a0;

    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    CHECK(f.record.args != (biu_ptr)args); // size 1 < N=2 → 新 tuple
    CHECK(((biu_tuple *)f.record.args)->size == 2);
    CHECK(((biu_tuple *)f.record.args)->value[0] == (biu_ptr)a0); // 位置参数原样
    CHECK(((biu_native *)((biu_tuple *)f.record.args)->value[1])->head.type == GC_TYPE_NATIVE);
    CHECK(((biu_native *)((biu_tuple *)f.record.args)->value[1])->value == 4242); // 默认值工厂产物
    // 默认值工厂调用约定：args 非 NULL（协议要求），且为固定空 biu_tuple
    CHECK(f.record.factoryCalls == 1); // 仅未填的 b 触发
    CHECK(f.record.factoryArgs != nullptr);
    CHECK(f.record.factoryArgs == (biu_ptr)f.state->emptyTuple);
    CHECK(((biu_tuple *)f.record.factoryArgs)->size == 0);
}

// ---------------------------------------------------------------------------
// 默认值工厂装配期间执行 GC：final 中其余「未填」槽位的全 F 哨兵必须被
// 显式跳过（gc_mark_step 的 GC_TYPE_TUPLE 分支；否则标记阶段解引用
// 0xFF..FF 崩溃），且装配结果完整
// ---------------------------------------------------------------------------
TEST_CASE("Call.FactoryRunsGCWithUnfilledSlots", "[call]")
{
    CallTestFixture f;
    biu_native *facB = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(gcingFactory));
    biu_native *facC = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(defaultFactory));
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b", "c"}, {(biu_ptr)f.any, (biu_ptr)f.any, (biu_ptr)f.any},
                                  {(biu_ptr)nullptr, (biu_ptr)facB, (biu_ptr)facC});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_native *a0 = createGCNative(f.state, true, 10);
    biu_tuple *args = createGCTuple(f.state, true, 1); // 只填 a；b、c 槽位保持哨兵
    args->value[0] = (biu_ptr)a0;

    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    // 装配期间两次 GC 未破坏 final：a 原值 / b（gcingFactory 产物 7）/ c（defaultFactory 产物 4242）完整
    CHECK(f.record.args != (biu_ptr)args); // size 1 < N=3 → 新建 tuple（哨兵初始化路径）
    CHECK(((biu_tuple *)f.record.args)->size == 3);
    CHECK(((biu_tuple *)f.record.args)->value[0] == (biu_ptr)a0);
    CHECK(((biu_native *)((biu_tuple *)f.record.args)->value[1])->value == 7);
    CHECK(((biu_native *)((biu_tuple *)f.record.args)->value[2])->value == 4242);
    CHECK(f.record.factoryCalls == 2); // b、c 各一次
    CHECK(f.record.factoryArgs == (biu_ptr)f.state->emptyTuple);
    CHECK(f.record.factoryMounted != nullptr);        // 装配开始即挂载（本需求核心断言）
    CHECK(f.record.factoryMounted == f.record.args);  // 工厂执行期间帧持有 final
}

// ---------------------------------------------------------------------------
// 装配期帧挂载的存活守卫：final 自步骤 4 起挂载于 value[2]——未 pin 的默认值
// 工厂产物（b=4242）在后续工厂（c=gcingFactory）两次 GC 后仍存活（确定性回归：
// 修前 final 与 4242 于第二次回收，后续读写为 use-after-free UB，靠分配器侥幸通过）
// ---------------------------------------------------------------------------
TEST_CASE("Call.FactoryValuesSurviveLaterGC", "[call]")
{
    CallTestFixture f;
    biu_native *facB = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(defaultFactory));
    biu_native *facC = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(gcingFactory));
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b", "c"}, {(biu_ptr)f.any, (biu_ptr)f.any, (biu_ptr)f.any},
                                  {(biu_ptr)nullptr, (biu_ptr)facB, (biu_ptr)facC});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_native *a0 = createGCNative(f.state, true, 10);
    biu_tuple *args = createGCTuple(f.state, true, 1); // 只填 a；b、c 由默认值工厂补齐
    args->value[0] = (biu_ptr)a0;

    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    // 步骤 7 顺序：j=1 先写 b=4242（未 pin），随后 j=2 的 gcingFactory 执行两次 GC。
    // final 挂载于帧 → b 与 final 全程可达、不被回收；未挂载则第二次回收（UB）。
    CHECK(f.record.args != (biu_ptr)args); // size 1 < N=3 → 新建 tuple（哨兵初始化路径）
    CHECK(((biu_tuple *)f.record.args)->size == 3);
    CHECK(((biu_tuple *)f.record.args)->value[0] == (biu_ptr)a0);
    CHECK(((biu_native *)((biu_tuple *)f.record.args)->value[1])->value == 4242); // 未 pin 产物存活
    CHECK(((biu_native *)((biu_tuple *)f.record.args)->value[2])->value == 7);
    CHECK(f.record.factoryCalls == 2); // b、c 各一次
    CHECK(f.record.factoryArgs == (biu_ptr)f.state->emptyTuple);
    CHECK(f.record.factoryMounted == f.record.args); // 装配期帧持有 final（gcingFactory 内观测）
}

// ---------------------------------------------------------------------------
// 显式传 NULL（真实 NULL ≠ 哨兵）不触发默认值；未填槽位才由默认值工厂补齐
// ---------------------------------------------------------------------------
TEST_CASE("Call.ExplicitNullSkipsDefault", "[call]")
{
    CallTestFixture f;
    biu_native *facA = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(defaultFactory));
    biu_native *facB = createGCNative(f.state, true, reinterpret_cast<uintptr_t>(defaultFactory));
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {(biu_ptr)facA, (biu_ptr)facB});
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 1); // 只填 a，且显式传 NULL
    args->value[0] = nullptr;

    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    CHECK(f.record.args != (biu_ptr)args); // size 1 < N=2 → 新建 tuple（哨兵初始化路径）
    CHECK(((biu_tuple *)f.record.args)->size == 2);
    CHECK(((biu_tuple *)f.record.args)->value[0] == nullptr); // 显式 NULL 原样保留、不触发默认值
    CHECK(((biu_native *)((biu_tuple *)f.record.args)->value[1])->value == 4242); // 仅未填的 b 补齐
    CHECK(f.record.factoryCalls == 1); // 仅 b 触发默认值
}

// ---------------------------------------------------------------------------
// 缺少必需参数：未填槽位无默认值工厂 → 报错
// ---------------------------------------------------------------------------
TEST_CASE("Call.MissingRequiredError", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a", "b"}, {(biu_ptr)f.any, (biu_ptr)f.any}, {nullptr, nullptr}); // 无默认值工厂
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 1); // 只填 a
    args->value[0] = (biu_ptr)createGCNative(f.state, true, 1);

    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0);
}

// ---------------------------------------------------------------------------
// 类型检查：无约束参数（类型槽 = Any）→ 任意值通过
// ---------------------------------------------------------------------------
TEST_CASE("Call.TypeCheckUnconstrained", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr}); // 无约束 = Any
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 1);
    args->value[0] = (biu_ptr)createGCNative(f.state, true, 5);

    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
}

// ---------------------------------------------------------------------------
// 类型检查已接线：参数类型描述非 NULL → 经 biu_obj_is_type 真实判定
// （实例 → 其类通过；另一类实例 → 不匹配报错）
// ---------------------------------------------------------------------------
TEST_CASE("Call.TypeCheckEnforced", "[call]")
{
    CallTestFixture f;
    // 非注册 classType 标记：两个 class 对象共享同一标记（type → classMarker）
    biu_object *classMarker = createGCObject(f.state, true, nullptr, nullptr, 0);
    biu_object *classC = createGCObject(f.state, true, (biu_ptr)classMarker, nullptr, 0);
    classC->extendType = BIU_CLASS_EXTEND_TYPE; // 类型对象（class，经 extendType 分派识别）
    biu_object *classD = createGCObject(f.state, true, (biu_ptr)classMarker, nullptr, 0);
    classD->extendType = BIU_CLASS_EXTEND_TYPE;
    biu_object *instC = createGCObject(f.state, true, (biu_ptr)classC, nullptr, 0); // C 的实例
    biu_object *instD = createGCObject(f.state, true, (biu_ptr)classD, nullptr, 0); // D 的实例

    biu_tuple *pd = makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr});
    pd->value[BIU_PARAM_TYPE_OFF] = (biu_ptr)classC; // 参数类型描述 = class C
    biu_object *desc = makeDescriptor(f.state, testFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);

    // 值类型匹配（C 的实例）→ 通过（恒等：biu_type_is_type(C, C)）
    biu_tuple *argsOK = createGCTuple(f.state, true, 1);
    argsOK->value[0] = (biu_ptr)instC;
    biu_ptr r = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)argsOK, nullptr);
    REQUIRE(r != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);

    // 值类型不匹配（D 的实例）→ 装配失败
    f.record.calls = 0;
    f.ctx.exception = nullptr;
    biu_tuple *argsBad = createGCTuple(f.state, true, 1);
    argsBad->value[0] = (biu_ptr)instD;
    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)argsBad, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0);
}

// ---------------------------------------------------------------------------
// 类型特化函数调用：泛型函数描述对象（spec_desc 非空）须先经 biu_type_spec 特化；
// 特化后的函数描述对象（extendType = TYPE_SPEC）可调用——参数约束经特化实参
// 逐参数惰性消解（biu_resolve_param_constraint）后做类型检查
// ---------------------------------------------------------------------------
TEST_CASE("Call.TypeSpecializedSupported", "[call]")
{
    CallTestFixture f;

    // 类 X / Y：extendType = CLASS；实例经 type → 类（size 取 BIU_CLASS_MEMBERS_BASE，
    // 使基类链遍历读 body[4] 混入表时落在对象体内）
    biu_object *classMarker = createGCObject(f.state, true, nullptr, nullptr, 0);
    biu_object *classX = createGCObject(f.state, true, (biu_ptr)classMarker, nullptr, BIU_CLASS_MEMBERS_BASE);
    classX->extendType = BIU_CLASS_EXTEND_TYPE;
    biu_object *classY = createGCObject(f.state, true, (biu_ptr)classMarker, nullptr, BIU_CLASS_MEMBERS_BASE);
    classY->extendType = BIU_CLASS_EXTEND_TYPE;
    biu_object *instX = createGCObject(f.state, true, (biu_ptr)classX, nullptr, 0);
    biu_object *instY = createGCObject(f.state, true, (biu_ptr)classY, nullptr, 0);

    // 泛型函数描述对象 G{T}：spec_desc = [("T", Any, 无默认值)]；参数约束 = 占位符 T
    biu_object *tvT = createGCObject(f.state, true, (biu_ptr)classMarker, nullptr, 1);
    tvT->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
    object_set_field(tvT, BIU_TYPE_VAR_NAME_FIELD, (biu_ptr)makeBytes(f.state, "T"), FIELD_TAG_COMMON);
    biu_tuple *specDesc = makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr});
    biu_tuple *pd = makeParamDesc(f.state, {"a"}, {(biu_ptr)tvT}, {nullptr}); // 参数约束 = type_var T
    biu_object *gen = makeDescriptor(f.state, testFn, nullptr, pd, (biu_ptr)specDesc, (biu_ptr)f.any);
    biu_tuple *args = createGCTuple(f.state, true, 1);
    args->value[0] = (biu_ptr)instX;

    // 控制组：普通函数描述对象（spec_desc = NULL）→ 正常调用
    biu_tuple *pdPlain = makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *descPlain = makeDescriptor(f.state, testFn, nullptr, pdPlain, nullptr, (biu_ptr)f.any);
    biu_object *calleePlain = makeFunction(f.state, descPlain, nullptr);
    biu_ptr r0 = biu_call(&f.ctx, (biu_ptr)calleePlain, (biu_ptr)args, nullptr);
    REQUIRE(r0 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);

    // 泛型未特化（extendType = FUNC 且 spec_desc 非空）→ 报错，须先经 biu_type_spec
    f.record.calls = 0;
    f.ctx.exception = nullptr;
    biu_object *calleeGen = makeFunction(f.state, gen, nullptr);
    CHECK(biu_call(&f.ctx, (biu_ptr)calleeGen, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0);

    // 健全性：fnObj->type 不是函数描述对象（extendType = CLASS）→ 报错
    f.ctx.exception = nullptr;
    biu_object *descClass = createGCObject(f.state, true, (biu_ptr)classMarker, nullptr, 0);
    descClass->extendType = BIU_CLASS_EXTEND_TYPE;
    biu_object *calleeBad = makeFunction(f.state, descClass, nullptr);
    CHECK(biu_call(&f.ctx, (biu_ptr)calleeBad, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0);

    // 主路径：G<T=X> 经 biu_type_spec 特化 → 特化描述对象可调用；约束消解为 classX
    f.ctx.exception = nullptr;
    biu_tuple *argX = createGCTuple(f.state, true, 1);
    argX->value[0] = (biu_ptr)classX;
    biu_ptr specPtr = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)argX);
    REQUIRE(specPtr != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_object *calleeSpec = makeFunction(f.state, (biu_object *)specPtr, nullptr);

    // X 实例 → 通过（约束 type_var T 惰性消解为 classX）
    biu_ptr r1 = biu_call(&f.ctx, (biu_ptr)calleeSpec, (biu_ptr)args, nullptr);
    REQUIRE(r1 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    CHECK(((biu_tuple *)f.record.args)->value[0] == (biu_ptr)instX);

    // Y 实例 → 消解后的约束（classX）不满足 → 装配失败
    f.record.calls = 0;
    f.ctx.exception = nullptr;
    biu_tuple *argsY = createGCTuple(f.state, true, 1);
    argsY->value[0] = (biu_ptr)instY;
    CHECK(biu_call(&f.ctx, (biu_ptr)calleeSpec, (biu_ptr)argsY, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 0);
}

// ---------------------------------------------------------------------------
// 调用期间的 GC 可达性：临时 callee/self 挂载于调用方帧 var 槽、
// args 经 value[2] 挂载 → 中途两轮 GCCollect 后仍存活；卸载后两周期回收
// ---------------------------------------------------------------------------
TEST_CASE("Call.ArgsRootedDuringCall", "[call]")
{
    CallTestFixture f;

    size_t baseline = f.state->heap->used;
    CHECK(baseline > 0); // 含固定 emptyTuple（见 gc.md §6.1）

    biu_tuple *bottom = f.frame; // pin 固定底部帧（size 8）
    biu_object *builtinFunc = createGCObject(f.state, true, nullptr, nullptr, 0);
    biu_tuple *pd = makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *desc = makeDescriptor(f.state, gcingFn, (biu_ptr)builtinFunc, pd, nullptr, (biu_ptr)f.any);
    size_t afterSetup = f.state->heap->used;
    CHECK(afterSetup > baseline);

    // 临时对象：callee / self / args 均不 pin，仅靠帧挂载存活
    biu_object *self = createGCObject(f.state, false, nullptr, nullptr, 0);
    biu_object *callee = makeFunction(f.state, desc, (biu_ptr)self, nullptr, false);
    biu_native *argVal = createGCNative(f.state, false, 99);
    biu_tuple *args = createGCTuple(f.state, false, 1);
    args->value[0] = (biu_ptr)argVal;

    // 调用方职责（协议）：临时 callee / self 挂载于调用方帧的空闲 var 槽
    bottom->value[BIU_FRAME_VAR_BASE] = (biu_ptr)callee;
    bottom->value[BIU_FRAME_VAR_BASE + 1] = (biu_ptr)self;

    size_t allAlive = f.state->heap->used;
    CHECK(allAlive > afterSetup);

    // gcingFn 调用期间执行两次 GCCollect：挂载对象必须存活
    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    CHECK(result == nullptr); // gcingFn 返回 NULL（合法返回值；错误与否看 ctx->exception）
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    CHECK(f.record.args == (biu_ptr)args);
    CHECK(f.record.mounted == (biu_ptr)args); // 调用期间 value[2] 持有 args
    CHECK(f.frame->value[BIU_FRAME_ARGS] == nullptr); // 调用结束复位

    // 数据完整性（存活证明）：args / callee / self 均未被回收
    CHECK(args->head.type == GC_TYPE_TUPLE);
    CHECK(args->value[0] == (biu_ptr)argVal);
    CHECK(argVal->head.type == GC_TYPE_NATIVE);
    CHECK(argVal->value == 99);
    CHECK(callee->head.type == GC_TYPE_OBJECT);
    CHECK(callee->type == (biu_ptr)desc);
    CHECK(biu_field_get_ptr(callee->body[BIU_FUNC_OBJ_SELF_FIELD]) == reinterpret_cast<uintptr_t>(self));
    CHECK(self->head.type == GC_TYPE_OBJECT);
    // 两轮收集期间无对象被回收（全部可达）：堆用量不变
    CHECK(f.state->heap->used == allAlive);

    // 卸载后 → 两周期回收：证明存活完全依赖帧挂载
    bottom->value[BIU_FRAME_VAR_BASE] = nullptr;
    bottom->value[BIU_FRAME_VAR_BASE + 1] = nullptr;
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(f.state->heap->used == afterSetup);
}

// ---------------------------------------------------------------------------
// 虚拟栈帧职责：被调用方入口创建并挂链、出口断链复位（value[0]）
// ---------------------------------------------------------------------------
TEST_CASE("Call.FrameLinkage", "[call]")
{
    CallTestFixture f;
    biu_tuple *pd = makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *desc = makeDescriptor(f.state, frameFn, nullptr, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 1);

    CHECK(f.frame->value[BIU_FRAME_NEXT] == nullptr); // 调用前无链接
    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    // 被调用方入口创建并挂链：调用期间 value[0] 指向其新帧（record.linked）
    REQUIRE(f.record.linked != nullptr);
    CHECK(((biu_tuple *)f.record.linked)->head.type == GC_TYPE_TUPLE);
    // 被调用方出口复位：调用结束后 value[0] 回到 NULL
    CHECK(f.frame->value[BIU_FRAME_NEXT] == nullptr);
    CHECK(f.record.mounted == (biu_ptr)args); // 调用期间 value[2] 持有 args
    CHECK(f.frame->value[BIU_FRAME_ARGS] == nullptr);
}

// ---------------------------------------------------------------------------
// 防御性校验：ctx / callee / args 为 NULL、callee 非函数对象、args 非 tuple
// ---------------------------------------------------------------------------
TEST_CASE("Call.NullCalleeOrArgs", "[call]")
{
    CallTestFixture f;
    biu_object *builtinFunc = createGCObject(f.state, true, nullptr, nullptr, 0);
    biu_tuple *pd = makeParamDesc(f.state, {"a"}, {(biu_ptr)f.any}, {nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, (biu_ptr)builtinFunc, pd, nullptr, (biu_ptr)f.any);
    biu_object *callee = makeFunction(f.state, desc, nullptr);
    biu_tuple *args = createGCTuple(f.state, true, 1);
    biu_native *n = createGCNative(f.state, true, 123);

    // callee 为 NULL
    CHECK(biu_call(&f.ctx, nullptr, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // args 为 NULL
    CHECK(biu_call(&f.ctx, (biu_ptr)callee, nullptr, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // ctx 为 NULL：直接返回 NULL（无法置错误标志）
    CHECK(biu_call(nullptr, (biu_ptr)callee, (biu_ptr)args, nullptr) == nullptr);

    // callee 非函数对象（native）
    CHECK(biu_call(&f.ctx, (biu_ptr)n, (biu_ptr)args, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // args 非 biu_tuple（native）
    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)n, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 类型检查辅助（docs/type_sys.md §16.1）：biu_obj_is_type / biu_type_is_type
// ---------------------------------------------------------------------------
TEST_CASE("Call.TypeCheckStubs", "[call]")
{
    CallTestFixture f;
    biu_object *obj = createGCObject(f.state, true, nullptr, nullptr, 0);

    // obj->type == NULL → biu_obj_is_type 步骤 8 → biu_type_is_type(NULL, obj)
    // → NULL（builtin.None）是所有类型的扩展 → true
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)obj, (biu_ptr)obj) == true);
    // 恒等
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)obj, (biu_ptr)obj) == true);
}

// ---------------------------------------------------------------------------
// Self 约束（docs/type_sys.md §8.2 / call.c 步骤 3.1）：参数约束为不带名字的
// type_var（Self）时，按被调函数对象 self 槽的当前类型解析
// ---------------------------------------------------------------------------
TEST_CASE("Call.SelfConstraint", "[call]")
{
    CallTestFixture f;
    biu_object *builtinFunc = createGCObject(f.state, true, nullptr, nullptr, 0);

    // 两个互不相关的 class（type → builtin.Class，extendType = BIU_CLASS_EXTEND_TYPE）
    biu_object *classX = createGCObject(f.state, true, nullptr, nullptr, 0);
    classX->extendType = BIU_CLASS_EXTEND_TYPE;
    classX->type = (biu_ptr)classX;
    biu_object *classY = createGCObject(f.state, true, nullptr, nullptr, 0);
    classY->extendType = BIU_CLASS_EXTEND_TYPE;
    classY->type = (biu_ptr)classY;

    // Self：不带名字的 type_var（名字槽留 NULL）
    biu_object *selfVar = createGCObject(f.state, true, nullptr, nullptr, 1);
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;

    // 方法：参数 a 的约束 = Self；self 槽 = classX 的实例（方法属于 X）
    biu_object *instX = createGCObject(f.state, true, (biu_ptr)classX, nullptr, 0);
    biu_object *instY = createGCObject(f.state, true, (biu_ptr)classY, nullptr, 0);
    biu_tuple *paramDesc = makeParamDesc(f.state, {"a"}, {(biu_ptr)selfVar}, {nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, (biu_ptr)builtinFunc, paramDesc, nullptr, (biu_ptr)f.any);

    // 1. 同 class 实参 → 约束 Self 解析为 classX → 通过并调用实现
    f.ctx.exception = nullptr;
    biu_object *method = makeFunction(f.state, desc, (biu_ptr)instX);
    biu_tuple *argsX = createGCTuple(f.state, true, 1);
    argsX->value[0] = (biu_ptr)instX;
    biu_ptr r1 = biu_call(&f.ctx, (biu_ptr)method, (biu_ptr)argsX, nullptr);
    CHECK(r1 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    CHECK(f.record.callee == (biu_ptr)method);

    // 2. 异 class 实参 → 装配失败（类型不匹配）
    f.ctx.exception = nullptr;
    biu_tuple *argsY = createGCTuple(f.state, true, 1);
    argsY->value[0] = (biu_ptr)instY;
    CHECK(biu_call(&f.ctx, (biu_ptr)method, (biu_ptr)argsY, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 1); // 未进入实现

    // 3. 命名填充路径同样按 Self 解析（位置实参为空 tuple——biu_call 要求 args 非 NULL）
    f.ctx.exception = nullptr;
    biu_tuple *noArgs = createGCTuple(f.state, true, 0);
    biu_tuple *kw = createGCTuple(f.state, true, 2);
    kw->value[0] = (biu_ptr)makeBytes(f.state, "a");
    kw->value[1] = (biu_ptr)instX;
    CHECK(biu_call(&f.ctx, (biu_ptr)method, (biu_ptr)noArgs, (biu_ptr)kw) != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 2);

    // 4. self 缺失（函数对象 self 槽为 NULL）→ 无法求当前类型，约束原样 → 仍失败
    f.ctx.exception = nullptr;
    biu_object *plainFn = makeFunction(f.state, desc, nullptr);
    CHECK(biu_call(&f.ctx, (biu_ptr)plainFn, (biu_ptr)argsX, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 2);
}

// Self 上下文槽（body[1]）优先于 self 槽（body[0]）：类方法 self = NULL，
// 但 Self 仍解析为所属 class（docs/runtime/layout.md §5.1）。
TEST_CASE("Call.SelfContextSlot", "[call]")
{
    CallTestFixture f;
    biu_object *builtinFunc = createGCObject(f.state, true, nullptr, nullptr, 0);

    biu_object *classX = createGCObject(f.state, true, nullptr, nullptr, 0);
    classX->extendType = BIU_CLASS_EXTEND_TYPE;
    classX->type = (biu_ptr)classX;
    biu_object *classY = createGCObject(f.state, true, nullptr, nullptr, 0);
    classY->extendType = BIU_CLASS_EXTEND_TYPE;
    classY->type = (biu_ptr)classY;

    biu_object *selfVar = createGCObject(f.state, true, nullptr, nullptr, 1);
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;

    biu_object *instX = createGCObject(f.state, true, (biu_ptr)classX, nullptr, 0);
    biu_object *instY = createGCObject(f.state, true, (biu_ptr)classY, nullptr, 0);
    biu_tuple *paramDesc = makeParamDesc(f.state, {"a"}, {(biu_ptr)selfVar}, {nullptr});
    biu_object *desc = makeDescriptor(f.state, testFn, (biu_ptr)builtinFunc, paramDesc, nullptr,
                                      (biu_ptr)f.any);
    biu_tuple *argsX = createGCTuple(f.state, true, 1);
    argsX->value[0] = (biu_ptr)instX;
    biu_tuple *argsY = createGCTuple(f.state, true, 1);
    argsY->value[0] = (biu_ptr)instY;

    // 1. 类方法形态：self = NULL、Self 上下文 = classX → Self 解析为 classX
    f.ctx.exception = nullptr;
    biu_object *method = makeFunction(f.state, desc, nullptr, (biu_ptr)classX);
    CHECK(biu_call(&f.ctx, (biu_ptr)method, (biu_ptr)argsX, nullptr) != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 1);
    f.ctx.exception = nullptr;
    CHECK(biu_call(&f.ctx, (biu_ptr)method, (biu_ptr)argsY, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 1); // 未进入实现

    // 2. 显式 Self 上下文优先：self = instY、Self 上下文 = classX → Self 解析为 classX
    f.ctx.exception = nullptr;
    biu_object *explicitCtx = makeFunction(f.state, desc, (biu_ptr)instY, (biu_ptr)classX);
    CHECK(biu_call(&f.ctx, (biu_ptr)explicitCtx, (biu_ptr)argsX, nullptr) != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.record.calls == 2);
    f.ctx.exception = nullptr;
    CHECK(biu_call(&f.ctx, (biu_ptr)explicitCtx, (biu_ptr)argsY, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 2);

    // 3. 两槽均空 → 无当前类型，Self 约束原样 → 失败（维持既有路径）
    f.ctx.exception = nullptr;
    biu_object *emptyCtx = makeFunction(f.state, desc, nullptr);
    CHECK(biu_call(&f.ctx, (biu_ptr)emptyCtx, (biu_ptr)argsX, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.record.calls == 2);
}

// ---------------------------------------------------------------------------
// 返回值约束校验（docs/runtime/call.md §4 第 9 步）
//
// 与参数约束**同源**：先按特化实参（env）与当前类型（selfObj）消解约束中的占位符，
// 再用同一个谓词 biu_obj_is_type 判定。**没有任何特例** —— 显式值、裸 return 的 None、
// 函数体自然结束的 None 一视同仁；None 能否通过完全由该谓词的既有规则决定。
// ---------------------------------------------------------------------------
namespace
{
    // 返回值约束校验用的可调用对象：返回值取自文件级变量。本夹具的 builtins 只注册了
    // Any / TypeSpec 两个锚点（没有 Int / TypeVar），而返回值校验只依赖 extendType 结构与
    // 指针同一性 —— 因此下面用**本地构造**的 class / class 实例，不依赖 builtin 锚点。
    biu_ptr g_returnValue = nullptr;

    biu_ptr returningStored(runtime_ctx *, biu_ptr, biu_ptr)
    {
        return g_returnValue;
    }

    biu_ptr returningNull(runtime_ctx *, biu_ptr, biu_ptr)
    {
        return nullptr; // builtin.None
    }

    // 本地类型环境：marker 作元类型，intClass / strClass 为两个互不兼容的 class，
    // intInst / strInst 是各自的实例（充当「返回值的实际类型」）。
    struct LocalTypes
    {
        biu_object *marker;
        biu_object *intClass;
        biu_object *strClass;
        biu_object *intInst;
        biu_object *strInst;

        explicit LocalTypes(CallTestFixture &f)
        {
            marker = createGCObject(f.state, true, nullptr, nullptr, 0);
            marker->extendType = BIU_CLASS_EXTEND_TYPE;
            marker->type = (biu_ptr)marker;
            intClass = createGCObject(f.state, true, (biu_ptr)marker, nullptr, 0);
            intClass->extendType = BIU_CLASS_EXTEND_TYPE;
            strClass = createGCObject(f.state, true, (biu_ptr)marker, nullptr, 0);
            strClass->extendType = BIU_CLASS_EXTEND_TYPE;
            intInst = createGCObject(f.state, true, (biu_ptr)intClass, nullptr, 0);
            strInst = createGCObject(f.state, true, (biu_ptr)strClass, nullptr, 0);
        }
    };
} // namespace

TEST_CASE("Call.ReturnConstraintPasses", "[call]")
{
    // 返回值满足声明的约束 → 原样透传
    CallTestFixture f;
    LocalTypes t(f);
    biu_tuple *noParams = createGCTuple(f.state, true, 0);
    biu_object *desc = makeDescriptor(f.state, returningStored, nullptr, noParams, nullptr,
                                      (biu_ptr)t.intClass);
    biu_object *callee = makeFunction(f.state, desc, nullptr);

    g_returnValue = (biu_ptr)t.intInst;
    f.ctx.exception = nullptr;
    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr);
    g_returnValue = nullptr;
    CHECK(f.ctx.exception == nullptr);
    CHECK(result == (biu_ptr)t.intInst); // 透传的就是原对象本身
}

TEST_CASE("Call.ReturnConstraintRejects", "[call]")
{
    // 返回值不满足约束 → 置错且结果为 None（不是「把错误类型的值交出去」）
    CallTestFixture f;
    LocalTypes t(f);
    biu_tuple *noParams = createGCTuple(f.state, true, 0);
    biu_object *desc = makeDescriptor(f.state, returningStored, nullptr, noParams, nullptr,
                                      (biu_ptr)t.intClass);
    biu_object *callee = makeFunction(f.state, desc, nullptr);

    g_returnValue = (biu_ptr)t.strInst; // Str 实例 vs Int 约束
    f.ctx.exception = nullptr;
    CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
    g_returnValue = nullptr;
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Call.ReturnConstraintNoneSemantics", "[call]")
{
    // body[4] == NULL 对**可调用**描述对象 = 严格 builtin.None；具体类型约束则接受 None
    // （NULL 是所有类型的扩展 —— 与参数检查同一条既有规则，本轮不引入特例）。
    CallTestFixture f;
    LocalTypes t(f);

    SECTION("None 结果 + Int 约束 → 通过")
    {
        biu_object *desc = makeDescriptor(f.state, returningNull, nullptr, createGCTuple(f.state, true, 0),
                                          nullptr, (biu_ptr)t.intClass);
        biu_object *callee = makeFunction(f.state, desc, nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
        CHECK(f.ctx.exception == nullptr);
    }

    SECTION("None 结果 + None 约束 → 通过")
    {
        biu_object *desc = makeDescriptor(f.state, returningNull, nullptr, createGCTuple(f.state, true, 0),
                                          nullptr, nullptr);
        biu_object *callee = makeFunction(f.state, desc, nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
        CHECK(f.ctx.exception == nullptr);
    }

    SECTION("非 None 结果 + None 约束 → 报错")
    {
        biu_object *desc = makeDescriptor(f.state, returningStored, nullptr, createGCTuple(f.state, true, 0),
                                          nullptr, nullptr);
        biu_object *callee = makeFunction(f.state, desc, nullptr);
        g_returnValue = (biu_ptr)t.intInst; // 非 None 结果
        f.ctx.exception = nullptr;
        CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
        g_returnValue = nullptr;
        CHECK(f.ctx.exception != nullptr);
    }
}

TEST_CASE("Call.ReturnCheckRespectsEarlierError", "[call]")
{
    // 只置不清：调用前已置错时不执行返回值校验，也不清除已有错误
    CallTestFixture f;
    LocalTypes t(f);
    biu_tuple *noParams = createGCTuple(f.state, true, 0);
    // None 约束 + 非 None 结果：若校验被执行就会置错 —— 用预置错误区分两条路径
    biu_object *desc = makeDescriptor(f.state, returningStored, nullptr, noParams, nullptr, nullptr);
    biu_object *callee = makeFunction(f.state, desc, nullptr);

    biu_ptr sentinel = (biu_ptr)f.any; // 任意非 NULL 对象充当错误标志
    REQUIRE(sentinel != nullptr);
    g_returnValue = (biu_ptr)t.intInst;
    f.ctx.exception = sentinel;
    biu_ptr result = biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr);
    g_returnValue = nullptr;
    CHECK(result != nullptr);       // 结果未被校验改成 None
    CHECK(f.ctx.exception == sentinel); // 已有错误未被清除、也未被改写
}

TEST_CASE("Call.ReturnConstraintResolvedByTypeSpec", "[call]")
{
    // 特化调用：返回约束是 type_var T，**先消解为实参类型**再判定（与参数约束同源）
    CallTestFixture f;
    LocalTypes t(f);

    auto makeGeneric = [&f](BIU_FN fn, biu_ptr typeVarT) {
        biu_tuple *specDesc = makeParamDesc(f.state, {"T"}, {(biu_ptr)f.any}, {nullptr});
        biu_tuple *noParams = createGCTuple(f.state, true, 0);
        // 返回约束 = type_var T；spec_desc 非空 → 泛型，须先经 biu_type_spec 特化
        return makeDescriptor(f.state, fn, nullptr, noParams, (biu_ptr)specDesc, typeVarT);
    };
    auto makeTypeVarT = [&f, &t]() {
        biu_object *tv = createGCObject(f.state, true, (biu_ptr)t.marker, nullptr, 1);
        tv->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
        object_set_field(tv, BIU_TYPE_VAR_NAME_FIELD, (biu_ptr)makeBytes(f.state, "T"), FIELD_TAG_COMMON);
        return tv;
    };

    SECTION("T 消解为 intClass，返回 Int 实例 → 通过")
    {
        biu_object *tvT = makeTypeVarT();
        biu_object *gen = makeGeneric(returningStored, (biu_ptr)tvT);
        biu_tuple *typeArgs = createGCTuple(f.state, true, 1);
        typeArgs->value[0] = (biu_ptr)t.intClass;
        f.ctx.exception = nullptr;
        biu_ptr spec = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)typeArgs);
        REQUIRE(spec != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *callee = makeFunction(f.state, (biu_object *)spec, nullptr);

        g_returnValue = (biu_ptr)t.intInst;
        f.ctx.exception = nullptr;
        CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) != nullptr);
        g_returnValue = nullptr;
        CHECK(f.ctx.exception == nullptr);
    }

    SECTION("T 消解为 intClass，返回 Str 实例 → 报错")
    {
        biu_object *tvT = makeTypeVarT();
        biu_object *gen = makeGeneric(returningStored, (biu_ptr)tvT);
        biu_tuple *typeArgs = createGCTuple(f.state, true, 1);
        typeArgs->value[0] = (biu_ptr)t.intClass;
        f.ctx.exception = nullptr;
        biu_ptr spec = biu_type_spec(&f.ctx, (biu_ptr)gen, (biu_ptr)typeArgs);
        REQUIRE(spec != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *callee = makeFunction(f.state, (biu_object *)spec, nullptr);

        g_returnValue = (biu_ptr)t.strInst;
        f.ctx.exception = nullptr;
        CHECK(biu_call(&f.ctx, (biu_ptr)callee, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
        g_returnValue = nullptr;
        CHECK(f.ctx.exception != nullptr);
    }
}
