// 单元测试：builtin.Str（docs/runtime/string.md）
//
// 本轮先覆盖 UTF-8 辅助（src/biu_rt/utf8.h）；Str class / 方法 / 运算符 /
// 迭代器与字面量 lowering 由后续任务扩展本文件与 JIT 测试。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <vector>

#include "utf8.h"

namespace
{
    std::vector<uint8_t> bytes(std::initializer_list<uint8_t> values)
    {
        return std::vector<uint8_t>(values);
    }
}

TEST_CASE("Str.Utf8", "[Str]")
{
    uint32_t cp = 0;
    size_t pos = 0;

    // ASCII / 两字节 / 三字节 / 四字节 / NUL
    {
        const auto data = bytes({'A'});
        pos = 0;
        CHECK(biu_utf8_decode_one(data.data(), data.size(), &pos, &cp));
        CHECK(cp == 0x41);
        CHECK(pos == 1);
        CHECK(biu_utf8_validate(data.data(), data.size()));
    }
    {
        const auto data = bytes({0xC3, 0xA9}); // é
        pos = 0;
        CHECK(biu_utf8_decode_one(data.data(), data.size(), &pos, &cp));
        CHECK(cp == 0xE9);
        CHECK(pos == 2);
        CHECK(biu_utf8_validate(data.data(), data.size()));
    }
    {
        const auto data = bytes({0xE2, 0x82, 0xAC}); // €
        pos = 0;
        CHECK(biu_utf8_decode_one(data.data(), data.size(), &pos, &cp));
        CHECK(cp == 0x20AC);
        CHECK(pos == 3);
        CHECK(biu_utf8_validate(data.data(), data.size()));
    }
    {
        const auto data = bytes({0xF0, 0x9F, 0x98, 0x80}); // 😀
        pos = 0;
        CHECK(biu_utf8_decode_one(data.data(), data.size(), &pos, &cp));
        CHECK(cp == 0x1F600);
        CHECK(pos == 4);
        CHECK(biu_utf8_validate(data.data(), data.size()));
    }
    {
        const auto data = bytes({0x00});
        pos = 0;
        CHECK(biu_utf8_decode_one(data.data(), data.size(), &pos, &cp));
        CHECK(cp == 0);
        CHECK(pos == 1);
        CHECK(biu_utf8_validate(data.data(), data.size()));
    }

    // 非法序列：过长、代理、越界、截断、孤立 continuation、非法首字节
    for (const auto &data : {
             bytes({0xC0, 0x80}),
             bytes({0xC1, 0xBF}),
             bytes({0xE0, 0x80, 0x80}),
             bytes({0xED, 0xA0, 0x80}),
             bytes({0xF0, 0x80, 0x80, 0x80}),
             bytes({0xF4, 0x90, 0x80, 0x80}),
             bytes({0xE2, 0x82}),
             bytes({0x80}),
             bytes({0xFF}),
         })
    {
        CHECK_FALSE(biu_utf8_validate(data.data(), data.size()));
        pos = 0;
        CHECK_FALSE(biu_utf8_decode_one(data.data(), data.size(), &pos, &cp));
        CHECK(pos == 0);
    }

    // 编码：合法 scalar 产出规范 UTF-8；代理 / 越界拒绝
    uint8_t out[4] = {};
    CHECK(biu_utf8_encode(0x41, out) == 1);
    CHECK(out[0] == 0x41);
    CHECK(biu_utf8_encode(0xE9, out) == 2);
    CHECK(out[0] == 0xC3);
    CHECK(out[1] == 0xA9);
    CHECK(biu_utf8_encode(0x20AC, out) == 3);
    CHECK(biu_utf8_encode(0x1F600, out) == 4);
    CHECK(biu_utf8_encode(0xD800, out) == 0);
    CHECK(biu_utf8_encode(0x110000, out) == 0);
}

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/ops.h"
#include "../src/biu_rt/str.h"

extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    static bool bytesEqCStr(biu_ptr p, const char *s)
    {
        if (p == nullptr || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)p;
        const size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    struct StrFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *mod;

        StrFixture()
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

        ~StrFixture() { releaseGCState(state); }

        biu_object *strClass() { return (biu_object *)biu_str_class(&ctx); }

        biu_ptr makeStr(const char *data, size_t len)
        {
            biu_ptr p = biu_str_from_utf8(&ctx, data, len);
            if (p != nullptr)
                pinGCItem(state, p);
            return p;
        }
    };
} // namespace

TEST_CASE("Str.FromUtf8", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);

    // 空串 / ASCII / NUL / 多字节
    biu_ptr empty = f.makeStr(nullptr, 0);
    REQUIRE(empty != nullptr);
    const biu_bytes *impl = biu_str_impl_of(&f.ctx, empty);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == 0);

    biu_ptr a = f.makeStr("A", 1);
    REQUIRE(a != nullptr);
    impl = biu_str_impl_of(&f.ctx, a);
    REQUIRE(impl != nullptr);
    REQUIRE(impl->size == 1);
    CHECK(impl->value[0] == 'A');

    const char nul[] = {'x', '\0', 'y'};
    biu_ptr n = f.makeStr(nul, sizeof(nul));
    REQUIRE(n != nullptr);
    impl = biu_str_impl_of(&f.ctx, n);
    REQUIRE(impl != nullptr);
    REQUIRE(impl->size == 3);
    CHECK(impl->value[1] == 0);

    const char eacute[] = "\xC3\xA9";
    biu_ptr e = f.makeStr(eacute, 2);
    REQUIRE(e != nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 非法 UTF-8
    const char bad[] = "\xFF";
    f.ctx.exception = nullptr;
    CHECK(biu_str_from_utf8(&f.ctx, bad, 1) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Builtin.StrClass", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_object *cls = f.strClass();
    REQUIRE(cls != nullptr);
    CHECK(biu_builtin_var(&f.ctx, "Str") == (biu_ptr)cls);
    CHECK(biu_builtin_var_at(&f.ctx, BIU_BUILTIN_STR) == (biu_ptr)cls);
    CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(cls->type == (biu_ptr)biu_builtin_var(&f.ctx, "Class"));
    CHECK(bytesEqCStr(biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]), "builtin.Str"));

    // 5 个实例成员：$impl / dup / length / size / iter
    biu_tuple *mi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(mi != nullptr);
    REQUIRE(mi->size == 5 * BIU_MEMBER_INDEX_STRIDE);
    const char *instNames[] = {"$impl", "dup", "length", "size", "iter"};
    for (size_t i = 0; i < 5; ++i)
        CHECK(bytesEqCStr(biu_slot_ptr(mi->value[i * BIU_MEMBER_INDEX_STRIDE]), instNames[i]));

    // 6 个公开类成员 + 隐藏迭代器 class
    biu_tuple *cmi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(cmi != nullptr);
    REQUIRE(cmi->size == 6 * BIU_MEMBER_INDEX_STRIDE);
    const char *classNames[] = {"char", "order", "dup", "length", "size", "iter"};
    const char *fnNames[] = {"builtin.Str.char", "builtin.Str.order", "builtin.Str.dup",
                             "builtin.Str.length", "builtin.Str.size", "builtin.Str.iter"};
    for (size_t i = 0; i < 6; ++i)
    {
        CHECK(bytesEqCStr(biu_slot_ptr(cmi->value[i * BIU_MEMBER_INDEX_STRIDE]), classNames[i]));
        biu_object *fn = (biu_object *)biu_slot_ptr(cls->body[BIU_STR_CLASS_CHAR_SLOT + i]);
        REQUIRE(fn != nullptr);
        REQUIRE(fn->type != nullptr);
        CHECK(bytesEqCStr(biu_slot_ptr(((biu_object *)fn->type)->body[BIU_FUNC_NAME_FIELD]),
                          fnNames[i]));
    }

    biu_object *iterCls = (biu_object *)biu_slot_ptr(cls->body[BIU_STR_ITERATOR_CLASS_SLOT]);
    REQUIRE(iterCls != nullptr);
    CHECK(iterCls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(bytesEqCStr(biu_slot_ptr(iterCls->body[BIU_CLASS_NAME_FIELD]), "builtin.Str.Iterator"));
    biu_tuple *iterCmi =
        (biu_tuple *)biu_slot_ptr(iterCls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(iterCmi != nullptr);
    REQUIRE(iterCmi->size == 2 * BIU_MEMBER_INDEX_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(iterCmi->value[0]), "next"));
    CHECK(bytesEqCStr(biu_slot_ptr(iterCmi->value[2]), "done"));

    // Str() → 空串 + 四个方法对象
    biu_ptr inst = biu_new(&f.ctx, (biu_ptr)cls, (biu_ptr)f.state->emptyTuple, nullptr);
    REQUIRE(inst != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    const biu_bytes *impl = biu_str_impl_of(&f.ctx, inst);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == 0);
    for (int slot : {BIU_STR_DUP_SLOT, BIU_STR_LENGTH_SLOT, BIU_STR_SIZE_SLOT, BIU_STR_ITER_SLOT})
    {
        biu_object *fn = (biu_object *)biu_slot_ptr(((biu_object *)inst)->body[slot]);
        REQUIRE(fn != nullptr);
        REQUIRE(fn->type != nullptr);
    }
}

