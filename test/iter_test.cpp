// 单元测试：迭代协议（docs/grammar/iter.md + src/biu_rt/ops.h §12 + builtin.c）
//
// 覆盖：
//   1. 两个接口对象（builtin.Iterable / builtin.Iterator）的结构：导出下标、
//      名字、extendType、成员描述表（名 + 约束）
//   2. biu_iter_new：已是迭代器 → 原样；可迭代对象 → 调 iter()；两者都不是 → 置错
//   3. biu_iter_done：严格真值化（True/False 取真值、非 Bool → 置错）
//   4. biu_iter_next：调 next() 取元素
//   5. 错误路径：缺方法 / 成员不是函数对象 / 方法调用失败
//   6. self 槽：原语不复制函数对象、不改写 self（只读）——初始化时谁填的就是谁
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。
// 夹具运行**真实的** builtin init 入口 → 断言的是仓库里真正生效的接口对象。

#include <catch2/catch_all.hpp>

#include <cstring>
#include <string>
#include <vector>

#include "../src/biu_rt/call.h" // 完整 runtime_ctx 定义（type_sys.h 经 call.h 引入）
#include "../src/biu_rt/ops.h"  // biu_iter_* / biu_get
#include "../src/biu_rt/type_sys.h"
#include "../src/biu_rt/bigint.h" // biu_int_impl_of（元素断言）

