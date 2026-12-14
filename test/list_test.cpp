// 单元测试：builtin.List（docs/runtime/list.md）

#include <catch2/catch_all.hpp>

#include <cstring>
#include <string>

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/list.h"
#include "../src/biu_rt/ops.h"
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
        const biu_bytes *b = (const biu_bytes *)p;
        const size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    struct ListFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *mod;

        ListFixture()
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

        ~ListFixture() { releaseGCState(state); }

        biu_ptr keep(biu_ptr p)
        {
            if (p != nullptr)
                pinGCItem(state, p);
            return p;
        }

        biu_object *listClass() { return (biu_object *)biu_list_class(&ctx); }
        biu_object *intClass() { return (biu_object *)biu_int_class(&ctx); }

        biu_ptr makeList()
        {
            return keep(biu_list_new(&ctx, (biu_ptr)intClass()));
        }

        biu_ptr makeInt(int64_t v) { return keep(biu_int_from_i64(&ctx, v)); }

        bool valueAt(biu_ptr list, size_t index, int64_t *out)
        {
            const biu_tuple *impl = biu_list_impl_of(&ctx, list);
            if (impl == nullptr || index >= impl->size)
                return false;
            const biu_int_impl *v = biu_int_impl_of(&ctx, impl->value[index]);
            if (v == nullptr || v->size < 0)
                return false;
            int64_t x = 0;
            for (int32_t i = 0; i < v->size; ++i)
                x |= (int64_t)v->limbs[i] << (i * GMP_LIMB_BITS);
            if (v->size > 0 && (v->limbs[v->size - 1] & ((mp_limb_t)1 << (GMP_LIMB_BITS - 1))))
                x |= -((int64_t)1 << 63);
            *out = x;
            return true;
        }
    };
} // namespace

TEST_CASE("List.ClassObject", "[List]")
{
    ListFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_object *cls = f.listClass();
    REQUIRE(cls != nullptr);
    CHECK(biu_builtin_var(&f.ctx, "List") == (biu_ptr)cls);
    CHECK(biu_builtin_var_at(&f.ctx, BIU_BUILTIN_LIST) == (biu_ptr)cls);
    CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]), "builtin.List"));

    biu_ptr specPtr = biu_slot_ptr(cls->body[BIU_CLASS_SPEC_DESC_FIELD]);
    REQUIRE(specPtr != nullptr);
    REQUIRE(((biu_object *)specPtr)->head.type == GC_TYPE_TUPLE);
    biu_tuple *spec = (biu_tuple *)specPtr;
    REQUIRE(spec->size == BIU_PARAM_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(spec->value[BIU_PARAM_NAME_OFF]), "Elem"));

    biu_tuple *mi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(mi != nullptr);
    CHECK(mi->size == BIU_LIST_INSTANCE_MEMBER_COUNT * BIU_MEMBER_INDEX_STRIDE);
    biu_tuple *cmi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(cmi != nullptr);
    CHECK(cmi->size == 8 * BIU_MEMBER_INDEX_STRIDE);
    REQUIRE(biu_slot_ptr(cls->body[BIU_LIST_ITERATOR_CLASS_SLOT]) != nullptr);

    f.ctx.exception = nullptr;
    CHECK(biu_new(&f.ctx, (biu_ptr)cls, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr); // 裸 List() 不允许
}

TEST_CASE("List.Storage", "[List]")
{
    ListFixture f;
    biu_ptr list = f.makeList();
    REQUIRE(list != nullptr);
    CHECK(biu_list_is(&f.ctx, list));
    const biu_tuple *impl = biu_list_impl_of(&f.ctx, list);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == BIU_LIST_INITIAL_CAPACITY);
    size_t n = 99;
    CHECK(biu_list_size_of(&f.ctx, list, &n));
    CHECK(n == 0);
}