namespace
{
    static bool strBytesEq(biu_ptr p, const char *expected, size_t len)
    {
        if (p == nullptr || ((biu_object *)p)->head.type != GC_TYPE_OBJECT)
            return false;
        biu_ptr payload = biu_slot_ptr(((biu_object *)p)->body[BIU_STR_IMPL_SLOT]);
        if (payload == nullptr || ((biu_object *)payload)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)payload;
        return b->size == len && (len == 0 || memcmp(b->value, expected, len) == 0);
    }

    static bool intEqU64(runtime_ctx *ctx, biu_ptr p, uint64_t expected)
    {
        const biu_int_impl *impl = biu_int_impl_of(ctx, p);
        if (impl == nullptr || impl->size < 0)
            return false;
        if ((size_t)impl->size > sizeof(uint64_t) / sizeof(mp_limb_t))
            return false;
        uint64_t value = 0;
        for (size_t i = 0; i < (size_t)impl->size; ++i)
            value |= (uint64_t)impl->limbs[i] << (i * GMP_LIMB_BITS);
        return value == expected;
    }
}

TEST_CASE("Str.CharOrder", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);

    auto makeInt = [&](int64_t v) {
        biu_ptr p = biu_int_from_i64(&f.ctx, v);
        REQUIRE(p != nullptr);
        pinGCItem(f.state, p);
        return p;
    };

    biu_ptr a = biu_str_char(&f.ctx, makeInt(65));
    REQUIRE(a != nullptr);
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(strBytesEq(a, "A", 1));
    pinGCItem(f.state, a);

    biu_ptr emoji = biu_str_char(&f.ctx, makeInt(0x1F600));
    REQUIRE(emoji != nullptr);
    CHECK(strBytesEq(emoji, "\xF0\x9F\x98\x80", 4));
    pinGCItem(f.state, emoji);

    biu_ptr nul = biu_str_char(&f.ctx, makeInt(0));
    REQUIRE(nul != nullptr);
    CHECK(strBytesEq(nul, "\0", 1));
    pinGCItem(f.state, nul);

    const char ex[] = "\xC3\xA9x";
    biu_ptr s = f.makeStr(ex, sizeof(ex) - 1);
    REQUIRE(s != nullptr);
    biu_ptr order = biu_str_order(&f.ctx, s);
    REQUIRE(order != nullptr);
    CHECK(intEqU64(&f.ctx, order, 0xE9));
    pinGCItem(f.state, order);
    order = biu_str_order(&f.ctx, emoji);
    REQUIRE(order != nullptr);
    CHECK(intEqU64(&f.ctx, order, 0x1F600));
    pinGCItem(f.state, order);

    // 非法码点 / 非 Int / 空串 order
    for (int64_t bad : {int64_t(-1), int64_t(0xD800), int64_t(0x110000)})
    {
        f.ctx.exception = nullptr;
        CHECK(biu_str_char(&f.ctx, makeInt(bad)) == nullptr);
        CHECK(f.ctx.exception != nullptr);
    }
    f.ctx.exception = nullptr;
    CHECK(biu_str_char(&f.ctx, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    biu_ptr empty = f.makeStr(nullptr, 0);
    f.ctx.exception = nullptr;
    CHECK(biu_str_order(&f.ctx, empty) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Str.LengthSizeDup", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);

    const char ex[] = "\xC3\xA9"; // é
    biu_ptr s = f.makeStr(ex, sizeof(ex) - 1);
    REQUIRE(s != nullptr);
    biu_ptr len = biu_str_length(&f.ctx, s);
    biu_ptr size = biu_str_size(&f.ctx, s);
    REQUIRE(len != nullptr);
    REQUIRE(size != nullptr);
    CHECK(intEqU64(&f.ctx, len, 1));
    CHECK(intEqU64(&f.ctx, size, 2));
    pinGCItem(f.state, len);
    pinGCItem(f.state, size);

    const char emojiA[] = "\xF0\x9F\x98\x80" "a";
    biu_ptr s2 = f.makeStr(emojiA, sizeof(emojiA) - 1);
    REQUIRE(s2 != nullptr);
    len = biu_str_length(&f.ctx, s2);
    size = biu_str_size(&f.ctx, s2);
    REQUIRE(len != nullptr);
    REQUIRE(size != nullptr);
    CHECK(intEqU64(&f.ctx, len, 2));
    CHECK(intEqU64(&f.ctx, size, 5));

    biu_ptr ab = f.makeStr("ab", 2);
    REQUIRE(ab != nullptr);
    biu_ptr two = biu_int_from_u64(&f.ctx, 2);
    REQUIRE(two != nullptr);
    pinGCItem(f.state, two);
    biu_ptr dup = biu_str_dup(&f.ctx, ab, two);
    REQUIRE(dup != nullptr);
    CHECK(strBytesEq(dup, "abab", 4));
    pinGCItem(f.state, dup);

    biu_ptr zero = biu_int_from_u64(&f.ctx, 0);
    REQUIRE(zero != nullptr);
    pinGCItem(f.state, zero);
    biu_ptr emptyDup = biu_str_dup(&f.ctx, ab, zero);
    REQUIRE(emptyDup != nullptr);
    CHECK(strBytesEq(emptyDup, "", 0));

    f.ctx.exception = nullptr;
    CHECK(biu_str_dup(&f.ctx, ab, biu_int_from_i64(&f.ctx, -1)) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Str.AddCompareHash", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_object *cls = f.strClass();
    REQUIRE(cls != nullptr);
    biu_ptr table = biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]);
    REQUIRE(table != nullptr);
    CHECK(biu_op_table_check(&f.ctx, table));
    CHECK(f.ctx.exception == nullptr);

    // 只有 Add / Compare / Hash 三个槽位
    biu_tuple *t = (biu_tuple *)table;
    for (int i = 0; i < BIU_OP_COUNT; ++i)
    {
        const bool expected = (i == BIU_OP_IDX_ADD || i == BIU_OP_IDX_COMPARE ||
                               i == BIU_OP_IDX_HASH);
        CHECK((biu_slot_ptr(t->value[i]) != nullptr) == expected);
    }
    const char *opNames[] = {"builtin.Str.add", "builtin.Str.compare", "builtin.Str.hash"};
    const int opIdx[] = {BIU_OP_IDX_ADD, BIU_OP_IDX_COMPARE, BIU_OP_IDX_HASH};
    for (size_t k = 0; k < 3; ++k)
    {
        biu_tuple *list = (biu_tuple *)biu_op_impl_list((biu_ptr)cls, opIdx[k]);
        REQUIRE(list != nullptr);
        biu_object *fn = (biu_object *)biu_slot_ptr(list->value[BIU_OP_IMPL_FUNC_OFF]);
        REQUIRE(fn != nullptr);
        REQUIRE(fn->type != nullptr);
        CHECK(bytesEqCStr(biu_slot_ptr(((biu_object *)fn->type)->body[BIU_FUNC_NAME_FIELD]),
                          opNames[k]));
    }

    biu_ptr abc = f.makeStr("abc", 3);
    biu_ptr def = f.makeStr("def", 3);
    biu_ptr empty = f.makeStr(nullptr, 0);
    REQUIRE(abc != nullptr);
    REQUIRE(def != nullptr);

    biu_ptr added = biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, abc, def);
    REQUIRE(added != nullptr);
    CHECK(strBytesEq(added, "abcdef", 6));
    pinGCItem(f.state, added);
    biu_ptr one = biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, empty, abc);
    REQUIRE(one != nullptr);
    CHECK(strBytesEq(one, "abc", 3));

    // Compare：字典序 / 前缀 / 相等
    auto cmp = [&](biu_ptr a, biu_ptr b) {
        biu_ptr r = biu_call_op_at(&f.ctx, BIU_OP_IDX_COMPARE, a, b);
        REQUIRE(r != nullptr);
        pinGCItem(f.state, r);
        return r;
    };
    biu_ptr ab = f.makeStr("ab", 2);
    biu_ptr abd = f.makeStr("abd", 3);
    // 直接检查 Compare 返回值的符号
    auto signOf = [&](biu_ptr p) {
        const biu_int_impl *impl = biu_int_impl_of(&f.ctx, p);
        REQUIRE(impl != nullptr);
        if (impl->size == 0)
            return 0;
        return impl->size < 0 ? -1 : 1;
    };
    CHECK(signOf(cmp(abc, abd)) < 0);
    CHECK(signOf(cmp(abd, abc)) > 0);
    CHECK(signOf(cmp(abc, abc)) == 0);
    CHECK(signOf(cmp(ab, abc)) < 0);

    // 六比较符经 Compare 映射为 Bool
    struct CmpCase
    {
        biu_op_pos pos;
        bool expected;
    };
    const CmpCase cmpCases[] = {
        {BIU_OP_POS_LT, true},  {BIU_OP_POS_LE, true},  {BIU_OP_POS_GT, false},
        {BIU_OP_POS_GE, false}, {BIU_OP_POS_EQ, false}, {BIU_OP_POS_NEQ, true},
    };
    for (const CmpCase &c : cmpCases)
    {
        biu_ptr sym = biu_op_symbol_at(&f.ctx, c.pos);
        REQUIRE(sym != nullptr);
        biu_ptr r = biu_compare(&f.ctx, sym, abc, abd);
        REQUIRE(r != nullptr);
        CHECK(r == biu_builtin_var_at(&f.ctx, c.expected ? BIU_BUILTIN_TRUE : BIU_BUILTIN_FALSE));
    }
    biu_ptr eq = biu_compare(&f.ctx, biu_op_symbol_at(&f.ctx, BIU_OP_POS_EQ), abc, abc);
    CHECK(eq == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    biu_ptr neq = biu_compare(&f.ctx, biu_op_symbol_at(&f.ctx, BIU_OP_POS_NEQ), abc, abc);
    CHECK(neq == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));

    // Hash：范围、等值、重复
    auto hashOf = [&](biu_ptr s) {
        biu_ptr h = biu_call_op_at(&f.ctx, BIU_OP_IDX_HASH, s, nullptr);
        REQUIRE(h != nullptr);
        pinGCItem(f.state, h);
        const biu_int_impl *impl = biu_int_impl_of(&f.ctx, h);
        REQUIRE(impl != nullptr);
        REQUIRE(impl->size >= 0);
        REQUIRE((size_t)impl->size <= 1);
        return impl->size == 0 ? uint32_t(0) : (uint32_t)impl->limbs[0];
    };
    const uint32_t h1 = hashOf(abc);
    const uint32_t h2 = hashOf(abc);
    CHECK(h1 == h2);
    biu_ptr abc2 = f.makeStr("abc", 3);
    CHECK(hashOf(abc2) == h1);
    CHECK(hashOf(empty) < 0x100000000ull);

    // 非 Str / 未实现运算符
    biu_ptr oneInt = biu_int_from_i64(&f.ctx, 1);
    REQUIRE(oneInt != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, abc, oneInt) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_COMPARE, abc, oneInt) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_NEG, abc, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Str.Iterator", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    const char src[] = "a\xC3\xA9\xF0\x9F\x98\x80"; // a é 😀
    biu_ptr s = f.makeStr(src, sizeof(src) - 1);
    REQUIRE(s != nullptr);
    biu_ptr lenBefore = biu_str_length(&f.ctx, s);
    biu_ptr sizeBefore = biu_str_size(&f.ctx, s);
    REQUIRE(lenBefore != nullptr);
    REQUIRE(sizeBefore != nullptr);
    pinGCItem(f.state, lenBefore);
    pinGCItem(f.state, sizeBefore);

    biu_ptr it = biu_str_iter(&f.ctx, s);
    REQUIRE(it != nullptr);
    pinGCItem(f.state, it);
    biu_object *iterCls = (biu_object *)biu_class_of(((biu_object *)it)->type);
    REQUIRE(iterCls != nullptr);
    CHECK(bytesEqCStr(biu_slot_ptr(iterCls->body[BIU_CLASS_NAME_FIELD]), "builtin.Str.Iterator"));
    biu_tuple *iterCmi =
        (biu_tuple *)biu_slot_ptr(iterCls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(iterCmi != nullptr);
    REQUIRE(iterCmi->size == 2 * BIU_MEMBER_INDEX_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(iterCmi->value[0]), "next"));
    CHECK(bytesEqCStr(biu_slot_ptr(iterCmi->value[2]), "done"));

    // 描述名
    const char *expectedNames[] = {"builtin.Str.Iterator.next", "builtin.Str.Iterator.done"};
    const int classSlots[] = {BIU_STR_ITER_CLASS_NEXT_SLOT, BIU_STR_ITER_CLASS_DONE_SLOT};
    for (size_t i = 0; i < 2; ++i)
    {
        biu_object *fn = (biu_object *)biu_slot_ptr(iterCls->body[classSlots[i]]);
        REQUIRE(fn != nullptr);
        REQUIRE(fn->type != nullptr);
        CHECK(bytesEqCStr(biu_slot_ptr(((biu_object *)fn->type)->body[BIU_FUNC_NAME_FIELD]),
                          expectedNames[i]));
    }

    CHECK_FALSE(biu_str_iter_done(&f.ctx, it));
    biu_ptr c1 = biu_str_iter_next(&f.ctx, it);
    REQUIRE(c1 != nullptr);
    CHECK(strBytesEq(c1, "a", 1));
    pinGCItem(f.state, c1);
    biu_ptr c2 = biu_str_iter_next(&f.ctx, it);
    REQUIRE(c2 != nullptr);
    CHECK(strBytesEq(c2, "\xC3\xA9", 2));
    pinGCItem(f.state, c2);
    biu_ptr c3 = biu_str_iter_next(&f.ctx, it);
    REQUIRE(c3 != nullptr);
    CHECK(strBytesEq(c3, "\xF0\x9F\x98\x80", 4));
    pinGCItem(f.state, c3);
    CHECK(biu_str_iter_done(&f.ctx, it));
    f.ctx.exception = nullptr;
    CHECK(biu_str_iter_next(&f.ctx, it) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 原 Str 不变
    biu_ptr lenAfter = biu_str_length(&f.ctx, s);
    biu_ptr sizeAfter = biu_str_size(&f.ctx, s);
    REQUIRE(lenAfter != nullptr);
    REQUIRE(sizeAfter != nullptr);
    CHECK(intEqU64(&f.ctx, lenAfter, 3));
    CHECK(intEqU64(&f.ctx, sizeAfter, 7));

    // 两个迭代器独立
    biu_ptr a = biu_str_iter(&f.ctx, s);
    biu_ptr b = biu_str_iter(&f.ctx, s);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    pinGCItem(f.state, a);
    pinGCItem(f.state, b);
    biu_ptr a1 = biu_str_iter_next(&f.ctx, a);
    biu_ptr b1 = biu_str_iter_next(&f.ctx, b);
    REQUIRE(a1 != nullptr);
    REQUIRE(b1 != nullptr);
    CHECK(strBytesEq(a1, "a", 1));
    CHECK(strBytesEq(b1, "a", 1));
    pinGCItem(f.state, a1);
    pinGCItem(f.state, b1);
    biu_ptr a2 = biu_str_iter_next(&f.ctx, a);
    REQUIRE(a2 != nullptr);
    CHECK(strBytesEq(a2, "\xC3\xA9", 2));
    pinGCItem(f.state, a2);

    // 空串立即 done
    biu_ptr empty = f.makeStr(nullptr, 0);
    biu_ptr emptyIt = biu_str_iter(&f.ctx, empty);
    REQUIRE(emptyIt != nullptr);
    CHECK(biu_str_iter_done(&f.ctx, emptyIt));

    // builtin.Iterable 判定与 ops 三原语
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)f.strClass(), biu_builtin_var(&f.ctx, "Iterable")));
    biu_ptr viaOps = biu_iter_new(&f.ctx, s);
    REQUIRE(viaOps != nullptr);
    pinGCItem(f.state, viaOps);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_iter_done(&f.ctx, viaOps));
    CHECK(f.ctx.exception == nullptr);
    biu_ptr viaNext = biu_iter_next(&f.ctx, viaOps);
    REQUIRE(viaNext != nullptr);
    CHECK(strBytesEq(viaNext, "a", 1));
}

