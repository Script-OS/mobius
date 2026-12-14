// 单元测试：builtin.Set（docs/runtime/set.md）

#include <catch2/catch_all.hpp>

#include <cstring>
#include <vector>

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/builtin_var_enum.h"
#include "../src/biu_rt/list.h"
#include "../src/biu_rt/set.h"
#include "../src/biu_rt/str.h"
#include "../src/biu_rt/type_sys.h"

extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    static bool bytesEqCStr(biu_ptr p, const char *s)
    {
        if (p == nullptr || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
            return false;
        const biu_bytes *b = (biu_bytes *)p;
        const size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    struct SetFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *mod;

        SetFixture()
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

        ~SetFixture() { releaseGCState(state); }

        biu_ptr keep(biu_ptr p)
        {
            if (p != nullptr)
                pinGCItem(state, p);
            return p;
        }

        biu_object *setClass() { return (biu_object *)biu_set_class(&ctx); }
        biu_object *intClass() { return (biu_object *)biu_int_class(&ctx); }
        biu_ptr any() { return biu_builtin_var(&ctx, "Any"); }
        biu_ptr makeInt(int64_t v) { return keep(biu_int_from_i64(&ctx, v)); }
        biu_ptr makeStr(const char *s) { return keep(biu_str_from_utf8(&ctx, s, strlen(s))); }

        biu_ptr makeSet(biu_ptr elemType = nullptr)
        {
            return keep(biu_set_new(&ctx, elemType == nullptr ? any() : elemType));
        }

        int64_t intValue(biu_ptr p)
        {
            const biu_int_impl *v = biu_int_impl_of(&ctx, p);
            REQUIRE(v != nullptr);
            REQUIRE(v->size <= 1);
            if (v->size == 0)
                return 0;
            return static_cast<int64_t>(v->limbs[0]);
        }
    };
} // namespace

TEST_CASE("Set.ClassObject", "[Set]")
{
    SetFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_object *cls = f.setClass();
    REQUIRE(cls != nullptr);
    CHECK(biu_builtin_var(&f.ctx, "Set") == (biu_ptr)cls);
    CHECK(biu_builtin_var_at(&f.ctx, BIU_BUILTIN_SET) == (biu_ptr)cls);
    CHECK((size_t)BIU_BUILTIN_SET == 26);
    CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]), "builtin.Set"));

    biu_tuple *spec = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_SPEC_DESC_FIELD]);
    REQUIRE(spec != nullptr);
    REQUIRE(spec->size == BIU_PARAM_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(spec->value[BIU_PARAM_NAME_OFF]), "Elem"));
    CHECK(biu_slot_ptr(spec->value[BIU_PARAM_DEFAULT_OFF]) != nullptr);

    biu_tuple *mi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(mi != nullptr);
    CHECK(mi->size == BIU_SET_INSTANCE_MEMBER_COUNT * BIU_MEMBER_INDEX_STRIDE);
    biu_tuple *cmi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(cmi != nullptr);
    CHECK(cmi->size == 6 * BIU_MEMBER_INDEX_STRIDE);
    REQUIRE(biu_slot_ptr(cls->body[BIU_SET_ITERATOR_CLASS_SLOT]) != nullptr);

    // Set{} 等价 Set{Any}；构造器创建空集合。
    biu_ptr emptySpec = f.keep(biu_type_spec(&f.ctx, (biu_ptr)cls, (biu_ptr)f.state->emptyTuple));
    REQUIRE(emptySpec != nullptr);
    biu_object *emptySpecObj = (biu_object *)emptySpec;
    biu_ptr layersPtr = biu_slot_ptr(emptySpecObj->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    REQUIRE(layersPtr != nullptr);
    biu_tuple *layers = (biu_tuple *)layersPtr;
    REQUIRE(layers->size == 1);
    biu_tuple *layer = (biu_tuple *)layers->value[0];
    REQUIRE(layer != nullptr);
    REQUIRE(layer->size == 1);
    CHECK(layer->value[0] == f.any());

    biu_ptr set = f.makeSet();
    REQUIRE(set != nullptr);
    CHECK(biu_set_is(&f.ctx, set));
    CHECK(biu_set_impl_of(&f.ctx, set) != nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, set)) == 0);
}

