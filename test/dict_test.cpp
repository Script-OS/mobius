// 单元测试：builtin.Dict（docs/runtime/dict.md）

#include <catch2/catch_all.hpp>

#include <cstring>
#include <string>

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/dict.h"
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
        const biu_bytes *b = (biu_bytes *)p;
        const size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    struct DictFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *mod;

        DictFixture()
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

        ~DictFixture() { releaseGCState(state); }

        biu_ptr keep(biu_ptr p)
        {
            if (p != nullptr)
                pinGCItem(state, p);
            return p;
        }

        biu_object *dictClass() { return (biu_object *)biu_dict_class(&ctx); }
        biu_object *intClass() { return (biu_object *)biu_int_class(&ctx); }

        biu_ptr makeInt(int64_t v) { return keep(biu_int_from_i64(&ctx, v)); }
        biu_ptr makeStr(const char *s) { return keep(biu_str_from_utf8(&ctx, s, strlen(s))); }

        bool strEq(biu_ptr p, const char *s)
        {
            const biu_bytes *b = biu_str_impl_of(&ctx, p);
            if (b == nullptr)
                return false;
            const size_t len = strlen(s);
            return b->size == len && memcmp(b->value, s, len) == 0;
        }

        biu_ptr makeDict()
        {
            return keep(biu_dict_new(&ctx, (biu_ptr)intClass(), (biu_ptr)biu_builtin_var(&ctx, "Str")));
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

TEST_CASE("Dict.ClassObject", "[Dict]")
{
    DictFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_object *cls = f.dictClass();
    REQUIRE(cls != nullptr);
    CHECK(biu_builtin_var(&f.ctx, "Dict") == (biu_ptr)cls);
    CHECK(biu_builtin_var_at(&f.ctx, BIU_BUILTIN_DICT) == (biu_ptr)cls);
    CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]), "builtin.Dict"));

    biu_tuple *spec = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_SPEC_DESC_FIELD]);
    REQUIRE(spec != nullptr);
    REQUIRE(spec->size == 2 * BIU_PARAM_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(spec->value[BIU_PARAM_NAME_OFF]), "Key"));
    CHECK(bytesEqCStr(biu_slot_ptr(spec->value[BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF]), "Value"));

    biu_tuple *mi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(mi != nullptr);
    CHECK(mi->size == BIU_DICT_INSTANCE_MEMBER_COUNT * BIU_MEMBER_INDEX_STRIDE);
    biu_tuple *cmi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(cmi != nullptr);
    CHECK(cmi->size == 6 * BIU_MEMBER_INDEX_STRIDE);
    REQUIRE(biu_slot_ptr(cls->body[BIU_DICT_ITERATOR_CLASS_SLOT]) != nullptr);

    f.ctx.exception = nullptr;
    CHECK(biu_new(&f.ctx, (biu_ptr)cls, (biu_ptr)f.state->emptyTuple, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr); // 裸 Dict() 不允许

    f.ctx.exception = nullptr;
    biu_ptr emptySpec = f.keep(biu_type_spec(&f.ctx, (biu_ptr)cls, (biu_ptr)f.state->emptyTuple));
    REQUIRE(emptySpec != nullptr); // Dict{} ≡ Dict{Any, Any}
    CHECK(f.ctx.exception == nullptr);
    biu_object *emptySpecObj = (biu_object *)emptySpec;
    biu_ptr layersPtr = biu_slot_ptr(emptySpecObj->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    REQUIRE(layersPtr != nullptr);
    biu_tuple *layers = (biu_tuple *)layersPtr;
    REQUIRE(layers->size == 1);
    biu_tuple *layer = (biu_tuple *)layers->value[0];
    REQUIRE(layer != nullptr);
    REQUIRE(layer->size == 2);
    CHECK(layer->value[0] == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_ANY));
    CHECK(layer->value[1] == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_ANY));
}

TEST_CASE("Dict.Storage", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    CHECK(biu_dict_is(&f.ctx, dict));
    biu_object *impl = biu_dict_impl_of(&f.ctx, dict);
    REQUIRE(impl != nullptr);
    CHECK(impl->extendType == BIU_HASH_MAP_EXTEND_TYPE);
    CHECK(biu_hash_map_size(impl) == 0);
}

