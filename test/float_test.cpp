// 单元测试：builtin.Float（docs/runtime/float.md）

#include <catch2/catch_all.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/flt.h"
#include "../src/biu_rt/ops.h"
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

    struct FloatFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *mod;

        FloatFixture()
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

        ~FloatFixture() { releaseGCState(state); }

        biu_ptr keep(biu_ptr p)
        {
            if (p != nullptr)
                pinGCItem(state, p);
            return p;
        }

        biu_ptr make(double v) { return keep(biu_float_from_double(&ctx, v)); }
        biu_ptr makeInt(int64_t v) { return keep(biu_int_from_i64(&ctx, v)); }

        biu_object *floatClass() { return (biu_object *)biu_float_class(&ctx); }
        biu_object *intClass() { return (biu_object *)biu_int_class(&ctx); }
    };

    static int intCmp(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
    {
        biu_ptr c = biu_int_compare(ctx, a, b);
        if (c == nullptr)
            return 0;
        const biu_int_impl *impl = biu_int_impl_of(ctx, c);
        if (impl == nullptr || impl->size == 0)
            return 0;
        return impl->size > 0 ? 1 : -1;
    }

    static bool intEquals(FloatFixture &f, biu_ptr value, int64_t expected)
    {
        biu_ptr e = biu_int_from_i64(&f.ctx, expected);
        if (e == nullptr)
            return false;
        pinGCItem(f.state, e);
        const bool ok = intCmp(&f.ctx, value, e) == 0;
        unpinGCItem(e);
        return ok;
    }

    static biu_ptr opFn(biu_object *cls, int index)
    {
        biu_ptr tablePtr = biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]);
        if (tablePtr == nullptr || ((biu_object *)tablePtr)->head.type != GC_TYPE_TUPLE)
            return nullptr;
        biu_ptr listPtr = ((biu_tuple *)tablePtr)->value[index];
        if (listPtr == nullptr || ((biu_object *)listPtr)->head.type != GC_TYPE_TUPLE)
            return nullptr;
        return biu_slot_ptr(((biu_tuple *)listPtr)->value[BIU_OP_IMPL_FUNC_OFF]);
    }

    static std::string fnName(biu_ptr fn)
    {
        if (fn == nullptr || ((biu_object *)fn)->head.type != GC_TYPE_OBJECT)
            return {};
        biu_object *desc = (biu_object *)((biu_object *)fn)->type;
        if (desc == nullptr || desc->head.type != GC_TYPE_OBJECT)
            return {};
        biu_ptr name = biu_slot_ptr(desc->body[BIU_FUNC_NAME_FIELD]);
        if (name == nullptr || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
            return {};
        const biu_bytes *b = (const biu_bytes *)name;
        return std::string((const char *)b->value, b->size);
    }
} // namespace

TEST_CASE("Float.ClassObject", "[Float]")
{
    FloatFixture f;
    REQUIRE(f.ctx.exception == nullptr);

    biu_object *cls = f.floatClass();
    REQUIRE(cls != nullptr);
    CHECK(biu_builtin_var(&f.ctx, "Float") == (biu_ptr)cls);
    CHECK(biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FLOAT) == (biu_ptr)cls);
    CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(cls->type == (biu_ptr)biu_builtin_var(&f.ctx, "Class"));
    CHECK(bytesEqCStr(biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]), "builtin.Float"));
    CHECK(cls->size == BIU_CLASS_MEMBERS_BASE);

    biu_tuple *mi = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(mi != nullptr);
    REQUIRE(mi->size == BIU_MEMBER_INDEX_STRIDE);
    CHECK(bytesEqCStr(biu_slot_ptr(mi->value[BIU_MEMBER_INDEX_NAME_OFF]), "$impl"));

    // __prefill 是内部函数；7 个公开用户可调用函数必须为小驼峰。
    biu_ptr prefill = biu_slot_ptr(cls->body[BIU_CLASS_AST_FIELD]);
    REQUIRE(prefill != nullptr);
    CHECK(fnName(prefill) == "builtin.Float.__prefill");

    const int indexes[] = {BIU_OP_IDX_NEG, BIU_OP_IDX_ADD, BIU_OP_IDX_SUB, BIU_OP_IDX_MUL,
                           BIU_OP_IDX_DIV, BIU_OP_IDX_COMPARE, BIU_OP_IDX_CONVERT};
    const char *names[] = {"builtin.Float.neg", "builtin.Float.add", "builtin.Float.sub",
                           "builtin.Float.mul", "builtin.Float.div", "builtin.Float.compare",
                           "builtin.Float.convert"};
    for (size_t i = 0; i < sizeof(indexes) / sizeof(indexes[0]); ++i)
    {
        biu_ptr fn = opFn(cls, indexes[i]);
        REQUIRE(fn != nullptr);
        CHECK(fnName(fn) == names[i]);
    }
    for (int index : {BIU_OP_IDX_INDEX, BIU_OP_IDX_LOGIC_NOT, BIU_OP_IDX_MOD, BIU_OP_IDX_HASH})
        CHECK(opFn(cls, index) == nullptr);

    // Float() = +0.0
    biu_ptr zero = biu_new(&f.ctx, (biu_ptr)cls, (biu_ptr)f.state->emptyTuple, nullptr);
    REQUIRE(zero != nullptr);
    f.keep(zero);
    const biu_bytes *payload = biu_float_impl_of(&f.ctx, zero);
    REQUIRE(payload != nullptr);
    CHECK(payload->size == sizeof(double));
    double d = 1.0;
    CHECK(biu_float_to_double(&f.ctx, zero, &d));
    CHECK(d == 0.0);
    CHECK(!std::signbit(d));
    CHECK(((biu_object *)zero)->size == BIU_FLOAT_INSTANCE_MEMBER_COUNT);
}