TEST_CASE("Set.InsertDuplicateAndHashable", "[Set]")
{
    SetFixture f;
    biu_ptr set = f.makeSet(f.any());
    REQUIRE(set != nullptr);

    biu_ptr one = f.makeInt(1);
    CHECK(biu_set_insert(&f.ctx, set, one) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, set)) == 1);

    // 重复元素置错且不改集合。
    biu_ptr oneAgain = f.makeInt(1);
    CHECK(biu_set_insert(&f.ctx, set, oneAgain) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, set)) == 1);
    f.ctx.exception = nullptr;

    // 非 Hashable 元素拒绝。
    biu_ptr list = f.keep(biu_list_new(&f.ctx, f.any()));
    REQUIRE(list != nullptr);
    CHECK(biu_set_insert(&f.ctx, set, list) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, set)) == 1);
    f.ctx.exception = nullptr;

    // Elem 类型约束。
    biu_ptr typed = f.makeSet((biu_ptr)f.intClass());
    REQUIRE(typed != nullptr);
    biu_ptr text = f.makeStr("x");
    CHECK(biu_set_insert(&f.ctx, typed, text) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, typed)) == 0);
}

TEST_CASE("Set.RemoveHasFind", "[Set]")
{
    SetFixture f;
    biu_ptr set = f.makeSet();
    REQUIRE(set != nullptr);
    biu_ptr one = f.makeInt(1);
    biu_ptr two = f.makeInt(2);
    REQUIRE(biu_set_insert(&f.ctx, set, one) == nullptr);
    REQUIRE(biu_set_insert(&f.ctx, set, two) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_ptr hasTwo = biu_set_has(&f.ctx, set, f.makeInt(2));
    REQUIRE(hasTwo != nullptr);
    CHECK(hasTwo == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    biu_ptr hasThree = biu_set_has(&f.ctx, set, f.makeInt(3));
    REQUIRE(hasThree != nullptr);
    CHECK(hasThree == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));

    // find 按值比较，返回集合中存储的元素对象。
    biu_ptr found = biu_set_find(&f.ctx, set, f.makeInt(2));
    CHECK(found == two);
    CHECK(biu_set_find(&f.ctx, set, f.makeInt(3)) == nullptr);
    f.ctx.exception = nullptr;

    // 非 Hashable 查询参数：find 只扫描值，不要求 Hashable。
    biu_ptr list = f.keep(biu_list_new(&f.ctx, f.any()));
    CHECK(biu_set_find(&f.ctx, set, list) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_ptr removed = biu_set_remove(&f.ctx, set, f.makeInt(2));
    CHECK(removed == two);
    CHECK(biu_set_remove(&f.ctx, set, f.makeInt(3)) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, set)) == 1);
}

TEST_CASE("Set.Iterator", "[Set]")
{
    SetFixture f;
    biu_ptr set = f.makeSet();
    REQUIRE(set != nullptr);
    REQUIRE(biu_set_insert(&f.ctx, set, f.makeInt(3)) == nullptr);
    REQUIRE(biu_set_insert(&f.ctx, set, f.makeInt(1)) == nullptr);
    REQUIRE(biu_set_insert(&f.ctx, set, f.makeInt(2)) == nullptr);

    biu_ptr iter = f.keep(biu_set_iter(&f.ctx, set));
    REQUIRE(iter != nullptr);
    CHECK(!biu_set_iter_done(&f.ctx, iter));
    CHECK(f.intValue(biu_set_iter_next(&f.ctx, iter)) == 3);
    CHECK(!biu_set_iter_done(&f.ctx, iter));
    CHECK(f.intValue(biu_set_iter_next(&f.ctx, iter)) == 1);
    CHECK(f.intValue(biu_set_iter_next(&f.ctx, iter)) == 2);
    CHECK(biu_set_iter_done(&f.ctx, iter));

    biu_ptr empty = f.makeSet();
    biu_ptr emptyIter = f.keep(biu_set_iter(&f.ctx, empty));
    REQUIRE(emptyIter != nullptr);
    CHECK(biu_set_iter_done(&f.ctx, emptyIter));
}