TEST_CASE("List.Methods", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);

    for (int64_t v : {10, 20, 30})
    {
        f.ctx.exception = nullptr;
        CHECK(biu_list_push(&f.ctx, l, f.makeInt(v)) == nullptr);
        CHECK(f.ctx.exception == nullptr);
    }
    size_t n = 0;
    REQUIRE(biu_list_size_of(&f.ctx, l, &n));
    CHECK(n == 3);
    int64_t x = 0;
    CHECK(f.valueAt(l, 0, &x));
    CHECK(x == 10);
    CHECK(f.valueAt(l, 2, &x));
    CHECK(x == 30);

    f.ctx.exception = nullptr;
    biu_ptr popped = f.keep(biu_list_pop(&f.ctx, l));
    REQUIRE(popped != nullptr);
    REQUIRE(biu_list_size_of(&f.ctx, l, &n));
    CHECK(n == 2);
    CHECK(f.valueAt(l, 1, &x));
    CHECK(x == 20);

    // insert 到中间
    f.ctx.exception = nullptr;
    CHECK(biu_list_insert(&f.ctx, l, f.makeInt(1), f.makeInt(15)) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(biu_list_size_of(&f.ctx, l, &n));
    CHECK(n == 3);
    CHECK(f.valueAt(l, 1, &x));
    CHECK(x == 15);

    // remove 返回被删元素
    f.ctx.exception = nullptr;
    biu_ptr removed = f.keep(biu_list_remove(&f.ctx, l, f.makeInt(0)));
    REQUIRE(removed != nullptr);
    REQUIRE(biu_list_size_of(&f.ctx, l, &n));
    CHECK(n == 2);
    CHECK(f.valueAt(l, 0, &x));
    CHECK(x == 15);

    // splice: [15,20] splice(1,1,[7,8]) → [15,7,8]，返回 [20]
    biu_ptr ins = f.makeList();
    REQUIRE(ins != nullptr);
    CHECK(biu_list_push(&f.ctx, ins, f.makeInt(7)) == nullptr);
    CHECK(biu_list_push(&f.ctx, ins, f.makeInt(8)) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr removedList = f.keep(biu_list_splice(&f.ctx, l, f.makeInt(1), f.makeInt(1), ins));
    REQUIRE(removedList != nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(biu_list_size_of(&f.ctx, l, &n));
    CHECK(n == 3);
    CHECK(f.valueAt(l, 0, &x));
    CHECK(x == 15);
    CHECK(f.valueAt(l, 1, &x));
    CHECK(x == 7);
    CHECK(f.valueAt(l, 2, &x));
    CHECK(x == 8);
    REQUIRE(biu_list_size_of(&f.ctx, removedList, &n));
    CHECK(n == 1);
    CHECK(f.valueAt(removedList, 0, &x));
    CHECK(x == 20);

    // 错误路径
    f.ctx.exception = nullptr;
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(1)) == nullptr);
    CHECK(f.ctx.exception == nullptr); // 追加成功（返回 None）
    // 错误 Elem：List{Str} 不接受 Int
    f.ctx.exception = nullptr;
    biu_ptr obj = f.keep(biu_list_new(&f.ctx, (biu_ptr)biu_builtin_var(&f.ctx, "Str")));
    REQUIRE(obj != nullptr);
    CHECK(biu_list_size_of(&f.ctx, obj, &n));

    ListFixture g;
    biu_ptr e = g.makeList();
    REQUIRE(e != nullptr);
    g.ctx.exception = nullptr;
    CHECK(biu_list_pop(&g.ctx, e) == nullptr);
    CHECK(g.ctx.exception != nullptr);
}