TEST_CASE("Float.FromDouble", "[Float]")
{
    FloatFixture f;
    const double values[] = {1.5, -2.25, 0.0, -0.0, INFINITY, -INFINITY, NAN};
    for (const double v : values)
    {
        biu_ptr p = f.make(v);
        REQUIRE(p != nullptr);
        const biu_bytes *impl = biu_float_impl_of(&f.ctx, p);
        REQUIRE(impl != nullptr);
        REQUIRE(impl->size == sizeof(double));
        double out = 0.0;
        REQUIRE(biu_float_to_double(&f.ctx, p, &out));
        if (std::isnan(v))
            CHECK(std::isnan(out));
        else
        {
            CHECK(out == v);
            CHECK(std::signbit(out) == std::signbit(v));
        }
    }
}

TEST_CASE("Float.Arithmetic", "[Float]")
{
    FloatFixture f;
    biu_object *cls = f.floatClass();
    REQUIRE(cls != nullptr);
    biu_ptr a = f.make(1.5);
    biu_ptr b = f.make(2.25);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);

    auto call = [&](int index, biu_ptr x, biu_ptr y) {
        return f.keep(biu_call_op_at(&f.ctx, (biu_op_index)index, x, y));
    };
    biu_ptr add = call(BIU_OP_IDX_ADD, a, b);
    REQUIRE(add != nullptr);
    double d = 0.0;
    REQUIRE(biu_float_to_double(&f.ctx, add, &d));
    CHECK(d == 3.75);
    CHECK(biu_float_to_double(&f.ctx, a, &d));
    CHECK(d == 1.5); // 输入不变

    biu_ptr sub = call(BIU_OP_IDX_SUB, a, b);
    REQUIRE(sub != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, sub, &d));
    CHECK(d == -0.75);

    biu_ptr mul = call(BIU_OP_IDX_MUL, a, b);
    REQUIRE(mul != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, mul, &d));
    CHECK(d == 3.375);

    biu_ptr div = call(BIU_OP_IDX_DIV, a, b);
    REQUIRE(div != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, div, &d));
    CHECK(d == 1.5 / 2.25);

    biu_ptr neg = call(BIU_OP_IDX_NEG, a, nullptr);
    REQUIRE(neg != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, neg, &d));
    CHECK(d == -1.5);

    // 除零：IEEE inf / NaN，且不置错
    biu_ptr one = f.make(1.0);
    biu_ptr zero = f.make(0.0);
    biu_ptr nzero = f.make(-0.0);
    f.ctx.exception = nullptr;
    biu_ptr posInf = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_DIV, one, zero));
    REQUIRE(posInf != nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, posInf, &d));
    CHECK(std::isinf(d));
    CHECK(d > 0);

    biu_ptr negInf = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_DIV, one, nzero));
    REQUIRE(negInf != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, negInf, &d));
    CHECK(std::isinf(d));
    CHECK(d < 0);

    biu_ptr nan = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_DIV, zero, zero));
    REQUIRE(nan != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, nan, &d));
    CHECK(std::isnan(d));

    // 非 Float / 未实现运算符
    biu_ptr i = f.makeInt(1);
    f.ctx.exception = nullptr;
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, a, i) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_call_op_at(&f.ctx, BIU_OP_IDX_MOD, a, b) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Float.Compare", "[Float]")
{
    FloatFixture f;
    biu_ptr trueVal = biu_builtin_var(&f.ctx, "True");
    biu_ptr falseVal = biu_builtin_var(&f.ctx, "False");
    REQUIRE(trueVal != nullptr);
    REQUIRE(falseVal != nullptr);

    auto cmp = [&](biu_op_pos pos, biu_ptr a, biu_ptr b) {
        return f.keep(biu_compare(&f.ctx, biu_op_symbol_at(&f.ctx, pos), a, b));
    };
    biu_ptr one = f.make(1.0);
    biu_ptr two = f.make(2.0);
    biu_ptr negZero = f.make(-0.0);
    biu_ptr posZero = f.make(0.0);
    REQUIRE(one != nullptr);
    REQUIRE(two != nullptr);
    REQUIRE(negZero != nullptr);
    REQUIRE(posZero != nullptr);

    CHECK(cmp(BIU_OP_POS_LT, one, two) == trueVal);
    CHECK(cmp(BIU_OP_POS_LE, two, two) == trueVal);
    CHECK(cmp(BIU_OP_POS_GT, two, one) == trueVal);
    CHECK(cmp(BIU_OP_POS_GE, one, two) == falseVal);
    CHECK(cmp(BIU_OP_POS_EQ, negZero, posZero) == trueVal);
    CHECK(cmp(BIU_OP_POS_NEQ, negZero, posZero) == falseVal);

    biu_ptr pinf = f.make(INFINITY);
    biu_ptr ninf = f.make(-INFINITY);
    REQUIRE(pinf != nullptr);
    REQUIRE(ninf != nullptr);
    CHECK(cmp(BIU_OP_POS_GT, pinf, one) == trueVal);
    CHECK(cmp(BIU_OP_POS_LT, ninf, one) == trueVal);
    CHECK(cmp(BIU_OP_POS_EQ, pinf, pinf) == trueVal);

    biu_ptr nan = f.make(NAN);
    REQUIRE(nan != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_compare(&f.ctx, biu_op_symbol_at(&f.ctx, BIU_OP_POS_LT), nan, one) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    biu_ptr i = f.makeInt(1);
    f.ctx.exception = nullptr;
    // Float 与 Int 各自有 Compare，但都不接受另一种操作数类型：无匹配实现 →
    // == 按对象身份回退（不同对象为 False），不置错。
    CHECK(biu_compare(&f.ctx, biu_op_symbol_at(&f.ctx, BIU_OP_POS_EQ), one, i) == falseVal);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Float.ToInt", "[Float]")
{
    FloatFixture f;
    biu_object *intCls = f.intClass();
    REQUIRE(intCls != nullptr);

    auto conv = [&](biu_ptr v) {
        f.ctx.exception = nullptr;
        return f.keep(biu_call_convert(&f.ctx, v, (biu_ptr)intCls));
    };
    biu_ptr p29 = f.make(2.9);
    biu_ptr n29 = f.make(-2.9);
    biu_ptr zero = f.make(-0.0);
    REQUIRE(p29 != nullptr);
    REQUIRE(n29 != nullptr);
    REQUIRE(zero != nullptr);
    CHECK(intEquals(f, conv(p29), 2));
    CHECK(intEquals(f, conv(n29), -2));
    CHECK(intEquals(f, conv(zero), 0));
    CHECK(conv(p29) != nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 大数：1e20 必须走任意精度 Int，而不是 int64
    biu_ptr big = f.make(1e20);
    REQUIRE(big != nullptr);
    biu_ptr bigInt = conv(big);
    REQUIRE(bigInt != nullptr);
    biu_ptr expected = f.keep(biu_int_from_decimal(&f.ctx, "100000000000000000000", 21));
    REQUIRE(expected != nullptr);
    CHECK(intCmp(&f.ctx, bigInt, expected) == 0);

    // 错误路径
    biu_ptr nan = f.make(NAN);
    biu_ptr inf = f.make(INFINITY);
    biu_ptr nint = f.makeInt(1);
    REQUIRE(nan != nullptr);
    REQUIRE(inf != nullptr);
    REQUIRE(nint != nullptr);
    for (biu_ptr bad : {nan, inf, nint})
    {
        f.ctx.exception = nullptr;
        CHECK(biu_float_to_int(&f.ctx, bad) == nullptr);
        CHECK(f.ctx.exception != nullptr);
    }
}

TEST_CASE("Int.ToFloat", "[Float]")
{
    FloatFixture f;
    biu_object *floatCls = f.floatClass();
    REQUIRE(floatCls != nullptr);

    auto conv = [&](biu_ptr v) {
        f.ctx.exception = nullptr;
        return f.keep(biu_call_convert(&f.ctx, v, (biu_ptr)floatCls));
    };
    biu_ptr two = f.makeInt(2);
    biu_ptr neg = f.makeInt(-3);
    REQUIRE(two != nullptr);
    REQUIRE(neg != nullptr);
    double d = 0.0;
    biu_ptr ftwo = conv(two);
    REQUIRE(ftwo != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, ftwo, &d));
    CHECK(d == 2.0);
    biu_ptr fneg = conv(neg);
    REQUIRE(fneg != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, fneg, &d));
    CHECK(d == -3.0);

    // 2^53 + 1 是 tie，round-to-nearest ties-to-even → 2^53
    biu_ptr tie = f.keep(biu_int_from_u64(&f.ctx, 9007199254740993ull));
    REQUIRE(tie != nullptr);
    biu_ptr ftie = conv(tie);
    REQUIRE(ftie != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, ftie, &d));
    CHECK(d == 9007199254740992.0);

    // 2^53 + 3 也是 tie，ties-to-even → 2^53 + 4
    biu_ptr tieOdd = f.keep(biu_int_from_u64(&f.ctx, 9007199254740995ull));
    REQUIRE(tieOdd != nullptr);
    biu_ptr ftieOdd = conv(tieOdd);
    REQUIRE(ftieOdd != nullptr);
    REQUIRE(biu_float_to_double(&f.ctx, ftieOdd, &d));
    CHECK(d == 9007199254740996.0);

    // 溢出：10^400 超出 double 范围
    std::string huge = "1" + std::string(400, '0');
    biu_ptr big = f.keep(biu_int_from_decimal(&f.ctx, huge.c_str(), huge.size()));
    REQUIRE(big != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_float_from_int(&f.ctx, big) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非 Int
    biu_ptr flt = f.make(1.0);
    f.ctx.exception = nullptr;
    CHECK(biu_float_from_int(&f.ctx, flt) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Float.Errors", "[Float]")
{
    FloatFixture f;
    biu_object *cls = f.floatClass();
    REQUIRE(cls != nullptr);

    biu_ptr inst = f.keep(biu_new(&f.ctx, (biu_ptr)cls, (biu_ptr)f.state->emptyTuple, nullptr));
    REQUIRE(inst != nullptr);

    // 非 bytes
    double d = 0.0;
    biu_ptr intPayload = f.makeInt(7);
    REQUIRE(intPayload != nullptr);
    object_set_field((biu_object *)inst, BIU_FLOAT_IMPL_SLOT, intPayload, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_float_to_double(&f.ctx, inst, &d));
    CHECK(f.ctx.exception != nullptr);

    // 长度错误
    biu_ptr bad = f.keep((biu_ptr)createGCBytes(f.state, false, 7));
    REQUIRE(bad != nullptr);
    object_set_field((biu_object *)inst, BIU_FLOAT_IMPL_SLOT, bad, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_float_to_double(&f.ctx, inst, &d));
    CHECK(f.ctx.exception != nullptr);

    // 缺失
    object_set_field((biu_object *)inst, BIU_FLOAT_IMPL_SLOT, nullptr, FIELD_TAG_COMMON);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_float_to_double(&f.ctx, inst, &d));
    CHECK(f.ctx.exception != nullptr);

    // 非 Float 源
    biu_ptr i = f.makeInt(1);
    f.ctx.exception = nullptr;
    CHECK(biu_float_neg(&f.ctx, i) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 函数描述名纪律（Float 全部名称）
    biu_ptr tablePtr = biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]);
    REQUIRE(tablePtr != nullptr);
    biu_tuple *table = (biu_tuple *)tablePtr;
    REQUIRE(table->size == BIU_OP_COUNT);
    CHECK(fnName(biu_slot_ptr(((biu_tuple *)biu_slot_ptr(table->value[BIU_OP_IDX_ADD]))->value[BIU_OP_IMPL_FUNC_OFF])) ==
          "builtin.Float.add");
    CHECK(fnName(biu_slot_ptr(((biu_tuple *)biu_slot_ptr(table->value[BIU_OP_IDX_CONVERT]))->value[BIU_OP_IMPL_FUNC_OFF])) ==
          "builtin.Float.convert");
}

TEST_CASE("Float.GC", "[Float]")
{
    FloatFixture f;
    biu_ptr a = f.make(1.5);
    biu_ptr b = f.make(2.5);
    biu_object *intCls = f.intClass();
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(intCls != nullptr);

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(biu_float_is(&f.ctx, a));
    CHECK(biu_float_is(&f.ctx, b));

    biu_ptr sum = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, a, b));
    REQUIRE(sum != nullptr);
    double d = 0.0;
    REQUIRE(biu_float_to_double(&f.ctx, sum, &d));
    CHECK(d == 4.0);

    f.ctx.exception = nullptr;
    biu_ptr bint = f.keep(biu_call_convert(&f.ctx, b, (biu_ptr)intCls));
    REQUIRE(bint != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(intEquals(f, bint, 2));

    f.ctx.exception = nullptr;
    biu_ptr bfloat = f.keep(biu_call_convert(&f.ctx, bint, (biu_ptr)f.floatClass()));
    REQUIRE(bfloat != nullptr);
    CHECK(biu_float_to_double(&f.ctx, bfloat, &d));
    CHECK(d == 2.0);
}