TEST_CASE("Dict.Methods", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    biu_ptr one = f.makeInt(1);
    biu_ptr two = f.makeInt(2);
    biu_ptr a = f.makeStr("a");
    biu_ptr b = f.makeStr("b");

    CHECK(biu_dict_insert(&f.ctx, dict, one, a) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_dict_insert(&f.ctx, dict, two, b) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    f.ctx.exception = nullptr;
    CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(1), f.makeStr("dup")) == nullptr);
    CHECK(f.ctx.exception != nullptr); // 重复 key 错误
    f.ctx.exception = nullptr;

    biu_ptr has1 = f.keep(biu_dict_has(&f.ctx, dict, f.makeInt(1)));
    REQUIRE(has1 != nullptr);
    CHECK(has1 == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    biu_ptr has9 = f.keep(biu_dict_has(&f.ctx, dict, f.makeInt(9)));
    REQUIRE(has9 != nullptr);
    CHECK(has9 == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));

    size_t n = 0;
    (void)n;
    biu_ptr size = f.keep(biu_dict_size(&f.ctx, dict));
    REQUIRE(size != nullptr);
    CHECK(f.intValue(size) == 2);

    f.ctx.exception = nullptr;
    biu_ptr removed = f.keep(biu_dict_remove(&f.ctx, dict, f.makeInt(1)));
    REQUIRE(removed != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.strEq(removed, "a"));

    f.ctx.exception = nullptr;
    CHECK(biu_dict_remove(&f.ctx, dict, f.makeInt(1)) == nullptr);
    CHECK(f.ctx.exception == nullptr); // 缺失 key = None，不置错

    biu_ptr size2 = f.keep(biu_dict_size(&f.ctx, dict));
    REQUIRE(size2 != nullptr);
    CHECK(f.intValue(size2) == 1);
}

TEST_CASE("Dict.Find", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(3), f.makeStr("x")) == nullptr);
    CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(1), f.makeStr("y")) == nullptr);
    CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(2), f.makeStr("z")) == nullptr);

    f.ctx.exception = nullptr;
    biu_ptr found = f.keep(biu_dict_find(&f.ctx, dict, f.makeStr("y")));
    REQUIRE(found != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.intValue(found) == 1);

    f.ctx.exception = nullptr;
    CHECK(biu_dict_find(&f.ctx, dict, f.makeStr("nope")) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // Value 无 Compare：identity fallback
    biu_ptr anyDict = f.keep(biu_dict_new(&f.ctx, (biu_ptr)f.intClass(),
                                          (biu_ptr)biu_builtin_var(&f.ctx, "Any")));
    REQUIRE(anyDict != nullptr);
    biu_ptr obj = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_OPERATOR);
    CHECK(biu_dict_insert(&f.ctx, anyDict, f.makeInt(7), obj) == nullptr);
    f.ctx.exception = nullptr;
    biu_ptr foundObj = f.keep(biu_dict_find(&f.ctx, anyDict, obj));
    REQUIRE(foundObj != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(f.intValue(foundObj) == 7);
}

TEST_CASE("Dict.Put", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    CHECK(biu_dict_put(&f.ctx, dict, f.makeInt(1), f.makeStr("a")) == nullptr);
    CHECK(biu_dict_put(&f.ctx, dict, f.makeInt(1), f.makeStr("b")) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_ptr sz = f.keep(biu_dict_size(&f.ctx, dict));
    REQUIRE(sz != nullptr);
    CHECK(f.intValue(sz) == 1);
    biu_ptr ref = f.keep(biu_dict_index(&f.ctx, dict, f.makeInt(1)));
    REQUIRE(ref != nullptr);
    biu_ptr got = f.keep(biu_ref_resolve(&f.ctx, ref));
    REQUIRE(got != nullptr);
    CHECK(f.strEq(got, "b"));

    // 非 Hashable key：upsert 也必须失败且不改表
    biu_ptr anyDict = f.keep(biu_dict_new(&f.ctx, (biu_ptr)f.intClass(),
                                          (biu_ptr)biu_builtin_var(&f.ctx, "Any")));
    REQUIRE(anyDict != nullptr);
    biu_ptr op = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_OPERATOR);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_put(&f.ctx, anyDict, op, f.makeInt(1)) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Dict.Index", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    biu_ptr key = f.makeInt(1);

    // 缺失读取：None，不置错
    f.ctx.exception = nullptr;
    biu_ptr ref0 = f.keep(biu_dict_index(&f.ctx, dict, key));
    REQUIRE(ref0 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_ref_resolve(&f.ctx, ref0) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 写入 upsert
    CHECK(biu_ref_assign(&f.ctx, ref0, f.makeStr("one")));
    CHECK(f.ctx.exception == nullptr);
    biu_ptr ref1 = f.keep(biu_dict_index(&f.ctx, dict, f.makeInt(1)));
    REQUIRE(ref1 != nullptr);
    biu_ptr got = f.keep(biu_ref_resolve(&f.ctx, ref1));
    REQUIRE(got != nullptr);
    CHECK(f.strEq(got, "one"));

    // 覆盖
    CHECK(biu_ref_assign(&f.ctx, ref1, f.makeStr("uno")));
    biu_ptr got2 = f.keep(biu_ref_resolve(&f.ctx, f.keep(biu_dict_index(&f.ctx, dict, f.makeInt(1)))));
    REQUIRE(got2 != nullptr);
    CHECK(f.strEq(got2, "uno"));

    // 非法 Value
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_ref_assign(&f.ctx, ref1, f.makeInt(7)));
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Dict.KeyTypeChecks", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict(); // Dict{Int, Str}
    REQUIRE(dict != nullptr);
    biu_ptr wrongKey = f.makeStr("x");
    biu_ptr value = f.makeStr("v");

    f.ctx.exception = nullptr;
    CHECK(biu_dict_insert(&f.ctx, dict, wrongKey, value) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_has(&f.ctx, dict, wrongKey) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_remove(&f.ctx, dict, wrongKey) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_put(&f.ctx, dict, wrongKey, value) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_index(&f.ctx, dict, wrongKey) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    biu_ptr sz0 = f.keep(biu_dict_size(&f.ctx, dict));
    REQUIRE(sz0 != nullptr);
    CHECK(f.intValue(sz0) == 0); // 失败路径不修改 Dict

    // Value 约束检查保持不变：正确 Key、错误 Value 仍失败。
    f.ctx.exception = nullptr;
    CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(1), f.makeInt(7)) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(1), value) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // Dict{Any, Str}：Any 不限制 Key 类型，Hashable Str 可正常使用。
    biu_ptr anyDict = f.keep(biu_dict_new(&f.ctx, biu_builtin_var(&f.ctx, "Any"),
                                          biu_builtin_var(&f.ctx, "Str")));
    REQUIRE(anyDict != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_insert(&f.ctx, anyDict, wrongKey, value) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_dict_has(&f.ctx, anyDict, wrongKey) ==
          biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    biu_ptr ref = f.keep(biu_dict_index(&f.ctx, anyDict, wrongKey));
    REQUIRE(ref != nullptr);
    biu_ptr got = f.keep(biu_ref_resolve(&f.ctx, ref));
    REQUIRE(got != nullptr);
    CHECK(f.strEq(got, "v"));
    biu_ptr removed = f.keep(biu_dict_remove(&f.ctx, anyDict, wrongKey));
    REQUIRE(removed != nullptr);
    CHECK(f.strEq(removed, "v"));
}