// 标准模块入口声明（layout.md §6.3）：与 builtin_test.cpp 同款 asm 标签绑定
extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    static bool bytesEqCStr(biu_ptr p, const char *s)
    {
        if (p == nullptr || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)p;
        const size_t len = std::strlen(s);
        return b->size == len && std::memcmp(b->value, s, len) == 0;
    }

    biu_bytes *mkBytes(GCState *state, const char *text)
    {
        const size_t len = std::strlen(text);
        biu_bytes *b = createGCBytes(state, true, len);
        std::memcpy(b->value, text, len);
        return b;
    }

    // ---- mock 迭代协议的调用计数 ----
    struct IterCalls
    {
        int iter = 0;
        int next = 0;
        int done = 0;
        std::vector<int64_t> elements; // next 依次交出的元素（小整数）
        biu_ptr selfOfNext = nullptr;  // next 收到的 self（只读断言用）
        biu_ptr calleeOfNext = nullptr; // next 收到的**被调对象本身**（不复制断言用）
    };
    IterCalls g_calls;

    // 参数描述对象（§4）：每参数 (名, 类型约束, 默认值工厂)；这里一律无名、Any 约束
    biu_tuple *mkAnyParams(GCState *state, biu_ptr any, size_t count)
    {
        biu_tuple *params = createGCTuple(state, true, count * BIU_PARAM_STRIDE);
        for (size_t i = 0; i < count; ++i)
        {
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = nullptr;
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = any;
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = nullptr;
        }
        return params;
    }

    // 零参数函数对象（type → 给定函数描述对象；body[0] = self 槽）
    biu_object *mkFuncObj(GCState *state, biu_object *desc)
    {
        return createGCObject(state, true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
    }

    // 函数描述对象（§2）：native + 空参数表
    biu_object *mkFuncDesc(GCState *state, biu_object *funcType, biu_ptr any, const char *name, BIU_FN fn)
    {
        biu_object *desc = createGCObject(state, true, (biu_ptr)funcType, nullptr, 6);
        desc->extendType = BIU_FUNC_EXTEND_TYPE;
        object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)mkBytes(state, name), FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_PTR_FIELD,
                         (biu_ptr)createGCNative(state, true, reinterpret_cast<uintptr_t>(fn)), FIELD_TAG_COMMON);
        // body[4] 返回值约束（docs/runtime/call.md §4 第 9 步）：NULL = 严格 builtin.None，
        // 而本夹具的迭代协议函数返回其它对象 → 显式声明 Any。
        object_set_field(desc, BIU_FUNC_RET_FIELD, any, FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)mkAnyParams(state, any, 0), FIELD_TAG_COMMON);
        return desc;
    }

    // 成员索引表（§5.3）：(名, 约束)
    biu_tuple *mkMemberIndex(GCState *state, const std::vector<std::pair<const char *, biu_ptr>> &members)
    {
        biu_tuple *mi = createGCTuple(state, true, members.size() * BIU_MEMBER_INDEX_STRIDE);
        for (size_t i = 0; i < members.size(); ++i)
        {
            mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
                (biu_ptr)mkBytes(state, members[i].first);
            mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] = members[i].second;
        }
        return mi;
    }

    struct IterTestFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *builtinMod = nullptr;

        IterTestFixture()
            : state(createGCState()),
              frame(biu_frame_create(state, true, BIU_FRAME_VAR_BASE + 8)),
              ctx()
        {
            ctx.state = state;
            ctx.callerFrame = frame;
            ctx.exception = nullptr;
            g_calls = IterCalls{};

            // 真实 builtin init：构造 18 个导出变量（含 Iterable / Iterator 两个接口）
            builtinMod = createGCObject(state, true, nullptr, nullptr, 2);
            builtinMod->extendType = BIU_MODULE_EXTEND_TYPE;
            BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)builtinMod, (biu_ptr)state->emptyTuple);
        }

        ~IterTestFixture()
        {
            g_calls = IterCalls{};
            releaseGCState(state);
        }

        biu_ptr anchor(biu_builtin_var_index index) { return biu_builtin_var_at(&ctx, index); }
        biu_ptr any() { return anchor(BIU_BUILTIN_ANY); }
        biu_ptr iteratorType() { return anchor(BIU_BUILTIN_ITERATOR); }
        biu_ptr iterableType() { return anchor(BIU_BUILTIN_ITERABLE); }

        // 成员描述表（接口 body[1]）→ (名, 约束) 列表
        std::vector<std::pair<std::string, biu_ptr>> interfaceDesc(biu_ptr iface)
        {
            std::vector<std::pair<std::string, biu_ptr>> out;
            biu_ptr descPtr = biu_slot_ptr(((biu_object *)iface)->body[BIU_INTERFACE_DESC_FIELD]);
            REQUIRE(descPtr != nullptr);
            REQUIRE(((biu_object *)descPtr)->head.type == GC_TYPE_TUPLE);
            biu_tuple *desc = (biu_tuple *)descPtr;
            for (size_t i = 0; i + 1 < desc->size; i += 2)
            {
                biu_ptr name = desc->value[i];
                REQUIRE(name != nullptr);
                biu_bytes *b = (biu_bytes *)name;
                out.emplace_back(std::string(reinterpret_cast<const char *>(b->value), b->size),
                                 biu_slot_ptr(desc->value[i + 1])); // 槽内是 biu_field
            }
            return out;
        }

        // 造一个「类 + 实例」的 mock 迭代器：成员 next/done 为 mock 函数对象
        //（约束分别为 Any / Bool —— 与 builtin.Iterator 的接口描述一致 → duck-typing 通过）
        struct MockIterator
        {
            biu_object *cls = nullptr;
            biu_object *inst = nullptr;
        };

        MockIterator makeIterator(int64_t total)
        {
            g_calls = IterCalls{};
            g_iterTotal = total;
            g_iterPos = 0;
            biu_object *nextDesc = mkFuncDesc(state, (biu_object *)anchor(BIU_BUILTIN_FUNC), any(), "next", &mockNext);
            biu_object *doneDesc = mkFuncDesc(state, (biu_object *)anchor(BIU_BUILTIN_FUNC), any(), "done", &mockDone);
            biu_object *cls = createGCObject(state, true, anchor(BIU_BUILTIN_CLASS), nullptr, BIU_CLASS_MEMBERS_BASE + 2);
            cls->extendType = BIU_CLASS_EXTEND_TYPE;
            object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(state, "mock.Iterator"), FIELD_TAG_COMMON);
            object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD,
                             (biu_ptr)mkMemberIndex(state,
                                                    {{"next", anchor(BIU_BUILTIN_ANY)},
                                                     {"done", anchor(BIU_BUILTIN_BOOL)}}),
                             FIELD_TAG_COMMON);
            // class 自身作为成员预填充函数：无（body[5] 留空）→ 实例成员由测试手工填
            biu_object *inst = createGCObject(state, true, (biu_ptr)cls, nullptr, 2);
            object_set_field(inst, 0, (biu_ptr)mkFuncObj(state, nextDesc), FIELD_TAG_COMMON);
            object_set_field(inst, 1, (biu_ptr)mkFuncObj(state, doneDesc), FIELD_TAG_COMMON);
            return MockIterator{cls, inst};
        }

        // 造一个「可迭代对象」mock：唯一成员 iter → 返回 makeIterator() 造出的迭代器
        biu_object *makeIterable(biu_object *inner)
        {
            g_iterableInner = inner;
            biu_object *iterDesc = mkFuncDesc(state, (biu_object *)anchor(BIU_BUILTIN_FUNC), any(), "iter", &mockIter);
            biu_object *cls = createGCObject(state, true, anchor(BIU_BUILTIN_CLASS), nullptr, BIU_CLASS_MEMBERS_BASE + 1);
            cls->extendType = BIU_CLASS_EXTEND_TYPE;
            object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(state, "mock.Iterable"), FIELD_TAG_COMMON);
            object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD,
                             (biu_ptr)mkMemberIndex(state, {{"iter", iteratorType()}}), FIELD_TAG_COMMON);
            biu_object *inst = createGCObject(state, true, (biu_ptr)cls, nullptr, 1);
            object_set_field(inst, 0, (biu_ptr)mkFuncObj(state, iterDesc), FIELD_TAG_COMMON);
            return inst;
        }

        // ---- mock 实现（全局计数器驱动，夹具在用例开始时重置）----
        static int64_t g_iterPos;
        static int64_t g_iterTotal;
        static biu_object *g_iterableInner;

        static biu_ptr mockNext(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
        {
            (void)args;
            ++g_calls.next;
            g_calls.calleeOfNext = callee;
            g_calls.selfOfNext = biu_slot_ptr(((biu_object *)callee)->body[BIU_FUNC_OBJ_SELF_FIELD]);
            const int64_t value = g_iterPos++;
            g_calls.elements.push_back(value);
            return biu_int_from_i64(ctx, value);
        }

        static biu_ptr mockDone(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
        {
            (void)callee;
            (void)args;
            ++g_calls.done;
            const bool finished = g_iterPos >= g_iterTotal;
            return biu_builtin_var_at(ctx, finished ? BIU_BUILTIN_TRUE : BIU_BUILTIN_FALSE);
        }

        // done 交出非 Bool（builtin.Int）——严格真值化必须置错
        static biu_ptr mockDoneNonBool(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
        {
            (void)callee;
            (void)args;
            ++g_calls.done;
            return biu_int_from_i64(ctx, 0);
        }

        static biu_ptr mockIter(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
        {
            (void)ctx;
            (void)callee;
            (void)args;
            ++g_calls.iter;
            return (biu_ptr)g_iterableInner;
        }
    };

    int64_t IterTestFixture::g_iterPos = 0;
    int64_t IterTestFixture::g_iterTotal = 0;
    biu_object *IterTestFixture::g_iterableInner = nullptr;
} // namespace

// ---------------------------------------------------------------------------
// 1. 接口对象结构（builtin.md §3 的两个新增导出变量）
// ---------------------------------------------------------------------------
TEST_CASE("Iter.InterfaceObjects", "[iter]")
{
    IterTestFixture f;

    // 导出下标：Iterable / Iterator 是**尾部追加**的第 16 / 17 个（既有 0..15 不变）
    CHECK((size_t)BIU_BUILTIN_ITERABLE == 16);
    CHECK((size_t)BIU_BUILTIN_ITERATOR == 17);
    CHECK((size_t)BIU_BUILTIN_COUNT == 27); // 18..22 = classmethod/op/convert/Str/Float，23 = List，24 = Dict，25 = Exception，26 = Set（尾部追加）

    biu_ptr iterable = f.iterableType();
    biu_ptr iterator = f.iteratorType();
    REQUIRE(iterable != nullptr);
    REQUIRE(iterator != nullptr);
    CHECK(iterable != iterator);

    // 两者都是接口对象（extendType = BIU_INTERFACE_EXTEND_TYPE；type → builtin.Interface）
    for (biu_ptr iface : {iterable, iterator})
    {
        biu_object *o = (biu_object *)iface;
        CHECK(o->extendType == BIU_INTERFACE_EXTEND_TYPE);
        CHECK(o->type == f.anchor(BIU_BUILTIN_INTERFACE));
    }
    CHECK(bytesEqCStr(biu_slot_ptr(((biu_object *)iterable)->body[BIU_INTERFACE_NAME_FIELD]), "builtin.Iterable"));
    CHECK(bytesEqCStr(biu_slot_ptr(((biu_object *)iterator)->body[BIU_INTERFACE_NAME_FIELD]), "builtin.Iterator"));

    // 方法签名表：Iterator 两个无参数方法、Iterable 一个无参数方法
    for (biu_ptr iface : {iterable, iterator})
    {
        biu_ptr sigsPtr = biu_slot_ptr(((biu_object *)iface)->body[BIU_INTERFACE_METHOD_SIGS_FIELD]);
        REQUIRE(sigsPtr != nullptr);
        REQUIRE(((biu_object *)sigsPtr)->head.type == GC_TYPE_TUPLE);
        biu_tuple *sigs = (biu_tuple *)sigsPtr;
        const size_t expected = iface == iterable ? 1 : 2;
        CHECK(sigs->size == expected);
        for (size_t i = 0; i < sigs->size; i++)
        {
            REQUIRE(sigs->value[i] != nullptr);
            REQUIRE(((biu_object *)sigs->value[i])->head.type == GC_TYPE_TUPLE);
            biu_tuple *sig = (biu_tuple *)sigs->value[i];
            CHECK(sig->size == 0);
        }
    }

    // 成员描述表：Iterator = next → Any、done → Bool；Iterable = iter → Iterator
    const auto iteratorMembers = f.interfaceDesc(iterator);
    REQUIRE(iteratorMembers.size() == 2);
    CHECK(iteratorMembers[0].first == "next");
    CHECK(iteratorMembers[0].second == f.any());
    CHECK(iteratorMembers[1].first == "done");
    CHECK(iteratorMembers[1].second == f.anchor(BIU_BUILTIN_BOOL));

    const auto iterableMembers = f.interfaceDesc(iterable);
    REQUIRE(iterableMembers.size() == 1);
    CHECK(iterableMembers[0].first == "iter");
    CHECK(iterableMembers[0].second == iterator);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Iter.BuiltinInterfaceInstanceSignatures", "[iter]")
{
    IterTestFixture f;
    biu_ptr listClass = f.anchor(BIU_BUILTIN_LIST);
    biu_ptr empty = (biu_ptr)f.state->emptyTuple;
    biu_ptr spec = biu_type_spec(&f.ctx, listClass, empty);
    REQUIRE(spec != nullptr);
    biu_ptr list = biu_new(&f.ctx, spec, empty, nullptr);
    REQUIRE(list != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    // 实例级完整签名判定：List.iter 的返回约束是 builtin.Iterator，零参数签名对齐。
    CHECK(biu_obj_is_type(&f.ctx, list, f.iterableType()));
    CHECK(f.ctx.exception == nullptr);
    biu_ptr it = biu_iter_new(&f.ctx, list);
    REQUIRE(it != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_obj_is_type(&f.ctx, it, f.iteratorType()));
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// 2. biu_iter_new 三条通路（iter.md §2）
// ---------------------------------------------------------------------------
TEST_CASE("Iter.NewFromIterator", "[iter]")
{
    IterTestFixture f;
    auto mock = f.makeIterator(2);
    // 已实现 builtin.Iterator → 原样返回（不调用 iter）
    biu_ptr it = biu_iter_new(&f.ctx, (biu_ptr)mock.inst);
    CHECK(it == (biu_ptr)mock.inst);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_calls.iter == 0);
}

TEST_CASE("Iter.NewFromIterable", "[iter]")
{
    IterTestFixture f;
    auto mock = f.makeIterator(2);
    biu_object *iterable = f.makeIterable(mock.inst);
    // 只实现 builtin.Iterable → 调一次 iter() 取实际迭代器
    biu_ptr it = biu_iter_new(&f.ctx, (biu_ptr)iterable);
    CHECK(it == (biu_ptr)mock.inst);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_calls.iter == 1);
}

TEST_CASE("Iter.NewRejectsNonIterable", "[iter]")
{
    IterTestFixture f;
    // builtin.Int 实例不是可迭代对象，也不是迭代器
    biu_object *intCls = (biu_object *)f.anchor(BIU_BUILTIN_INT);
    biu_object *value = createGCObject(f.state, true, (biu_ptr)intCls, nullptr, 1);
    biu_ptr it = biu_iter_new(&f.ctx, (biu_ptr)value);
    CHECK(it == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // NULL（builtin.None）同样被拒绝（None 对任意类型都「实现」，故显式排除）
    f.ctx.exception = nullptr;
    CHECK(biu_iter_new(&f.ctx, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 3/4. done / next（iter.md §2）
// ---------------------------------------------------------------------------
TEST_CASE("Iter.DoneAndNext", "[iter]")
{
    IterTestFixture f;
    auto mock = f.makeIterator(2);

    CHECK_FALSE(biu_iter_done(&f.ctx, (biu_ptr)mock.inst)); // pos 0 < 2
    CHECK(f.ctx.exception == nullptr);

    biu_ptr first = biu_iter_next(&f.ctx, (biu_ptr)mock.inst);
    REQUIRE(first != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, first)->limbs[0] == 0); // 第 0 个元素
    CHECK_FALSE(biu_iter_done(&f.ctx, (biu_ptr)mock.inst)); // pos 1 < 2

    biu_ptr second = biu_iter_next(&f.ctx, (biu_ptr)mock.inst);
    REQUIRE(second != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, second)->limbs[0] == 1); // 第 1 个元素
    CHECK(biu_iter_done(&f.ctx, (biu_ptr)mock.inst));      // pos 2 >= 2 → 已结束
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_calls.done == 3);
    CHECK(g_calls.next == 2);

    // 原语不替调用方绑 self：初始化阶段没填，被调时就是 NULL（iter.md §2）
    CHECK(g_calls.selfOfNext == nullptr);
}

TEST_CASE("Iter.DoneStrictTruthy", "[iter]")
{
    IterTestFixture f;
    auto mock = f.makeIterator(0);
    // 把 done 换成交出非 Bool 的 mock（返回 builtin.Int）→ 严格真值化必须置错
    biu_object *badDesc = mkFuncDesc(f.state, (biu_object *)f.anchor(BIU_BUILTIN_FUNC), f.any(), "done", &IterTestFixture::mockDoneNonBool);
    object_set_field((biu_object *)mock.inst, 1, (biu_ptr)mkFuncObj(f.state, badDesc), FIELD_TAG_COMMON);
    CHECK_FALSE(biu_iter_done(&f.ctx, (biu_ptr)mock.inst));
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Iter.MissingMethod", "[iter]")
{
    IterTestFixture f;
    // 只有 next、没有 done 的实例：接口判定不通过 → biu_iter_new 拒绝；
    // 直接把该实例当迭代器喂给 biu_iter_done → 成员缺失 → 置错
    biu_object *nextDesc = mkFuncDesc(f.state, (biu_object *)f.anchor(BIU_BUILTIN_FUNC), f.any(), "next", &IterTestFixture::mockNext);
    biu_object *cls = createGCObject(f.state, true, f.anchor(BIU_BUILTIN_CLASS), nullptr, BIU_CLASS_MEMBERS_BASE + 1);
    cls->extendType = BIU_CLASS_EXTEND_TYPE;
    object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(f.state, "mock.Partial"), FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD,
                     (biu_ptr)mkMemberIndex(f.state, {{"next", f.any()}}), FIELD_TAG_COMMON);
    biu_object *inst = createGCObject(f.state, true, (biu_ptr)cls, nullptr, 1);
    object_set_field(inst, 0, (biu_ptr)mkFuncObj(f.state, nextDesc), FIELD_TAG_COMMON);

    f.ctx.exception = nullptr;
    CHECK(biu_iter_new(&f.ctx, (biu_ptr)inst) == nullptr); // 不满足任一接口
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_iter_done(&f.ctx, (biu_ptr)inst)); // 缺 done
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Iter.MemberNotCallable", "[iter]")
{
    IterTestFixture f;
    // done 成员不是函数对象（是普通 bytes）→ 置错
    biu_object *cls = createGCObject(f.state, true, f.anchor(BIU_BUILTIN_CLASS), nullptr, BIU_CLASS_MEMBERS_BASE + 2);
    cls->extendType = BIU_CLASS_EXTEND_TYPE;
    object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(f.state, "mock.NotFunc"), FIELD_TAG_COMMON);
    object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD,
                     (biu_ptr)mkMemberIndex(f.state,
                                            {{"next", f.any()}, {"done", f.anchor(BIU_BUILTIN_BOOL)}}),
                     FIELD_TAG_COMMON);
    biu_object *inst = createGCObject(f.state, true, (biu_ptr)cls, nullptr, 2);
    object_set_field(inst, 0, (biu_ptr)mkBytes(f.state, "not-a-function"), FIELD_TAG_COMMON);
    object_set_field(inst, 1, (biu_ptr)mkBytes(f.state, "not-a-function"), FIELD_TAG_COMMON);

    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_iter_done(&f.ctx, (biu_ptr)inst));
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 6. 不复制函数对象、不改写 self 槽
//    self 槽在**初始化**时填充（biu_new 给 __init__ 挂实例，type_sys.c §7），
//    调用过程只读它来解析 Self 约束 —— 故协议原语直接调用成员本人。
// ---------------------------------------------------------------------------
TEST_CASE("Iter.NoFunctionObjectCopy", "[iter]")
{
    IterTestFixture f;
    auto a = f.makeIterator(1);
    biu_object *storedNext = (biu_object *)biu_slot_ptr(((biu_object *)a.inst)->body[0]);
    REQUIRE(storedNext != nullptr);

    CHECK(biu_iter_done(&f.ctx, (biu_ptr)a.inst) == false);
    CHECK(biu_iter_next(&f.ctx, (biu_ptr)a.inst) != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    // 被调对象就是实例成员槽里那个函数对象本身（没有复制品）
    CHECK(g_calls.calleeOfNext == (biu_ptr)storedNext);
}

TEST_CASE("Iter.SelfSlotReadOnly", "[iter]")
{
    IterTestFixture f;
    auto a = f.makeIterator(1);
    biu_object *storedNext = (biu_object *)biu_slot_ptr(((biu_object *)a.inst)->body[0]);
    REQUIRE(storedNext != nullptr);

    // 模拟初始化阶段的填充（biu_new 的做法）：self 槽挂上实例
    object_set_field(storedNext, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)a.inst, FIELD_TAG_COMMON);

    CHECK(biu_iter_done(&f.ctx, (biu_ptr)a.inst) == false);
    CHECK(biu_iter_next(&f.ctx, (biu_ptr)a.inst) != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    // 调用过程读到初始化时填的 self，且**不修改**它
    CHECK(g_calls.selfOfNext == (biu_ptr)a.inst);
    CHECK(biu_slot_ptr(storedNext->body[BIU_FUNC_OBJ_SELF_FIELD]) == (biu_ptr)a.inst);
}

TEST_CASE("Iter.SelfStaysUnsetWhenUninitialized", "[iter]")
{
    // 初始化阶段没填 self（mock 迭代器就是这种情形）→ 原语也不替调用方挂它
    IterTestFixture f;
    auto a = f.makeIterator(1);
    biu_object *storedNext = (biu_object *)biu_slot_ptr(((biu_object *)a.inst)->body[0]);
    REQUIRE(storedNext != nullptr);
    REQUIRE(biu_slot_ptr(storedNext->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);

    CHECK(biu_iter_done(&f.ctx, (biu_ptr)a.inst) == false);
    CHECK(biu_iter_next(&f.ctx, (biu_ptr)a.inst) != nullptr);
    REQUIRE(f.ctx.exception == nullptr);

    CHECK(g_calls.selfOfNext == nullptr);
    CHECK(biu_slot_ptr(storedNext->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
}