TEST_CASE("Set.GC", "[Set]")
{
    SetFixture f;
    biu_ptr set = f.makeSet((biu_ptr)f.intClass());
    REQUIRE(set != nullptr);
    REQUIRE(biu_set_insert(&f.ctx, set, f.makeInt(7)) == nullptr);
    biu_ptr iter = f.keep(biu_set_iter(&f.ctx, set));
    REQUIRE(iter != nullptr);
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, set)) == 1);
    CHECK(f.intValue(biu_set_iter_next(&f.ctx, iter)) == 7);
    CHECK(biu_set_iter_done(&f.ctx, iter));
}

TEST_CASE("Set.Operators", "[Set]")
{
    SetFixture f;
    biu_ptr any = f.any();
    auto make = [&](std::initializer_list<int64_t> values) {
        biu_ptr s = f.makeSet(any);
        for (int64_t v : values)
        {
            REQUIRE(biu_set_insert(&f.ctx, s, f.makeInt(v)) == nullptr);
        }
        REQUIRE(f.ctx.exception == nullptr);
        return s;
    };
    auto collect = [&](biu_ptr s) {
        std::vector<int64_t> out;
        biu_ptr iter = biu_set_iter(&f.ctx, s);
        REQUIRE(iter != nullptr);
        while (!biu_set_iter_done(&f.ctx, iter))
        {
            biu_ptr v = biu_set_iter_next(&f.ctx, iter);
            REQUIRE(v != nullptr);
            out.push_back(f.intValue(v));
        }
        return out;
    };

    biu_ptr a = make({3, 1, 2});
    biu_ptr b = make({2, 3});
    biu_ptr inter = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_AND, a, b));
    REQUIRE(inter != nullptr);
    CHECK(collect(inter) == std::vector<int64_t>{3, 2});
    CHECK(f.intValue(biu_set_size(&f.ctx, a)) == 3);
    CHECK(f.intValue(biu_set_size(&f.ctx, b)) == 2);

    biu_ptr diff = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_SUB, a, b));
    REQUIRE(diff != nullptr);
    CHECK(collect(diff) == std::vector<int64_t>{1});

    biu_ptr x = make({1, 2});
    biu_ptr y = make({2, 3});
    biu_ptr uni = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_OR, x, y));
    REQUIRE(uni != nullptr);
    CHECK(collect(uni) == std::vector<int64_t>{1, 2, 3});
    biu_ptr sym = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_XOR, x, y));
    REQUIRE(sym != nullptr);
    CHECK(collect(sym) == std::vector<int64_t>{1, 3});

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(collect(uni) == std::vector<int64_t>{1, 2, 3});
    CHECK(collect(sym) == std::vector<int64_t>{1, 3});

    biu_ptr empty = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_AND, x, make({4})));
    REQUIRE(empty != nullptr);
    CHECK(f.intValue(biu_set_size(&f.ctx, empty)) == 0);
    CHECK(f.ctx.exception == nullptr);

    // 两操作数必须是相同的 Set{T}。
    biu_ptr typed = f.makeSet((biu_ptr)f.intClass());
    REQUIRE(biu_set_insert(&f.ctx, typed, f.makeInt(1)) == nullptr);
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_AND, typed, x) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // 同 Elem 的 Set{Int} 运算返回 Set{Int}。
    biu_ptr typed2 = f.makeSet((biu_ptr)f.intClass());
    REQUIRE(biu_set_insert(&f.ctx, typed, f.makeInt(2)) == nullptr);
    REQUIRE(biu_set_insert(&f.ctx, typed2, f.makeInt(2)) == nullptr);
    biu_ptr typedInter = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_AND, typed, typed2));
    REQUIRE(typedInter != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_object *interSpec = (biu_object *)((biu_object *)typedInter)->type;
    REQUIRE(interSpec != nullptr);
    biu_ptr interLayersPtr = biu_slot_ptr(interSpec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    REQUIRE(interLayersPtr != nullptr);
    biu_tuple *interLayers = (biu_tuple *)interLayersPtr;
    REQUIRE(interLayers->size == 1);
    biu_tuple *interLayer = (biu_tuple *)interLayers->value[0];
    REQUIRE(interLayer != nullptr);
    REQUIRE(interLayer->size == 1);
    CHECK(interLayer->value[0] == (biu_ptr)f.intClass());
    CHECK(collect(typedInter) == std::vector<int64_t>{2});

    // 非 Set 右操作数按运算符分派失败。
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_AND, a, f.makeInt(1)) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}