TEST_CASE("Dict.Iterator", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    for (int64_t k : {3, 1, 2})
        CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(k), f.makeStr("v")) == nullptr);

    biu_ptr it = f.keep(biu_dict_iter(&f.ctx, dict));
    REQUIRE(it != nullptr);
    CHECK_FALSE(biu_dict_iter_done(&f.ctx, it));
    int64_t order[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        biu_ptr k = f.keep(biu_dict_iter_next(&f.ctx, it));
        REQUIRE(k != nullptr);
        order[i] = f.intValue(k);
    }
    CHECK(order[0] == 3);
    CHECK(order[1] == 1);
    CHECK(order[2] == 2);
    CHECK(biu_dict_iter_done(&f.ctx, it));

    biu_ptr empty = f.makeDict();
    REQUIRE(empty != nullptr);
    biu_ptr emptyIt = f.keep(biu_dict_iter(&f.ctx, empty));
    REQUIRE(emptyIt != nullptr);
    CHECK(biu_dict_iter_done(&f.ctx, emptyIt));
}

TEST_CASE("Dict.Errors", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    // 非 Hashable key：Operator 枚举对象没有 Hash 实现
    biu_ptr nonHashable = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_OPERATOR);
    REQUIRE(nonHashable != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_insert(&f.ctx, dict, nonHashable, f.makeStr("x")) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 畸形 $impl
    biu_ptr bad = f.makeDict();
    REQUIRE(bad != nullptr);
    object_set_field((biu_object *)bad, BIU_DICT_IMPL_SLOT, f.makeInt(1), FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK(biu_dict_size(&f.ctx, bad) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Dict.GC", "[Dict]")
{
    DictFixture f;
    biu_ptr dict = f.makeDict();
    REQUIRE(dict != nullptr);
    CHECK(biu_dict_insert(&f.ctx, dict, f.makeInt(1), f.makeStr("one")) == nullptr);
    biu_ptr ref = f.keep(biu_dict_index(&f.ctx, dict, f.makeInt(1)));
    biu_ptr it = f.keep(biu_dict_iter(&f.ctx, dict));
    REQUIRE(ref != nullptr);
    REQUIRE(it != nullptr);
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    biu_ptr got = f.keep(biu_ref_resolve(&f.ctx, ref));
    REQUIRE(got != nullptr);
    CHECK(f.strEq(got, "one"));
    biu_ptr key = f.keep(biu_dict_iter_next(&f.ctx, it));
    REQUIRE(key != nullptr);
    CHECK(f.intValue(key) == 1);
}