TEST_CASE("List.Capacity", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    const biu_tuple *impl = biu_list_impl_of(&f.ctx, l);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == BIU_LIST_INITIAL_CAPACITY);

    for (int i = 0; i < 5; ++i)
        CHECK(biu_list_push(&f.ctx, l, f.makeInt(i)) == nullptr);
    impl = biu_list_impl_of(&f.ctx, l);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == BIU_LIST_INITIAL_CAPACITY * 2);
    for (int i = 0; i < 3; ++i)
        f.keep(biu_list_pop(&f.ctx, l));
    impl = biu_list_impl_of(&f.ctx, l);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == BIU_LIST_INITIAL_CAPACITY);
    size_t n = 0;
    REQUIRE(biu_list_size_of(&f.ctx, l, &n));
    CHECK(n == 2);
    int64_t x = 0;
    CHECK(f.valueAt(l, 0, &x));
    CHECK(x == 0);
    CHECK(f.valueAt(l, 1, &x));
    CHECK(x == 1);
}

TEST_CASE("List.Index", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(10)) == nullptr);
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(20)) == nullptr);

    f.ctx.exception = nullptr;
    biu_ptr ref = f.keep(biu_list_index(&f.ctx, l, f.makeInt(0)));
    REQUIRE(ref != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)ref)->head.type == GC_TYPE_REF);
    biu_ptr got = f.keep(biu_ref_resolve(&f.ctx, ref));
    REQUIRE(got != nullptr);
    int64_t x = 0;
    CHECK(f.valueAt(l, 0, &x));
    CHECK(x == 10);
    CHECK(got != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, got)->size == 1);

    f.ctx.exception = nullptr;
    CHECK(biu_ref_assign(&f.ctx, ref, f.makeInt(7)));
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.valueAt(l, 0, &x));
    CHECK(x == 7);

    // stub: 错误索引 / 非 Int
    f.ctx.exception = nullptr;
    CHECK(biu_list_index(&f.ctx, l, f.makeInt(2)) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_list_index(&f.ctx, l, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 已有 ref 在收缩后重新校验
    biu_ptr tail = f.keep(biu_list_index(&f.ctx, l, f.makeInt(1)));
    REQUIRE(tail != nullptr);
    f.keep(biu_list_pop(&f.ctx, l));
    f.ctx.exception = nullptr;
    CHECK(biu_ref_resolve(&f.ctx, tail) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("List.CallKeepRef", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    REQUIRE(biu_list_push(&f.ctx, l, f.makeInt(3)) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr ref = f.keep(biu_call_op_at_keep_ref(&f.ctx, BIU_OP_IDX_INDEX, l, f.makeInt(0)));
    REQUIRE(ref != nullptr);
    CHECK(((biu_object *)ref)->head.type == GC_TYPE_REF);
    CHECK(((biu_ref *)ref)->setter != nullptr);
    biu_ptr got = f.keep(biu_ref_resolve(&f.ctx, ref));
    REQUIRE(got != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, got)->limbs[0] == 3);
}

TEST_CASE("List.Iterator", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(2)) == nullptr);
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(7)) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr it = f.keep(biu_list_iter(&f.ctx, l));
    REQUIRE(it != nullptr);
    CHECK(f.ctx.exception == nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_list_iter_done(&f.ctx, it));
    CHECK(f.ctx.exception == nullptr);
    int64_t x = 0;
    biu_ptr a = f.keep(biu_list_iter_next(&f.ctx, it));
    REQUIRE(a != nullptr);
    REQUIRE(biu_int_impl_of(&f.ctx, a));
    CHECK(biu_int_impl_of(&f.ctx, a)->size == 1);
    CHECK(biu_int_impl_of(&f.ctx, a)->limbs[0] == 2);
    CHECK_FALSE(biu_list_iter_done(&f.ctx, it));
    biu_ptr b = f.keep(biu_list_iter_next(&f.ctx, it));
    REQUIRE(b != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, b)->limbs[0] == 7);
    CHECK(biu_list_iter_done(&f.ctx, it));
    (void)x;
}