TEST_CASE("Str.Errors", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_object *cls = f.strClass();
    biu_ptr s = f.makeStr("abc", 3);
    biu_ptr notStr = biu_int_from_i64(&f.ctx, 1);
    REQUIRE(notStr != nullptr);

    auto expectError = [&](biu_ptr result) {
        CHECK(result == nullptr);
        CHECK(f.ctx.exception != nullptr);
    };

    // 非 Str：所有需要 Str 的操作失败
    for (int op = 0; op < 3; ++op)
    {
        f.ctx.exception = nullptr;
        if (op == 0)
            expectError(biu_str_order(&f.ctx, notStr));
        else if (op == 1)
            expectError(biu_str_length(&f.ctx, notStr));
        else
            expectError(biu_str_size(&f.ctx, notStr));
    }
    for (int op = 0; op < 6; ++op)
    {
        f.ctx.exception = nullptr;
        if (op == 0)
            expectError(biu_str_dup(&f.ctx, notStr, biu_int_from_i64(&f.ctx, 1)));
        else if (op == 1)
            expectError(biu_str_add(&f.ctx, notStr, s));
        else if (op == 2)
            expectError(biu_str_compare(&f.ctx, notStr, s));
        else if (op == 3)
        {
            uint32_t h = 0;
            CHECK_FALSE(biu_str_hash32(&f.ctx, notStr, &h));
            CHECK(f.ctx.exception != nullptr);
        }
        else if (op == 4)
            expectError(biu_str_iter(&f.ctx, notStr));
        else
            expectError((biu_ptr)biu_str_impl_of(&f.ctx, notStr));
    }

    // 缺失 $impl / 非 bytes / 非法 UTF-8
    biu_object *missing = createGCObject(f.state, true, (biu_ptr)cls, nullptr, 5);
    f.ctx.exception = nullptr;
    CHECK(biu_str_impl_of(&f.ctx, (biu_ptr)missing) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    biu_object *nonBytes = createGCObject(f.state, true, (biu_ptr)cls, nullptr, 5);
    biu_ptr payloadInt = biu_int_from_i64(&f.ctx, 7);
    REQUIRE(payloadInt != nullptr);
    pinGCItem(f.state, payloadInt);
    object_set_field(nonBytes, BIU_STR_IMPL_SLOT, (biu_ptr)payloadInt, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    expectError(biu_str_size(&f.ctx, (biu_ptr)nonBytes));

    biu_bytes *badBytes = createGCBytes(f.state, true, 1);
    badBytes->value[0] = 0xFF;
    biu_object *badUtf8 = createGCObject(f.state, true, (biu_ptr)cls, nullptr, 5);
    object_set_field(badUtf8, BIU_STR_IMPL_SLOT, (biu_ptr)badBytes, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK(intEqU64(&f.ctx, biu_str_size(&f.ctx, (biu_ptr)badUtf8), 1)); // size 不校验 UTF-8
    for (int op = 0; op < 4; ++op)
    {
        f.ctx.exception = nullptr;
        if (op == 0)
            expectError(biu_str_length(&f.ctx, (biu_ptr)badUtf8));
        else if (op == 1)
            expectError(biu_str_order(&f.ctx, (biu_ptr)badUtf8));
        else if (op == 2)
            expectError(biu_str_iter(&f.ctx, (biu_ptr)badUtf8));
        else
        {
            uint32_t h = 0;
            CHECK_FALSE(biu_str_hash32(&f.ctx, (biu_ptr)badUtf8, &h));
            CHECK(f.ctx.exception != nullptr);
        }
    }
}

TEST_CASE("Str.GC", "[Str]")
{
    StrFixture f;
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr s = f.makeStr("ab\xC3\xA9", 4); // abé
    REQUIRE(s != nullptr);
    biu_ptr ab = f.makeStr("ab", 2);
    REQUIRE(ab != nullptr);
    biu_ptr lenBefore = biu_str_length(&f.ctx, s);
    REQUIRE(lenBefore != nullptr);
    pinGCItem(f.state, lenBefore);
    biu_ptr hashBefore = biu_call_op_at(&f.ctx, BIU_OP_IDX_HASH, s, nullptr);
    REQUIRE(hashBefore != nullptr);
    pinGCItem(f.state, hashBefore);

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    CHECK(biu_str_is(&f.ctx, s));
    biu_ptr lenAfter = biu_str_length(&f.ctx, s);
    REQUIRE(lenAfter != nullptr);
    CHECK(intEqU64(&f.ctx, lenAfter, 3));
    biu_ptr added = biu_str_add(&f.ctx, ab, s);
    REQUIRE(added != nullptr);
    CHECK(strBytesEq(added, "abab\xC3\xA9", 6));
    pinGCItem(f.state, added);
    biu_ptr cmp = biu_str_compare(&f.ctx, ab, s);
    REQUIRE(cmp != nullptr);
    biu_ptr hashAfter = biu_call_op_at(&f.ctx, BIU_OP_IDX_HASH, s, nullptr);
    REQUIRE(hashAfter != nullptr);
    biu_ptr hashCmp = biu_int_compare(&f.ctx, hashAfter, hashBefore);
    REQUIRE(hashCmp != nullptr);
    CHECK(intEqU64(&f.ctx, hashCmp, 0)); // 相同实例、相同内容
    biu_ptr it = biu_str_iter(&f.ctx, s);
    REQUIRE(it != nullptr);
    biu_ptr c = biu_str_iter_next(&f.ctx, it);
    REQUIRE(c != nullptr);
    CHECK(strBytesEq(c, "a", 1));
    CHECK(f.ctx.exception == nullptr);
}