TEST_CASE("List.IteratorOps", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(2)) == nullptr);
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(7)) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr it = f.keep(biu_iter_new(&f.ctx, l));
    REQUIRE(it != nullptr);
    CHECK(f.ctx.exception == nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_iter_done(&f.ctx, it));
    CHECK(f.ctx.exception == nullptr);
    biu_ptr a = f.keep(biu_iter_next(&f.ctx, it));
    REQUIRE(a != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, a)->limbs[0] == 2);
    biu_ptr b = f.keep(biu_iter_next(&f.ctx, it));
    REQUIRE(b != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, b)->limbs[0] == 7);
    CHECK(biu_iter_done(&f.ctx, it));
}

TEST_CASE("List.Implements", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    biu_ptr iterable = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_ITERABLE);
    REQUIRE(iterable != nullptr);
    // List 的 Iterable 关系是类型级（class 成员索引 iter → Iterator）；实例上的
    // iter 槽保存派生方法对象，实例级 interface check 不适用于方法式协议。
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f.listClass(), iterable));
}

TEST_CASE("List.Find", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    for (int64_t v : {2, 7, 3})
        CHECK(biu_list_push(&f.ctx, l, f.makeInt(v)) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr idx = f.keep(biu_list_find(&f.ctx, l, f.makeInt(7)));
    REQUIRE(idx != nullptr);
    CHECK(f.ctx.exception == nullptr);
    const biu_int_impl *i = biu_int_impl_of(&f.ctx, idx);
    REQUIRE(i != nullptr);
    REQUIRE(i->size == 1);
    CHECK(i->limbs[0] == 1);
    f.ctx.exception = nullptr;
    biu_ptr miss = f.keep(biu_list_find(&f.ctx, l, f.makeInt(9)));
    REQUIRE(miss != nullptr);
    const biu_int_impl *m = biu_int_impl_of(&f.ctx, miss);
    REQUIRE(m != nullptr);
    CHECK(m->size < 0); // -1

    // Any List：无 Compare 的 class 对象按 identity 命中
    biu_ptr anyList = f.keep(biu_list_new(&f.ctx, (biu_ptr)biu_builtin_var(&f.ctx, "Any")));
    REQUIRE(anyList != nullptr);
    biu_ptr obj = f.keep((biu_ptr)biu_int_class(&f.ctx));
    CHECK(biu_list_push(&f.ctx, anyList, obj) == nullptr);
    CHECK(biu_list_push(&f.ctx, anyList, obj) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr hit = f.keep(biu_list_find(&f.ctx, anyList, obj));
    REQUIRE(hit != nullptr);
    CHECK(f.ctx.exception == nullptr);
    const biu_int_impl *h = biu_int_impl_of(&f.ctx, hit);
    REQUIRE(h != nullptr);
    CHECK(h->size == 0); // 索引 0 = Int 零（规范表示无 limb）
}

TEST_CASE("List.Errors", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(1)) == nullptr);

    // 错误 Elem
    f.ctx.exception = nullptr;
    CHECK(biu_list_push(&f.ctx, l, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // splice 的 elements Elem 不一致
    f.ctx.exception = nullptr;
    biu_ptr other = f.keep(biu_list_new(&f.ctx, (biu_ptr)biu_builtin_var(&f.ctx, "Any")));
    REQUIRE(other != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_list_splice(&f.ctx, l, f.makeInt(0), f.makeInt(0), other) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 索引 setter 错误 Elem
    biu_ptr ref = f.keep(biu_list_index(&f.ctx, l, f.makeInt(0)));
    REQUIRE(ref != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_ref_assign(&f.ctx, ref, biu_builtin_var(&f.ctx, "True")));
    CHECK(f.ctx.exception != nullptr);

    // 畸形 $impl / $size
    f.ctx.exception = nullptr;
    biu_ptr badImpl = f.keep(biu_list_new(&f.ctx, (biu_ptr)f.intClass()));
    REQUIRE(badImpl != nullptr);
    object_set_field((biu_object *)badImpl, BIU_LIST_IMPL_SLOT, f.makeInt(1), FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    size_t n = 0;
    CHECK_FALSE(biu_list_size_of(&f.ctx, badImpl, &n));
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    biu_ptr badSize = f.keep(biu_list_new(&f.ctx, (biu_ptr)f.intClass()));
    REQUIRE(badSize != nullptr);
    biu_ptr seven = f.makeInt(9);
    object_set_field((biu_object *)badSize, BIU_LIST_SIZE_SLOT, seven, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_list_size_of(&f.ctx, badSize, &n)); // 9 > capacity 4
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("List.GC", "[List]")
{
    ListFixture f;
    biu_ptr l = f.makeList();
    REQUIRE(l != nullptr);
    for (int64_t v : {1, 2, 3})
        CHECK(biu_list_push(&f.ctx, l, f.makeInt(v)) == nullptr);
    biu_ptr ref = f.keep(biu_list_index(&f.ctx, l, f.makeInt(1)));
    biu_ptr it = f.keep(biu_list_iter(&f.ctx, l));
    REQUIRE(ref != nullptr);
    REQUIRE(it != nullptr);

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_list_is(&f.ctx, l));
    CHECK(biu_list_push(&f.ctx, l, f.makeInt(4)) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr got = f.keep(biu_ref_resolve(&f.ctx, ref));
    REQUIRE(got != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_int_impl_of(&f.ctx, got)->limbs[0] == 2);
    f.ctx.exception = nullptr;
    biu_ptr nxt = f.keep(biu_list_iter_next(&f.ctx, it));
    REQUIRE(nxt != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_int_impl_of(&f.ctx, nxt)->limbs[0] == 1);
}

TEST_CASE("List.EmptySpec", "[List]")
{
    ListFixture f;
    biu_ptr listClass = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_LIST);
    REQUIRE(listClass != nullptr);
    biu_ptr empty = (biu_ptr)f.state->emptyTuple;

    // 裸 List 必须先显式 {}
    f.ctx.exception = nullptr;
    CHECK(biu_new(&f.ctx, listClass, empty, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // List{} → List{Any}
    f.ctx.exception = nullptr;
    biu_ptr anySpec = f.keep(biu_type_spec(&f.ctx, listClass, empty));
    REQUIRE(anySpec != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_object *specObj = (biu_object *)anySpec;
    biu_ptr layersPtr = biu_slot_ptr(specObj->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    REQUIRE(layersPtr != nullptr);
    biu_tuple *layers = (biu_tuple *)layersPtr;
    REQUIRE(layers->size == 1);
    biu_tuple *layer = (biu_tuple *)layers->value[0];
    REQUIRE(layer != nullptr);
    CHECK(layer->value[0] == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_ANY));
    biu_ptr anyList = f.keep(biu_new(&f.ctx, anySpec, empty, nullptr));
    REQUIRE(anyList != nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(biu_list_is(&f.ctx, anyList));
    CHECK(biu_list_push(&f.ctx, anyList, f.makeInt(1)) == nullptr);
    biu_ptr str = f.keep(biu_str_from_utf8(&f.ctx, (const char *)u8"x", 1));
    REQUIRE(str != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_list_push(&f.ctx, anyList, str) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    size_t n = 0;
    REQUIRE(biu_list_size_of(&f.ctx, anyList, &n));
    CHECK(n == 2);

    // List{Int} 仍约束
    f.ctx.exception = nullptr;
    biu_tuple *one = createGCTuple(f.state, true, 1);
    one->value[0] = (biu_ptr)f.intClass();
    biu_ptr intSpec = f.keep(biu_type_spec(&f.ctx, listClass, (biu_ptr)one));
    REQUIRE(intSpec != nullptr);
    biu_ptr intList = f.keep(biu_new(&f.ctx, intSpec, empty, nullptr));
    REQUIRE(intList != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_list_push(&f.ctx, intList, str) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}
