// 单元测试：builtin.Int 大整数类型（docs/runtime/bigint.md + src/biu_rt/bigint.h/.c）
//
// 覆盖（类型定义 + 载荷 + 构造 + 全部数值运算符 + __op_table + biu_new 零值预填充）：
//   1. 类型对象：builtin.Int 是普通 class（extendType = CLASS、type → builtin.Class、
//      成员索引表恰 1 项 `$impl`、__op_table 装配 14 个原生实现、body[5] 装有预填充函数对象）；
//      closure 变量 Int 可经 ctx->builtins 按名解析
//   2. $impl 载荷布局（mpz_t 风格）：`int32_t size` 带符号 limb 数 + 内联 mp_limb_t 数组；
//      零值 = 仅头部；正负号由 size 符号表示
//   3. 构造：biu_int_new（规范化：裁剪高位零 limb、零归 size = 0、容量保留）、
//      from_u64 / from_i64（含 INT64_MIN）
//   4. 载荷校验：长度 / 容量 / 规范化 / 对齐 / 类型不符 → 置错并返回 NULL
//   5. biu_new(builtin.Int) 经成员预填充产出零值实例（Int() = 0）
//   6. 成员索引表生效：biu_get(inst, "$impl") == 实例 body[0]
//   7. GC：两周期收集后实例与载荷仍可读
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../src/biu_rt/bigint.h" // biu_int_* + biu_int_impl（经 call.h 引入 runtime 头）
#include "../src/biu_rt/ops.h"    // biu_get（成员访问用例）

// 标准模块入口声明（layout.md §6.3）：前置声明携带 asm 标签绑定导出符号
extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    // biu_bytes 与 C 字符串比较
    static bool bytesEqCStr(biu_ptr p, const char *s)
    {
        if (p == nullptr || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)p;
        size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    static biu_bytes *makeBytes(GCState *state, const char *text)
    {
        size_t len = strlen(text);
        biu_bytes *b = createGCBytes(state, true, len);
        memcpy(b->value, text, len);
        return b;
    }

    // 夹具：独立 GCState + pin 固定底部帧 + runtime_ctx + 已初始化的 builtin module
    //（init 入口填充 ctx->builtins = module 对象，docs/builtin.md §4）
    struct IntFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *mod;

        IntFixture()
            : state(createGCState()),
              frame(biu_frame_create(state, true, BIU_FRAME_VAR_BASE)),
              ctx(),
              mod(nullptr)
        {
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = frame;

            // 不完全的 module 对象外壳（layout.md §6.2 init 入口的 callee 约定）
            mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
        }

        ~IntFixture()
        {
            releaseGCState(state);
        }

        // 构造结果返回时已解除 pin（与 biu_new 一致）——测试中立即 pin 以防后续分配触发回收
        biu_ptr keep(biu_ptr p)
        {
            if (p != nullptr)
                pinGCItem(state, p);
            return p;
        }

        biu_object *intClass() { return (biu_object *)biu_int_class(&ctx); }

        // 实例的 $impl biu_bytes 载荷长度
        size_t payloadSize(biu_ptr inst)
        {
            biu_ptr p = biu_slot_ptr(((biu_object *)inst)->body[BIU_INT_IMPL_SLOT]);
            return (p != nullptr && ((biu_object *)p)->head.type == GC_TYPE_BYTES)
                       ? ((biu_bytes *)p)->size
                       : (size_t)-1;
        }

        // 手工装配实例（载荷校验用例；payload 由调用方提供）
        biu_ptr makeInstance(biu_ptr payload)
        {
            biu_object *inst = createGCObject(state, true, (biu_ptr)intClass(), nullptr, 1);
            object_set_field(inst, BIU_INT_IMPL_SLOT, payload, FIELD_TAG_COMMON);
            return (biu_ptr)inst;
        }

        // 手工构造 $impl 载荷（size 字段与 limb 内容由调用方给出）
        biu_bytes *makePayload(size_t limbCount, int32_t size, const std::vector<mp_limb_t> &limbs)
        {
            biu_bytes *b = createGCBytes(state, true, sizeof(biu_int_impl) + limbCount * sizeof(mp_limb_t));
            biu_int_impl *impl = (biu_int_impl *)b->value;
            impl->size = size;
            for (size_t i = 0; i < limbs.size() && i < limbCount; ++i)
                impl->limbs[i] = limbs[i];
            return b;
        }
    };

    // uint64 → limb 序列（按 GMP_LIMB_BITS 切分）
    static std::vector<mp_limb_t> limbsOfU64(uint64_t v)
    {
        std::vector<mp_limb_t> out;
#if GMP_LIMB_BITS >= 64
        if (v != 0)
            out.push_back((mp_limb_t)v);
#else
        while (v != 0)
        {
            out.push_back((mp_limb_t)v);
            v >>= GMP_LIMB_BITS;
        }
#endif
        return out;
    }

    // ---- mpz_t oracle（docs/runtime/bigint.md §10：测试代码可用 GMP 高层接口）----
    struct Mpz
    {
        mpz_t v;
        Mpz() { mpz_init(v); }
        ~Mpz() { mpz_clear(v); }
        Mpz(const Mpz &) = delete;
        Mpz &operator=(const Mpz &) = delete;
    };

    // $impl 载荷 → mpz_t（幅值 + 符号；impl 须已经过 biu_int_impl_of 校验）
    static void intToMpz(const biu_int_impl *impl, mpz_t out)
    {
        mpz_set_ui(out, 0);
        const size_t m = impl->size < 0 ? (size_t)(-(int64_t)impl->size) : (size_t)impl->size;
        if (m == 0)
            return;
        mpz_import(out, m, -1, sizeof(mp_limb_t), 0, 0, impl->limbs);
        if (impl->size < 0)
            mpz_neg(out, out);
    }

    // mpz_t → Int 实例（测试输入；沿用 fixture 的 keep 规则）
    static biu_ptr intFromMpz(IntFixture &f, const mpz_t value)
    {
        const size_t m = mpz_size(value);
        std::vector<mp_limb_t> limbs(m == 0 ? 1 : m, 0);
        size_t written = 0;
        if (m != 0)
            mpz_export(limbs.data(), &written, -1, sizeof(mp_limb_t), 0, 0, value);
        return f.keep(biu_int_new(&f.ctx, (int)mpz_sgn(value), written ? limbs.data() : nullptr,
                                  written));
    }

    static std::string mpzToString(const mpz_t v)
    {
        std::vector<char> buf(mpz_sizeinbase(v, 10) + 2, '\0');
        mpz_get_str(buf.data(), 10, v);
        return std::string(buf.data());
    }

    // 断言 Int 实例的数学值 == expected（经 mpz_cmp）
    static void checkIntEqMpz(runtime_ctx *ctx, biu_ptr value, const mpz_t expected,
                             const char *what)
    {
        INFO(what);
        REQUIRE(value != nullptr);
        const biu_int_impl *impl = biu_int_impl_of(ctx, value);
        REQUIRE(impl != nullptr);
        Mpz actual;
        intToMpz(impl, actual.v);
        INFO("actual=" << mpzToString(actual.v) << " expected=" << mpzToString(expected));
        CHECK(mpz_cmp(actual.v, expected) == 0);
    }

    // 断言 compare 返回值的符号（不关心具体幅值）
    static int intCompareValue(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
    {
        biu_ptr r = biu_int_compare(ctx, a, b);
        REQUIRE(r != nullptr);
        const biu_int_impl *impl = biu_int_impl_of(ctx, r);
        REQUIRE(impl != nullptr);
        return (impl->size > 0) - (impl->size < 0);
    }

    // 记录实例当前数值（用于断言操作数未被修改）
    static void snapshotInt(runtime_ctx *ctx, biu_ptr value, mpz_t out)
    {
        const biu_int_impl *impl = biu_int_impl_of(ctx, value);
        REQUIRE(impl != nullptr);
        intToMpz(impl, out);
    }
}

TEST_CASE("Int.ClassObject", "[int]")
{
    IntFixture f;

    // closure 变量 Int 可经 ctx->builtins 按名解析（builtin.md §4）
    biu_ptr clsPtr = biu_int_class(&f.ctx);
    REQUIRE(clsPtr != nullptr);
    CHECK(biu_builtin_var(&f.ctx, "Int") == clsPtr);

    // 普通 class 对象：extendType = CLASS、type → builtin.Class、名称 builtin.Int
    biu_object *cls = (biu_object *)clsPtr;
    CHECK(cls->head.type == GC_TYPE_OBJECT);
    CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
    CHECK(cls->type == biu_builtin_var(&f.ctx, "Class"));
    CHECK(bytesEqCStr(biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]), "builtin.Int"));

    // 唯一成员 $impl：成员索引表恰 1 项，约束槽 NULL（无约束）
    biu_ptr miPtr = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    REQUIRE(miPtr != nullptr);
    REQUIRE(miPtr->type == GC_TYPE_TUPLE);
    biu_tuple *mi = (biu_tuple *)miPtr;
    CHECK(mi->size == BIU_MEMBER_INDEX_STRIDE);
    CHECK(bytesEqCStr(mi->value[BIU_MEMBER_INDEX_NAME_OFF], "$impl"));
    CHECK(biu_slot_ptr(mi->value[BIU_MEMBER_INDEX_TYPE_OFF]) == nullptr);

    // __op_table：17 槽，15 项已装配（Index / LogicNot 留空；Convert → Float），结构通过 §5.2.1 校验
    biu_ptr tablePtr = biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]);
    REQUIRE(tablePtr != nullptr);
    REQUIRE(tablePtr->type == GC_TYPE_TUPLE);
    biu_tuple *table = (biu_tuple *)tablePtr;
    CHECK(table->size == BIU_OP_COUNT);
    int nonNull = 0;
    for (int i = 0; i < BIU_OP_COUNT; ++i)
    {
        biu_ptr listPtr = biu_slot_ptr(table->value[i]);
        if (i == BIU_OP_IDX_INDEX || i == BIU_OP_IDX_LOGIC_NOT)
        {
            CHECK(listPtr == nullptr);
            continue;
        }
        REQUIRE(listPtr != nullptr);
        ++nonNull;
        REQUIRE(((biu_object *)listPtr)->head.type == GC_TYPE_TUPLE);
        biu_tuple *list = (biu_tuple *)listPtr;
        CHECK(list->size == BIU_OP_IMPL_STRIDE);
        biu_ptr left = biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF]);
        biu_ptr right = biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF]);
        biu_ptr fnPtr = biu_slot_ptr(list->value[BIU_OP_IMPL_FUNC_OFF]);
        const int arity = biu_op_arity_of_index(i);
        if (i == BIU_OP_IDX_CONVERT)
        {
            CHECK(left == biu_builtin_var(&f.ctx, "Float")); // Convert 左槽 = 目标类型
            CHECK(right == nullptr);
        }
        else
        {
            CHECK(biu_is_self_type(left)); // 承载侧约束必须是 Self
            if (arity == 1)
                CHECK(right == nullptr);
            else
                CHECK(biu_is_self_type(right));
        }
        REQUIRE(fnPtr != nullptr);
        biu_object *fn = (biu_object *)fnPtr;
        CHECK(fn->head.type == GC_TYPE_OBJECT);
        CHECK(fn->extendType == 0); // 函数对象（不是描述对象）
        CHECK(biu_slot_ptr(fn->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(fn->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == (biu_ptr)cls);
        REQUIRE(fn->type != nullptr);
        biu_object *desc = (biu_object *)fn->type;
        CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
        if (i == BIU_OP_IDX_CONVERT)
            CHECK(biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD]) == biu_builtin_var(&f.ctx, "Float"));
        else
            CHECK(biu_is_self_type(biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD])));
        CHECK(biu_slot_ptr(desc->body[BIU_FUNC_PTR_FIELD]) != nullptr);
        biu_ptr argPtr = biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]);
        REQUIRE(argPtr != nullptr);
        REQUIRE(((biu_object *)argPtr)->head.type == GC_TYPE_TUPLE);
        biu_tuple *args = (biu_tuple *)argPtr;
        CHECK(args->size == (size_t)arity * BIU_PARAM_STRIDE);
        for (int p = 0; p < arity; ++p)
            CHECK(biu_is_self_type(
                biu_slot_ptr(args->value[(size_t)p * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF])));
    }
    CHECK(nonNull == BIU_OP_COUNT - 2); // 15：Index / LogicNot 未重载，Convert → Float
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, tablePtr));
    CHECK(f.ctx.exception == nullptr);

    // class body[5]（成员预填充函数）已安装（biu_new 零值构造，bigint.md §biu_new）
    CHECK(biu_slot_ptr(cls->body[BIU_CLASS_AST_FIELD]) != nullptr);
}

TEST_CASE("Int.OpFunctionNames", "[int]")
{
    IntFixture f;
    biu_object *cls = f.intClass();
    REQUIRE(cls != nullptr);
    biu_ptr tablePtr = biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]);
    REQUIRE(tablePtr != nullptr);
    REQUIRE(tablePtr->type == GC_TYPE_TUPLE);
    biu_tuple *table = (biu_tuple *)tablePtr;
    REQUIRE(table->size == BIU_OP_COUNT);

    // 15 个已实现运算符的完整函数描述名（小驼峰短名，docs/runtime/bigint.md §2.1）
    struct ExpectedName
    {
        int index;
        const char *name;
    };
    const ExpectedName expected[] = {
        {BIU_OP_IDX_NEG, "builtin.Int.neg"},
        {BIU_OP_IDX_BIT_NOT, "builtin.Int.bitNot"},
        {BIU_OP_IDX_MUL, "builtin.Int.mul"},
        {BIU_OP_IDX_DIV, "builtin.Int.div"},
        {BIU_OP_IDX_MOD, "builtin.Int.mod"},
        {BIU_OP_IDX_ADD, "builtin.Int.add"},
        {BIU_OP_IDX_SUB, "builtin.Int.sub"},
        {BIU_OP_IDX_SHIFT_LEFT, "builtin.Int.shiftLeft"},
        {BIU_OP_IDX_SHIFT_RIGHT, "builtin.Int.shiftRight"},
        {BIU_OP_IDX_BIT_AND, "builtin.Int.bitAnd"},
        {BIU_OP_IDX_BIT_XOR, "builtin.Int.bitXor"},
        {BIU_OP_IDX_BIT_OR, "builtin.Int.bitOr"},
        {BIU_OP_IDX_COMPARE, "builtin.Int.compare"},
        {BIU_OP_IDX_HASH, "builtin.Int.hash"},
        {BIU_OP_IDX_CONVERT, "builtin.Int.convert"},
    };
    for (const ExpectedName &e : expected)
    {
        INFO("index " << e.index << " expected " << e.name);
        biu_ptr listPtr = biu_slot_ptr(table->value[e.index]);
        REQUIRE(listPtr != nullptr);
        REQUIRE(((biu_object *)listPtr)->head.type == GC_TYPE_TUPLE);
        biu_tuple *list = (biu_tuple *)listPtr;
        REQUIRE(list->size == BIU_OP_IMPL_STRIDE);
        biu_ptr fnPtr = biu_slot_ptr(list->value[BIU_OP_IMPL_FUNC_OFF]);
        REQUIRE(fnPtr != nullptr);
        biu_object *fn = (biu_object *)fnPtr;
        REQUIRE(fn->type != nullptr);
        biu_object *desc = (biu_object *)fn->type;
        CHECK(bytesEqCStr(biu_slot_ptr(desc->body[BIU_FUNC_NAME_FIELD]), e.name));
    }

    // 未实现的两个槽位保持 NULL；Convert 已装配
    for (int index : {BIU_OP_IDX_INDEX, BIU_OP_IDX_LOGIC_NOT})
        CHECK(biu_slot_ptr(table->value[index]) == nullptr);
}

TEST_CASE("Int.PayloadLayout", "[int]")
{
    IntFixture f;

    // 零值：仅头部（size = 0，无 limb）
    biu_ptr zero = f.keep(biu_int_new(&f.ctx, 1, nullptr, 0));
    REQUIRE(zero != nullptr);
    CHECK(biu_int_is(&f.ctx, zero));
    const biu_int_impl *z = biu_int_impl_of(&f.ctx, zero);
    REQUIRE(z != nullptr);
    CHECK(z->size == 0);
    CHECK(f.payloadSize(zero) == sizeof(biu_int_impl));

    // 1：单 limb，正号
    biu_ptr one = f.keep(biu_int_from_u64(&f.ctx, 1));
    REQUIRE(one != nullptr);
    const biu_int_impl *o = biu_int_impl_of(&f.ctx, one);
    REQUIRE(o != nullptr);
    CHECK(o->size == 1);
    CHECK(o->limbs[0] == (mp_limb_t)1);
    CHECK(f.payloadSize(one) == sizeof(biu_int_impl) + sizeof(mp_limb_t));

    // UINT64_MAX：按 GMP_LIMB_BITS 切分后每个 limb 全 1
    biu_ptr umax = f.keep(biu_int_from_u64(&f.ctx, UINT64_MAX));
    REQUIRE(umax != nullptr);
    const biu_int_impl *u = biu_int_impl_of(&f.ctx, umax);
    REQUIRE(u != nullptr);
    std::vector<mp_limb_t> expected = limbsOfU64(UINT64_MAX);
    REQUIRE(u->size == (int32_t)expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        CHECK(u->limbs[i] == expected[i]);

    // 多 limb：limbs = [0, 1]（数值 = 2^GMP_LIMB_BITS）
    mp_limb_t two[2] = {0, 1};
    biu_ptr big = f.keep(biu_int_new(&f.ctx, 1, two, 2));
    REQUIRE(big != nullptr);
    const biu_int_impl *b = biu_int_impl_of(&f.ctx, big);
    REQUIRE(b != nullptr);
    CHECK(b->size == 2);
    CHECK(b->limbs[0] == (mp_limb_t)0);
    CHECK(b->limbs[1] == (mp_limb_t)1);
    CHECK(f.payloadSize(big) == sizeof(biu_int_impl) + 2 * sizeof(mp_limb_t));
}

TEST_CASE("Int.FromI64", "[int]")
{
    IntFixture f;

    // -1：size = -1，幅值 limb = 1（符号由 size 表示，无 -0）
    biu_ptr neg1 = f.keep(biu_int_from_i64(&f.ctx, -1));
    REQUIRE(neg1 != nullptr);
    const biu_int_impl *n1 = biu_int_impl_of(&f.ctx, neg1);
    REQUIRE(n1 != nullptr);
    CHECK(n1->size == -1);
    CHECK(n1->limbs[0] == (mp_limb_t)1);

    // INT64_MIN：幅值 2^63（按 limb 宽度切分）
    biu_ptr minv = f.keep(biu_int_from_i64(&f.ctx, INT64_MIN));
    REQUIRE(minv != nullptr);
    const biu_int_impl *mv = biu_int_impl_of(&f.ctx, minv);
    REQUIRE(mv != nullptr);
    std::vector<mp_limb_t> mag = limbsOfU64((uint64_t)INT64_MAX + 1);
    REQUIRE(mv->size == -(int32_t)mag.size());
    for (size_t i = 0; i < mag.size(); ++i)
        CHECK(mv->limbs[i] == mag[i]);

    // 0：规范零（size = 0）——正负号归一
    biu_ptr z = f.keep(biu_int_from_i64(&f.ctx, 0));
    REQUIRE(z != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, z)->size == 0);
}

TEST_CASE("Int.FromDecimal", "[int]")
{
    IntFixture f;

    auto mag = [&f](const char *digits) {
        std::vector<mp_limb_t> out;
        biu_ptr v = f.keep(biu_int_from_decimal(&f.ctx, digits, strlen(digits)));
        REQUIRE(v != nullptr);
        const biu_int_impl *impl = biu_int_impl_of(&f.ctx, v);
        REQUIRE(impl != nullptr);
        const size_t n = impl->size < 0 ? (size_t)(-(int64_t)impl->size) : (size_t)impl->size;
        for (size_t i = 0; i < n; ++i)
            out.push_back(impl->limbs[i]);
        return out;
    };

    // 规范零：单个 '0' 与全零串都归一为 size == 0（无 limb）
    CHECK(mag("0").empty());
    CHECK(mag("000000").empty());

    // 单 limb：前导零被吸收，数值不变
    CHECK(mag("7") == std::vector<mp_limb_t>{(mp_limb_t)7});
    CHECK(mag("12345") == std::vector<mp_limb_t>{(mp_limb_t)12345});
    CHECK(mag("00012345") == std::vector<mp_limb_t>{(mp_limb_t)12345});

    // 与 i64 路径在共同可表示处一致（含 INT64_MAX）
    CHECK(mag("9223372036854775807") == limbsOfU64((uint64_t)INT64_MAX));

    // 2^64 = 18446744073709551616 → limbs {0, 1}（跨 limb 进位的回归锚点）
    CHECK(mag("18446744073709551616") ==
          (std::vector<mp_limb_t>{(mp_limb_t)0, (mp_limb_t)1}));

    // 30 位十进制（远超 i64）：非零且规范化（最高位 limb 非 0）
    std::vector<mp_limb_t> big = mag("123456789012345678901234567890");
    REQUIRE(!big.empty());
    CHECK(big.back() != (mp_limb_t)0);

    // 非法入参：空串 / 非数字（含符号与分隔符）/ NULL → NULL 且置错
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "", 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "1_0", 3) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "-1", 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, nullptr, 4) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.CompareApi", "[int]")
{
    IntFixture f;

    auto cmpI64 = [&](int64_t x, int64_t y) {
        biu_ptr a = f.keep(biu_int_from_i64(&f.ctx, x));
        biu_ptr b = f.keep(biu_int_from_i64(&f.ctx, y));
        return intCompareValue(&f.ctx, a, b);
    };
    CHECK(cmpI64(0, 0) == 0);
    CHECK(cmpI64(0, 1) == -1);
    CHECK(cmpI64(1, 0) == 1);
    CHECK(cmpI64(-1, 0) == -1);
    CHECK(cmpI64(-1, 1) == -1);
    CHECK(cmpI64(1, -1) == 1);
    CHECK(cmpI64(-5, -5) == 0);
    CHECK(cmpI64(INT64_MIN, INT64_MAX) == -1);
    CHECK(cmpI64(INT64_MIN, INT64_MIN) == 0);

    // 多 limb / 异号：与 mpz_cmp 的符号逐项对照
    Mpz a, b;
    mpz_set_str(a.v, "123456789012345678901234567890", 10);
    mpz_set_str(b.v, "123456789012345678901234567891", 10);
    biu_ptr ia = intFromMpz(f, a.v);
    biu_ptr ib = intFromMpz(f, b.v);
    CHECK(intCompareValue(&f.ctx, ia, ib) == -1);
    CHECK(intCompareValue(&f.ctx, ib, ia) == 1);
    CHECK(intCompareValue(&f.ctx, ia, ia) == 0);

    Mpz nega;
    mpz_neg(nega.v, a.v);
    biu_ptr inega = intFromMpz(f, nega.v);
    CHECK(intCompareValue(&f.ctx, inega, ia) == -1);
    CHECK(intCompareValue(&f.ctx, ia, inega) == 1);
    CHECK(intCompareValue(&f.ctx, inega, intFromMpz(f, nega.v)) == 0); // 等值不同实例

    // 容量不同但数学值相同：比较结果与容量无关
    mp_limb_t padded[3] = {42, 0, 0};
    biu_ptr c1 = f.keep(biu_int_new(&f.ctx, 1, padded, 3));
    biu_ptr c2 = f.keep(biu_int_from_u64(&f.ctx, 42));
    CHECK(intCompareValue(&f.ctx, c1, c2) == 0);

    // 非 Int 操作数 → 置错
    biu_ptr sym = biu_builtin_var(&f.ctx, "True");
    REQUIRE(sym != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_compare(&f.ctx, ia, sym) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.Neg", "[int]")
{
    IntFixture f;

    auto neg = [&](biu_ptr a) { return f.keep(biu_int_neg(&f.ctx, a)); };

    // 零保持零（规范零）
    biu_ptr z = f.keep(biu_int_from_i64(&f.ctx, 0));
    biu_ptr nz = neg(z);
    REQUIRE(nz != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, nz)->size == 0);

    // 单 limb：1 → -1 → 1，且每次都是新实例
    biu_ptr one = f.keep(biu_int_from_u64(&f.ctx, 1));
    biu_ptr negOne = neg(one);
    REQUIRE(negOne != nullptr);
    const biu_int_impl *ni = biu_int_impl_of(&f.ctx, negOne);
    REQUIRE(ni != nullptr);
    CHECK(ni->size == -1);
    CHECK(ni->limbs[0] == (mp_limb_t)1);
    biu_ptr back = neg(negOne);
    REQUIRE(back != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, back)->size == 1);
    CHECK(back != one); // 新实例

    // 多 limb：数值取负、输入不被修改
    Mpz big;
    mpz_set_str(big.v, "123456789012345678901234567890", 10);
    biu_ptr ibig = intFromMpz(f, big.v);
    Mpz before;
    snapshotInt(&f.ctx, ibig, before.v);
    biu_ptr negBig = neg(ibig);
    Mpz expected;
    mpz_neg(expected.v, big.v);
    checkIntEqMpz(&f.ctx, negBig, expected.v, "neg multi-limb");
    Mpz after;
    snapshotInt(&f.ctx, ibig, after.v);
    CHECK(mpz_cmp(before.v, after.v) == 0); // 输入未被修改

    // INT64_MIN 的幅值（2^63）翻转后仍精确
    biu_ptr minv = f.keep(biu_int_from_i64(&f.ctx, INT64_MIN));
    biu_ptr pos = neg(minv);
    Mpz minAbs;
    mpz_set_str(minAbs.v, "9223372036854775808", 10);
    checkIntEqMpz(&f.ctx, pos, minAbs.v, "neg INT64_MIN");

    // 非 Int 操作数 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_int_neg(&f.ctx, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.AddSub", "[int]")
{
    IntFixture f;

    auto add = [&](biu_ptr a, biu_ptr b) { return f.keep(biu_int_add(&f.ctx, a, b)); };
    auto sub = [&](biu_ptr a, biu_ptr b) { return f.keep(biu_int_sub(&f.ctx, a, b)); };

    // 跨 limb 进位：2^64-1 + 1 = 2^64（limb 数 2）
    Mpz a;
    mpz_set_str(a.v, "18446744073709551615", 10);
    Mpz one;
    mpz_set_ui(one.v, 1);
    Mpz sum;
    mpz_add(sum.v, a.v, one.v);
    biu_ptr ia = intFromMpz(f, a.v);
    biu_ptr ione = intFromMpz(f, one.v);
    biu_ptr s = add(ia, ione);
    checkIntEqMpz(&f.ctx, s, sum.v, "add carry");
    CHECK(biu_int_impl_of(&f.ctx, s)->size == 2);

    // 多 limb 加减（异号 / 同号）：与 mpz 对照，输入不被修改
    Mpz bigA, bigB;
    mpz_set_str(bigA.v, "123456789012345678901234567890", 10);
    mpz_set_str(bigB.v, "98765432109876543210987654321", 10);
    biu_ptr ibigA = intFromMpz(f, bigA.v);
    biu_ptr ibigB = intFromMpz(f, bigB.v);
    Mpz beforeA;
    snapshotInt(&f.ctx, ibigA, beforeA.v);
    Mpz expectedSum;
    mpz_add(expectedSum.v, bigA.v, bigB.v);
    checkIntEqMpz(&f.ctx, add(ibigA, ibigB), expectedSum.v, "big add");
    Mpz expectedDiff;
    mpz_sub(expectedDiff.v, bigA.v, bigB.v);
    checkIntEqMpz(&f.ctx, sub(ibigA, ibigB), expectedDiff.v, "big sub");
    Mpz afterA;
    snapshotInt(&f.ctx, ibigA, afterA.v);
    CHECK(mpz_cmp(beforeA.v, afterA.v) == 0);

    // 异号相消为零：A - A → 规范零（仅头部、无 limb）
    biu_ptr zero = sub(ibigA, ibigA);
    REQUIRE(zero != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, zero)->size == 0);
    CHECK(f.payloadSize(zero) == sizeof(biu_int_impl));

    // 负数加负数 / 跨 limb 借位链：2^128 - 1
    Mpz negA, negB;
    mpz_set_str(negA.v, "-123456789012345678901234567890", 10);
    mpz_set_str(negB.v, "-987654321098765432109876543210", 10);
    Mpz expectedNeg;
    mpz_add(expectedNeg.v, negA.v, negB.v);
    checkIntEqMpz(&f.ctx, add(intFromMpz(f, negA.v), intFromMpz(f, negB.v)), expectedNeg.v,
                  "negative add");

    mp_limb_t pow128[3] = {0, 0, 1};
    biu_ptr p128 = f.keep(biu_int_new(&f.ctx, 1, pow128, 3));
    Mpz expectedBorrow;
    mpz_set_str(expectedBorrow.v, "340282366920938463463374607431768211455", 10); // 2^128-1
    checkIntEqMpz(&f.ctx, sub(p128, ione), expectedBorrow.v, "borrow chain");

    // 加零：数值不变但返回新实例
    biu_ptr zero2 = f.keep(biu_int_from_i64(&f.ctx, 0));
    biu_ptr same = add(ibigA, zero2);
    checkIntEqMpz(&f.ctx, same, bigA.v, "add zero");
    CHECK(same != ibigA);

    // 非 Int 操作数 → 置错
    biu_ptr sym = biu_builtin_var(&f.ctx, "True");
    f.ctx.exception = nullptr;
    CHECK(biu_int_add(&f.ctx, ibigA, sym) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_sub(&f.ctx, sym, ibigA) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.Mul", "[int]")
{
    IntFixture f;

    auto mul = [&](biu_ptr a, biu_ptr b) { return f.keep(biu_int_mul(&f.ctx, a, b)); };

    // 零短路：0 * 任意大数 → 规范零（仅头部）
    Mpz bigA, bigB;
    mpz_set_str(bigA.v, "123456789012345678901234567890", 10);
    mpz_set_str(bigB.v, "98765432109876543210987654321", 10);
    biu_ptr ia = intFromMpz(f, bigA.v);
    biu_ptr ib = intFromMpz(f, bigB.v);
    biu_ptr zero = f.keep(biu_int_from_i64(&f.ctx, 0));
    biu_ptr zr = mul(zero, ia);
    REQUIRE(zr != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, zr)->size == 0);
    CHECK(f.payloadSize(zr) == sizeof(biu_int_impl));

    // 单 limb：7 * 6 = 42
    Mpz seven;
    mpz_set_ui(seven.v, 7);
    Mpz six;
    mpz_set_ui(six.v, 6);
    Mpz fortyTwo;
    mpz_mul(fortyTwo.v, seven.v, six.v);
    checkIntEqMpz(&f.ctx, mul(intFromMpz(f, seven.v), intFromMpz(f, six.v)), fortyTwo.v,
                  "single limb mul");

    // (2^64-1)^2：跨 limb 乘法与进位，容量 nA+nB
    Mpz umax;
    mpz_set_str(umax.v, "18446744073709551615", 10);
    Mpz expectedSquare;
    mpz_mul(expectedSquare.v, umax.v, umax.v);
    biu_ptr iumax = intFromMpz(f, umax.v);
    biu_ptr square = mul(iumax, iumax);
    checkIntEqMpz(&f.ctx, square, expectedSquare.v, "square 2^64-1");

    // 多 limb 正数 / 双负数（符号 = 两 size 符号之积），并断言输入未被修改
    Mpz beforeA;
    snapshotInt(&f.ctx, ia, beforeA.v);
    Mpz expected;
    mpz_mul(expected.v, bigA.v, bigB.v);
    checkIntEqMpz(&f.ctx, mul(ia, ib), expected.v, "multi-limb mul");
    Mpz afterA;
    snapshotInt(&f.ctx, ia, afterA.v);
    CHECK(mpz_cmp(beforeA.v, afterA.v) == 0);

    Mpz negA, negB;
    mpz_neg(negA.v, bigA.v);
    mpz_neg(negB.v, bigB.v);
    Mpz expectedNeg;
    mpz_mul(expectedNeg.v, negA.v, negB.v);
    checkIntEqMpz(&f.ctx, mul(intFromMpz(f, negA.v), intFromMpz(f, negB.v)), expectedNeg.v,
                  "negative mul");

    // 非 Int 操作数 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_int_mul(&f.ctx, ia, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.DivMod", "[int]")
{
    IntFixture f;

    // 截断向零：与 mpz_tdiv_q / mpz_tdiv_r 逐项对照，并验证恒等式与 |r| < |b|
    auto checkDivMod = [&](const char *as, const char *bs) {
        Mpz a, b, q, r;
        mpz_set_str(a.v, as, 10);
        mpz_set_str(b.v, bs, 10);
        mpz_tdiv_q(q.v, a.v, b.v);
        mpz_tdiv_r(r.v, a.v, b.v);
        biu_ptr ia = intFromMpz(f, a.v);
        biu_ptr ib = intFromMpz(f, b.v);
        Mpz beforeA;
        snapshotInt(&f.ctx, ia, beforeA.v);
        biu_ptr iq = f.keep(biu_int_div(&f.ctx, ia, ib));
        biu_ptr ir = f.keep(biu_int_mod(&f.ctx, ia, ib));
        checkIntEqMpz(&f.ctx, iq, q.v, "div");
        checkIntEqMpz(&f.ctx, ir, r.v, "mod");

        // a == (a/b)*b + a%b
        biu_ptr prod = f.keep(biu_int_mul(&f.ctx, iq, ib));
        biu_ptr back = f.keep(biu_int_add(&f.ctx, prod, ir));
        checkIntEqMpz(&f.ctx, back, a.v, "divmod identity");
        // |a%b| < |b|
        Mpz absR, absB;
        mpz_abs(absR.v, r.v);
        mpz_abs(absB.v, b.v);
        CHECK(mpz_cmp(absR.v, absB.v) < 0);
        // 输入未被修改
        Mpz afterA;
        snapshotInt(&f.ctx, ia, afterA.v);
        CHECK(mpz_cmp(beforeA.v, afterA.v) == 0);
    };

    checkDivMod("7", "2");
    checkDivMod("7", "-2");  // 商 -3、余 1
    checkDivMod("-7", "2");  // 商 -3、余 -1
    checkDivMod("-7", "-2"); // 商 3、余 -1
    checkDivMod("5", "100"); // |a| < |b|：商 0、余 a
    checkDivMod("-5", "100");
    checkDivMod("42", "1");
    checkDivMod("42", "-1");
    checkDivMod("100", "7");
    checkDivMod("-100", "7");
    checkDivMod("100", "-7");

    // 多 limb 除法的归一化边界（2^128-1 除以 2^64+1）与一般大数
    checkDivMod("340282366920938463463374607431768211455", "18446744073709551617");
    checkDivMod("123456789012345678901234567890123456789", "9876543210987654321");

    // 整除：余数为规范零
    Mpz hundred;
    mpz_set_str(hundred.v, "100", 10);
    Mpz ten;
    mpz_set_str(ten.v, "10", 10);
    biu_ptr i100 = intFromMpz(f, hundred.v);
    biu_ptr i10 = intFromMpz(f, ten.v);
    biu_ptr exactR = f.keep(biu_int_mod(&f.ctx, i100, i10));
    REQUIRE(exactR != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, exactR)->size == 0);
    CHECK(f.payloadSize(exactR) == sizeof(biu_int_impl));
}

TEST_CASE("Int.DivModErrors", "[int]")
{
    IntFixture f;

    Mpz value;
    mpz_set_str(value.v, "123456789012345678901234567890", 10);
    biu_ptr x = intFromMpz(f, value.v);
    biu_ptr zero = f.keep(biu_int_from_i64(&f.ctx, 0));
    Mpz before;
    snapshotInt(&f.ctx, x, before.v);

    // 除零：div / mod 都置错、返回 NULL、操作数不变
    f.ctx.exception = nullptr;
    CHECK(biu_int_div(&f.ctx, x, zero) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_mod(&f.ctx, x, zero) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    Mpz after;
    snapshotInt(&f.ctx, x, after.v);
    CHECK(mpz_cmp(before.v, after.v) == 0);

    // 失败后合法运算仍可正常求值
    f.ctx.exception = nullptr;
    biu_ptr sum = f.keep(biu_int_add(&f.ctx, x, zero));
    CHECK(sum != nullptr);
    CHECK(f.ctx.exception == nullptr);
    checkIntEqMpz(&f.ctx, sum, value.v, "after failure add");

    // 非 Int 操作数
    f.ctx.exception = nullptr;
    CHECK(biu_int_div(&f.ctx, x, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_mod(&f.ctx, biu_builtin_var(&f.ctx, "True"), x) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // NULL ctx
    CHECK(biu_int_div(nullptr, x, x) == nullptr);
    CHECK(biu_int_mod(nullptr, x, x) == nullptr);
}

TEST_CASE("Int.BitNot", "[int]")
{
    IntFixture f;

    auto bitnot = [&](biu_ptr a) { return f.keep(biu_int_bit_not(&f.ctx, a)); };

    // 恒等式与多 limb / 负值：逐项对照 mpz_com
    const char *values[] = {
        "0", "1", "-1", "2", "-2", "255", "-256",
        "123456789012345678901234567890", "-123456789012345678901234567890",
        "18446744073709551616", "-18446744073709551616",
    };
    for (const char *text : values)
    {
        Mpz a;
        mpz_set_str(a.v, text, 10);
        Mpz expected;
        mpz_com(expected.v, a.v);
        biu_ptr ia = intFromMpz(f, a.v);
        checkIntEqMpz(&f.ctx, bitnot(ia), expected.v, text);
    }

    // 显式恒等式：~0 = -1、~1 = -2、~(-1) = 0
    Mpz m1, m2, z;
    mpz_set_si(m1.v, -1);
    mpz_set_si(m2.v, -2);
    mpz_set_si(z.v, 0);
    checkIntEqMpz(&f.ctx, bitnot(intFromMpz(f, z.v)), m1.v, "~0");
    Mpz one;
    mpz_set_ui(one.v, 1);
    checkIntEqMpz(&f.ctx, bitnot(intFromMpz(f, one.v)), m2.v, "~1");
    checkIntEqMpz(&f.ctx, bitnot(intFromMpz(f, m1.v)), z.v, "~(-1)");

    // 输入未被修改
    Mpz big;
    mpz_set_str(big.v, "123456789012345678901234567890", 10);
    biu_ptr ibig = intFromMpz(f, big.v);
    Mpz before;
    snapshotInt(&f.ctx, ibig, before.v);
    (void)bitnot(ibig);
    Mpz after;
    snapshotInt(&f.ctx, ibig, after.v);
    CHECK(mpz_cmp(before.v, after.v) == 0);

    // 非 Int 操作数 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_int_bit_not(&f.ctx, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.Bitwise", "[int]")
{
    IntFixture f;

    // 无限二进制补码：与 mpz_and / mpz_ior / mpz_xor 逐项对照
    auto checkBitwise = [&](const char *as, const char *bs) {
        Mpz a, b, andE, orE, xorE;
        mpz_set_str(a.v, as, 10);
        mpz_set_str(b.v, bs, 10);
        mpz_and(andE.v, a.v, b.v);
        mpz_ior(orE.v, a.v, b.v);
        mpz_xor(xorE.v, a.v, b.v);
        biu_ptr ia = intFromMpz(f, a.v);
        biu_ptr ib = intFromMpz(f, b.v);
        Mpz before;
        snapshotInt(&f.ctx, ia, before.v);
        checkIntEqMpz(&f.ctx, f.keep(biu_int_bit_and(&f.ctx, ia, ib)), andE.v, "and");
        checkIntEqMpz(&f.ctx, f.keep(biu_int_bit_or(&f.ctx, ia, ib)), orE.v, "or");
        checkIntEqMpz(&f.ctx, f.keep(biu_int_bit_xor(&f.ctx, ia, ib)), xorE.v, "xor");
        Mpz after;
        snapshotInt(&f.ctx, ia, after.v);
        CHECK(mpz_cmp(before.v, after.v) == 0); // 输入未被修改
    };

    checkBitwise("0", "0");
    checkBitwise("0", "-1");
    checkBitwise("3", "-1"); // -1 & 3 == 3
    checkBitwise("255", "15");
    checkBitwise("-256", "255");
    checkBitwise("-256", "-15");
    checkBitwise("123456789012345678901234567890", "98765432109876543210987654321");
    checkBitwise("-123456789012345678901234567890", "98765432109876543210987654321");
    checkBitwise("-123456789012345678901234567890", "-98765432109876543210987654321");

    // 显式回归锚点：-1 & 3 == 3、-1 | 0 == -1、-1 ^ 0 == -1
    Mpz negOne, three, z, exp3, expNeg1;
    mpz_set_si(negOne.v, -1);
    mpz_set_si(three.v, 3);
    mpz_set_si(z.v, 0);
    mpz_set_si(exp3.v, 3);
    mpz_set_si(expNeg1.v, -1);
    biu_ptr ineg = intFromMpz(f, negOne.v);
    biu_ptr ithree = intFromMpz(f, three.v);
    biu_ptr iz = intFromMpz(f, z.v);
    checkIntEqMpz(&f.ctx, f.keep(biu_int_bit_and(&f.ctx, ineg, ithree)), exp3.v, "-1 & 3");
    checkIntEqMpz(&f.ctx, f.keep(biu_int_bit_or(&f.ctx, ineg, iz)), expNeg1.v, "-1 | 0");
    checkIntEqMpz(&f.ctx, f.keep(biu_int_bit_xor(&f.ctx, ineg, iz)), expNeg1.v, "-1 ^ 0");

    // 非 Int 操作数 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_int_bit_and(&f.ctx, ithree, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.Shift", "[int]")
{
    IntFixture f;

    auto shl = [&](biu_ptr a, biu_ptr c) { return f.keep(biu_int_shl(&f.ctx, a, c)); };
    auto shr = [&](biu_ptr a, biu_ptr c) { return f.keep(biu_int_shr(&f.ctx, a, c)); };
    auto countOf = [&](int64_t v) { return f.keep(biu_int_from_i64(&f.ctx, v)); };

    // 左移：1 << 100 == 2^100；-1 << 100 == -2^100
    Mpz one, negOne;
    mpz_set_ui(one.v, 1);
    mpz_set_si(negOne.v, -1);
    biu_ptr ione = intFromMpz(f, one.v);
    biu_ptr ineg = intFromMpz(f, negOne.v);
    Mpz exp100;
    mpz_mul_2exp(exp100.v, one.v, 100);
    checkIntEqMpz(&f.ctx, shl(ione, countOf(100)), exp100.v, "1 << 100");
    Mpz expNeg100;
    mpz_mul_2exp(expNeg100.v, negOne.v, 100);
    checkIntEqMpz(&f.ctx, shl(ineg, countOf(100)), expNeg100.v, "-1 << 100");

    // 算术右移：-8 >> 1 == -4、-1 >> 100 == -1、1 >> 100 == 0
    Mpz negEight;
    mpz_set_si(negEight.v, -8);
    Mpz expNeg4, expNeg1, exp0;
    mpz_set_si(expNeg4.v, -4);
    mpz_set_si(expNeg1.v, -1);
    mpz_set_si(exp0.v, 0);
    checkIntEqMpz(&f.ctx, shr(intFromMpz(f, negEight.v), countOf(1)), expNeg4.v, "-8 >> 1");
    checkIntEqMpz(&f.ctx, shr(ineg, countOf(100)), expNeg1.v, "-1 >> 100");
    checkIntEqMpz(&f.ctx, shr(ione, countOf(100)), exp0.v, "1 >> 100");

    // 零计数：返回新副本（数值不变）
    Mpz big;
    mpz_set_str(big.v, "123456789012345678901234567890", 10);
    biu_ptr ibig = intFromMpz(f, big.v);
    biu_ptr lz = shl(ibig, countOf(0));
    biu_ptr rz = shr(ibig, countOf(0));
    checkIntEqMpz(&f.ctx, lz, big.v, "x << 0");
    checkIntEqMpz(&f.ctx, rz, big.v, "x >> 0");
    CHECK(lz != ibig);
    CHECK(rz != ibig);

    // 输入未被修改
    Mpz before;
    snapshotInt(&f.ctx, ibig, before.v);
    (void)shl(ibig, countOf(7));
    (void)shr(ibig, countOf(7));
    Mpz after;
    snapshotInt(&f.ctx, ibig, after.v);
    CHECK(mpz_cmp(before.v, after.v) == 0);

    // 负移位计数 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_int_shl(&f.ctx, ione, countOf(-1)) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_shr(&f.ctx, ione, countOf(-1)) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 超大计数（2^37 → limbShift = 2^31 > INT32_MAX）：非零左移报错；右移饱和
    Mpz hugeMpz;
    mpz_set_str(hugeMpz.v, "137438953472", 10);
    biu_ptr ihuge = intFromMpz(f, hugeMpz.v);
    f.ctx.exception = nullptr;
    CHECK(biu_int_shl(&f.ctx, ione, ihuge) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    checkIntEqMpz(&f.ctx, shr(ione, ihuge), exp0.v, "1 >> huge");
    checkIntEqMpz(&f.ctx, shr(ineg, ihuge), expNeg1.v, "-1 >> huge");

    // 0 << 超大计数 = 0（零短路先于溢出检查）
    Mpz z;
    mpz_set_si(z.v, 0);
    checkIntEqMpz(&f.ctx, shl(intFromMpz(f, z.v), ihuge), z.v, "0 << huge");

    // 非 Int 计数 → 置错
    f.ctx.exception = nullptr;
    CHECK(biu_int_shl(&f.ctx, ione, biu_builtin_var(&f.ctx, "True")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.Hash", "[int]")
{
    IntFixture f;

    auto hashOf = [&](biu_ptr a) -> uint32_t {
        uint32_t h = 0;
        REQUIRE(biu_int_hash32(&f.ctx, a, &h));
        return h;
    };

    // 零 / 正 / 负 / 单 limb / 多 limb：结果都在 [0, 2^32)
    const char *values[] = {
        "0", "1", "-1", "2", "18446744073709551616",
        "123456789012345678901234567890", "-123456789012345678901234567890",
    };
    for (const char *text : values)
    {
        Mpz v;
        mpz_set_str(v.v, text, 10);
        biu_ptr iv = intFromMpz(f, v.v);
        const uint32_t h = hashOf(iv);
        CHECK(h == hashOf(iv)); // 同一数值重复分派稳定（范围由 uint32_t + 无符号载荷保证）
    }

    // 数学值相等即哈希相等：不同 $impl 容量 / 不同实例
    mp_limb_t padded[4] = {42, 0, 0, 0};
    biu_ptr cap4 = f.keep(biu_int_new(&f.ctx, 1, padded, 4));
    biu_ptr cap1 = f.keep(biu_int_from_u64(&f.ctx, 42));
    CHECK(hashOf(cap4) == hashOf(cap1));

    Mpz big;
    mpz_set_str(big.v, "123456789012345678901234567890", 10);
    biu_ptr ibig = intFromMpz(f, big.v);
    biu_ptr ibig2 = intFromMpz(f, big.v);
    CHECK(hashOf(ibig) == hashOf(ibig2));

    // 重复分派稳定
    CHECK(hashOf(ibig) == hashOf(ibig));

    // 符号参与编码：正负同幅值得到不同哈希（协议不保证无碰撞，但规范编码区分符号）
    Mpz negBig;
    mpz_neg(negBig.v, big.v);
    biu_ptr inegBig = intFromMpz(f, negBig.v);
    CHECK(hashOf(inegBig) != hashOf(ibig));

    // 错误路径：非 Int / out == NULL / NULL ctx
    f.ctx.exception = nullptr;
    uint32_t h = 0;
    CHECK(!biu_int_hash32(&f.ctx, biu_builtin_var(&f.ctx, "True"), &h));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(!biu_int_hash32(&f.ctx, ibig, nullptr));
    CHECK(f.ctx.exception != nullptr);
    CHECK(!biu_int_hash32(nullptr, ibig, &h));
}

TEST_CASE("Int.HashStable", "[int]")
{
    IntFixture f;

    auto hashOf = [&](biu_ptr a) -> uint32_t {
        uint32_t h = 0;
        REQUIRE(biu_int_hash32(&f.ctx, a, &h));
        return h;
    };

    Mpz big;
    mpz_set_str(big.v, "123456789012345678901234567890", 10);
    biu_ptr canonical = intFromMpz(f, big.v);
    const uint32_t before = hashOf(canonical);

    // 同值不同容量（额外的零高位 limb）在 GC 前哈希一致
    mp_limb_t padded[6] = {0, 0, 0, 0, 0, 0};
    // 32 位 limb 下 big 占 4 limb；按当前 limb 宽度把 canonical 的 limb 复制到更长容量
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, canonical);
    REQUIRE(impl != nullptr);
    for (size_t i = 0; i < (size_t)impl->size && i < 6; ++i)
        padded[i] = impl->limbs[i];
    biu_ptr wider = f.keep(biu_int_new(&f.ctx, 1, padded, 6));
    CHECK(hashOf(wider) == before);

    // 两轮完整 GC 后：同值哈希不变，且 Hash 仍可调用
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    const uint32_t after = hashOf(canonical);
    CHECK(after == before);
    CHECK(hashOf(wider) == before);

    // GC 后新建的同值实例哈希仍一致
    biu_ptr fresh = intFromMpz(f, big.v);
    CHECK(hashOf(fresh) == before);
}

TEST_CASE("Int.NewNormalization", "[int]")
{
    IntFixture f;

    // 高位零 limb 裁剪：容量保留（载荷长度按调用方给出的 n）
    mp_limb_t zeros[3] = {0, 0, 0};
    biu_ptr z = f.keep(biu_int_new(&f.ctx, -1, zeros, 3));
    REQUIRE(z != nullptr);
    const biu_int_impl *zi = biu_int_impl_of(&f.ctx, z);
    REQUIRE(zi != nullptr);
    CHECK(zi->size == 0); // 符号 × 零 → 规范零
    CHECK(f.payloadSize(z) == sizeof(biu_int_impl) + 3 * sizeof(mp_limb_t));

    // {5, 0} + 负号 → size = -1、limb 5
    mp_limb_t l2[2] = {5, 0};
    biu_ptr n = f.keep(biu_int_new(&f.ctx, -1, l2, 2));
    REQUIRE(n != nullptr);
    const biu_int_impl *ni = biu_int_impl_of(&f.ctx, n);
    REQUIRE(ni != nullptr);
    CHECK(ni->size == -1);
    CHECK(ni->limbs[0] == (mp_limb_t)5);

    // 中间零 limb 不得被裁剪：{0, 1} 保持 2 limb
    mp_limb_t l3[2] = {0, 1};
    biu_ptr m = f.keep(biu_int_new(&f.ctx, 1, l3, 2));
    REQUIRE(m != nullptr);
    const biu_int_impl *mi = biu_int_impl_of(&f.ctx, m);
    REQUIRE(mi != nullptr);
    CHECK(mi->size == 2);
    CHECK(mi->limbs[0] == (mp_limb_t)0);
}

TEST_CASE("Int.NewErrors", "[int]")
{
    IntFixture f;

    // limbs 为 NULL 但 n > 0
    CHECK(biu_int_new(&f.ctx, 1, nullptr, 1) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // n 超出 int32 计数范围（在分配前拒绝）
    CHECK(biu_int_new(&f.ctx, 1, nullptr, (size_t)INT32_MAX + 1) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;

    // builtin 未注册 → 无法确定实例类型
    runtime_ctx noBuiltins = f.ctx;
    noBuiltins.builtins = nullptr;
    noBuiltins.exception = nullptr;
    CHECK(biu_int_new(&noBuiltins, 1, nullptr, 0) == nullptr);
    CHECK(noBuiltins.exception != nullptr);
    CHECK(biu_int_class(&noBuiltins) == nullptr); // 纯查询不置错
    CHECK(noBuiltins.exception != nullptr);

    // NULL ctx
    CHECK(biu_int_new(nullptr, 1, nullptr, 0) == nullptr);
    CHECK(biu_int_is(&f.ctx, nullptr) == false);
}

TEST_CASE("Int.PayloadValidation", "[int]")
{
    IntFixture f;

    // 合法载荷作为对照
    biu_bytes *ok = f.makePayload(1, 1, {1});
    biu_ptr okInst = f.keep(f.makeInstance((biu_ptr)ok));
    CHECK(biu_int_is(&f.ctx, okInst));
    CHECK(biu_int_impl_of(&f.ctx, okInst) != nullptr);

    auto expectInvalid = [&](biu_ptr inst) {
        f.ctx.exception = nullptr;
        CHECK(biu_int_impl_of(&f.ctx, inst) == nullptr);
        CHECK(f.ctx.exception != nullptr);
    };

    // 载荷过短（< sizeof(biu_int_impl)）
    biu_bytes *shortPayload = createGCBytes(f.state, true, sizeof(biu_int_impl) - 1);
    expectInvalid(f.keep(f.makeInstance((biu_ptr)shortPayload)));

    // 载荷长度非 limb 整数倍
    biu_bytes *misaligned = createGCBytes(f.state, true, sizeof(biu_int_impl) + 1);
    expectInvalid(f.keep(f.makeInstance((biu_ptr)misaligned)));

    // size 超出容量
    biu_bytes *overCap = f.makePayload(1, 2, {0, 0});
    expectInvalid(f.keep(f.makeInstance((biu_ptr)overCap)));

    // 非规范化：最高位 limb 为 0
    biu_bytes *notNorm = f.makePayload(2, 2, {1, 0});
    expectInvalid(f.keep(f.makeInstance((biu_ptr)notNorm)));

    // size == INT32_MIN（-size 不可表示）
    biu_bytes *minSize = f.makePayload(0, INT32_MIN, {});
    expectInvalid(f.keep(f.makeInstance((biu_ptr)minSize)));

    // $impl 不是 biu_bytes
    biu_object *instNoBytes = createGCObject(f.state, true, (biu_ptr)f.intClass(), nullptr, 1);
    object_set_field(instNoBytes, BIU_INT_IMPL_SLOT, (biu_ptr)f.state->emptyTuple, FIELD_TAG_COMMON);
    expectInvalid(f.keep((biu_ptr)instNoBytes));

    // $impl 缺失（NULL 槽）
    biu_object *instNull = createGCObject(f.state, true, (biu_ptr)f.intClass(), nullptr, 1);
    expectInvalid(f.keep((biu_ptr)instNull));

    // 非 Int 实例（普通对象 / 类型对象）
    biu_object *plain = createGCObject(f.state, true, nullptr, nullptr, 1);
    CHECK(!biu_int_is(&f.ctx, (biu_ptr)plain));

    f.ctx.exception = nullptr;
    CHECK(biu_int_impl_of(&f.ctx, (biu_ptr)f.intClass()) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Int.OpDispatch", "[int]")
{
    IntFixture f;

    auto dispatch = [&](biu_op_index index, biu_ptr a, biu_ptr b) -> biu_ptr {
        f.ctx.exception = nullptr;
        biu_ptr r = biu_call_op_at(&f.ctx, index, a, b);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr);
        return f.keep(r);
    };

    // 操作数：多 limb 正数 / 正数；移位计数是独立的 Int
    Mpz aMpz, bMpz;
    mpz_set_str(aMpz.v, "123456789012345678901234567890", 10);
    mpz_set_str(bMpz.v, "98765432109876543210987654321", 10);
    biu_ptr a = intFromMpz(f, aMpz.v);
    biu_ptr b = intFromMpz(f, bMpz.v);
    biu_ptr count = f.keep(biu_int_from_i64(&f.ctx, 7));

    // 二元算术 / 位运算 / 比较：与直接 API + mpz oracle 对照
    auto expectOp = [&](biu_op_index index, biu_ptr lhs, biu_ptr rhs, const mpz_t expected,
                        const char *what) {
        checkIntEqMpz(&f.ctx, dispatch(index, lhs, rhs), expected, what);
    };

    Mpz expected;
    mpz_add(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_ADD, a, b, expected.v, "dispatch add");
    mpz_sub(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_SUB, a, b, expected.v, "dispatch sub");
    mpz_mul(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_MUL, a, b, expected.v, "dispatch mul");
    mpz_tdiv_q(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_DIV, a, b, expected.v, "dispatch div");
    mpz_tdiv_r(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_MOD, a, b, expected.v, "dispatch mod");
    mpz_and(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_BIT_AND, a, b, expected.v, "dispatch and");
    mpz_ior(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_BIT_OR, a, b, expected.v, "dispatch or");
    mpz_xor(expected.v, aMpz.v, bMpz.v);
    expectOp(BIU_OP_IDX_BIT_XOR, a, b, expected.v, "dispatch xor");
    mpz_mul_2exp(expected.v, aMpz.v, 7);
    expectOp(BIU_OP_IDX_SHIFT_LEFT, a, count, expected.v, "dispatch shl");
    Mpz shiftExpected;
    mpz_fdiv_q_2exp(shiftExpected.v, aMpz.v, 7); // a >= 0，与算术右移一致
    expectOp(BIU_OP_IDX_SHIFT_RIGHT, a, count, shiftExpected.v, "dispatch shr");

    // 一元：Neg / BitNot / Hash
    Mpz expectedNeg;
    mpz_neg(expectedNeg.v, aMpz.v);
    checkIntEqMpz(&f.ctx, dispatch(BIU_OP_IDX_NEG, a, nullptr), expectedNeg.v, "dispatch neg");
    Mpz expectedNot;
    mpz_com(expectedNot.v, aMpz.v);
    checkIntEqMpz(&f.ctx, dispatch(BIU_OP_IDX_BIT_NOT, a, nullptr), expectedNot.v,
                  "dispatch bit not");

    // Compare：返回 -1 / 0 / 1 的 Int
    biu_ptr cmp = dispatch(BIU_OP_IDX_COMPARE, a, b);
    Mpz cmpMpz;
    snapshotInt(&f.ctx, cmp, cmpMpz.v);
    const int rawCmp = mpz_cmp(aMpz.v, bMpz.v);
    const int expectedCmp = (rawCmp > 0) - (rawCmp < 0);
    CHECK(mpz_sgn(cmpMpz.v) == expectedCmp);

    // Hash：结果是非负 Int，数值等于 C API 的 32 位哈希
    uint32_t apiHash = 0;
    REQUIRE(biu_int_hash32(&f.ctx, a, &apiHash));
    biu_ptr hash = dispatch(BIU_OP_IDX_HASH, a, nullptr);
    Mpz hashMpz;
    snapshotInt(&f.ctx, hash, hashMpz.v);
    CHECK(mpz_sgn(hashMpz.v) >= 0);
    CHECK(mpz_cmp_ui(hashMpz.v, apiHash) == 0);

    // 结果是新实例（不是某个输入）
    CHECK(dispatch(BIU_OP_IDX_ADD, a, b) != a);
    CHECK(dispatch(BIU_OP_IDX_ADD, a, b) != b);

    // 符号路径入口（biu_call_op）与按索引入口一致：Add
    biu_ptr addSym = biu_op_symbol_at(&f.ctx, BIU_OP_POS_ADD);
    REQUIRE(addSym != nullptr);
    f.ctx.exception = nullptr;
    biu_ptr symbolResult = biu_call_op(&f.ctx, addSym, a, b);
    REQUIRE(symbolResult != nullptr);
    CHECK(f.ctx.exception == nullptr);
    Mpz symbolExpected;
    mpz_add(symbolExpected.v, aMpz.v, bMpz.v);
    checkIntEqMpz(&f.ctx, symbolResult, symbolExpected.v, "symbol add");
}

TEST_CASE("Int.CompareProtocol", "[int]")
{
    IntFixture f;

    auto boolResult = [&](biu_op_pos pos, biu_ptr a, biu_ptr b) -> biu_ptr {
        biu_ptr op = biu_op_symbol_at(&f.ctx, pos);
        REQUIRE(op != nullptr);
        f.ctx.exception = nullptr;
        biu_ptr r = biu_compare(&f.ctx, op, a, b);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr);
        return r;
    };
    biu_ptr t = biu_builtin_var(&f.ctx, "True");
    biu_ptr fl = biu_builtin_var(&f.ctx, "False");
    REQUIRE(t != nullptr);
    REQUIRE(fl != nullptr);

    Mpz one, two, negOne;
    mpz_set_ui(one.v, 1);
    mpz_set_ui(two.v, 2);
    mpz_set_si(negOne.v, -1);
    biu_ptr i1 = intFromMpz(f, one.v);
    biu_ptr i2 = intFromMpz(f, two.v);
    biu_ptr ineg = intFromMpz(f, negOne.v);

    // 六个比较符各取一个真 / 假场景
    CHECK(boolResult(BIU_OP_POS_LT, i1, i2) == t);
    CHECK(boolResult(BIU_OP_POS_LT, i2, i1) == fl);
    CHECK(boolResult(BIU_OP_POS_LE, i1, i1) == t);
    CHECK(boolResult(BIU_OP_POS_GT, i2, i1) == t);
    CHECK(boolResult(BIU_OP_POS_GE, i1, i2) == fl);
    CHECK(boolResult(BIU_OP_POS_EQ, i1, i1) == t);
    CHECK(boolResult(BIU_OP_POS_EQ, i1, i2) == fl);
    CHECK(boolResult(BIU_OP_POS_NEQ, i1, i2) == t);
    CHECK(boolResult(BIU_OP_POS_NEQ, i1, i1) == fl);

    // 异号 / 多 limb
    CHECK(boolResult(BIU_OP_POS_LT, ineg, i1) == t);
    CHECK(boolResult(BIU_OP_POS_LT, ineg, intFromMpz(f, negOne.v)) == fl); // 等值
    Mpz bigA, bigB;
    mpz_set_str(bigA.v, "123456789012345678901234567890", 10);
    mpz_set_str(bigB.v, "123456789012345678901234567891", 10);
    biu_ptr ibigA = intFromMpz(f, bigA.v);
    biu_ptr ibigB = intFromMpz(f, bigB.v);
    CHECK(boolResult(BIU_OP_POS_LT, ibigA, ibigB) == t);
    CHECK(boolResult(BIU_OP_POS_GT, ibigA, ibigB) == fl);
    CHECK(boolResult(BIU_OP_POS_LE, ibigA, intFromMpz(f, bigA.v)) == t); // 容量 / 实例不同

    // 直接把六个比较符号交给 biu_call_op：不占索引 → 置错
    for (int pos = BIU_OP_POS_LT; pos <= BIU_OP_POS_NEQ; ++pos)
    {
        biu_ptr sym = biu_op_symbol_at(&f.ctx, (biu_op_pos)pos);
        REQUIRE(sym != nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_call_op(&f.ctx, sym, i1, i2) == nullptr);
        CHECK(f.ctx.exception != nullptr);
    }
}

TEST_CASE("Int.OpErrors", "[int]")
{
    IntFixture f;

    auto dispatch = [&](biu_op_index index, biu_ptr a, biu_ptr b) -> biu_ptr {
        f.ctx.exception = nullptr;
        return biu_call_op_at(&f.ctx, index, a, b);
    };

    Mpz value;
    mpz_set_str(value.v, "123456789012345678901234567890", 10);
    biu_ptr a = intFromMpz(f, value.v);
    biu_ptr b = intFromMpz(f, value.v);
    biu_ptr zero = f.keep(biu_int_from_i64(&f.ctx, 0));
    biu_ptr sym = biu_builtin_var(&f.ctx, "True");

    // Index / LogicNot 未重载 → 两侧均无匹配 → 置错
    CHECK(dispatch(BIU_OP_IDX_INDEX, a, b) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(dispatch(BIU_OP_IDX_LOGIC_NOT, a, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非 Int 操作数：参数约束 Self（= builtin.Int）在 biu_call 装配层拒绝
    CHECK(dispatch(BIU_OP_IDX_ADD, a, sym) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(dispatch(BIU_OP_IDX_ADD, sym, a) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 非法载荷（size 超出容量）：类型是 builtin.Int，但原语的 biu_int_impl_of 校验拒绝
    biu_bytes *badPayload = f.makePayload(1, 2, {0, 0});
    biu_object *badInst = createGCObject(f.state, true, (biu_ptr)f.intClass(), nullptr, 1);
    object_set_field(badInst, BIU_INT_IMPL_SLOT, (biu_ptr)badPayload, FIELD_TAG_COMMON);
    CHECK(dispatch(BIU_OP_IDX_ADD, (biu_ptr)badInst, a) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // arity 不符：二元缺右操作数 / 一元多给右操作数
    CHECK(dispatch(BIU_OP_IDX_ADD, a, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(dispatch(BIU_OP_IDX_NEG, a, b) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 实现内部错误：除零、负移位计数
    CHECK(dispatch(BIU_OP_IDX_DIV, a, zero) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    biu_ptr negCount = f.keep(biu_int_from_i64(&f.ctx, -3));
    CHECK(dispatch(BIU_OP_IDX_SHIFT_LEFT, a, negCount) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // Convert 未重载：Int 没有 Convert 表项；convert(int, Int) 失败（无隐式恒等）
    biu_object *intCls = f.intClass();
    f.ctx.exception = nullptr;
    CHECK(biu_call_convert(&f.ctx, a, (biu_ptr)intCls) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // 失败后合法分派仍成功
    f.ctx.exception = nullptr;
    biu_ptr ok = biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, a, b);
    REQUIRE(ok != nullptr);
    CHECK(f.ctx.exception == nullptr);
    Mpz expected;
    mpz_add(expected.v, value.v, value.v);
    checkIntEqMpz(&f.ctx, ok, expected.v, "after dispatch errors");
}

TEST_CASE("Int.OpsSurviveGC", "[int]")
{
    IntFixture f;

    Mpz aMpz, bMpz;
    mpz_set_str(aMpz.v, "123456789012345678901234567890", 10);
    mpz_set_str(bMpz.v, "98765432109876543210987654321", 10);
    biu_ptr a = intFromMpz(f, aMpz.v);
    biu_ptr b = intFromMpz(f, bMpz.v);

    // 回收前：每种运算一次，结果与哈希全部 pin 住
    biu_ptr sum1 = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, a, b));
    biu_ptr and1 = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_AND, a, b));
    biu_ptr cmp1 = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_COMPARE, a, b));
    uint32_t hash1 = 0;
    REQUIRE(biu_int_hash32(&f.ctx, a, &hash1));
    REQUIRE(sum1 != nullptr);
    REQUIRE(and1 != nullptr);
    REQUIRE(cmp1 != nullptr);
    CHECK(f.ctx.exception == nullptr);

    Mpz expectedSum, expectedAnd;
    mpz_add(expectedSum.v, aMpz.v, bMpz.v);
    mpz_and(expectedAnd.v, aMpz.v, bMpz.v);
    checkIntEqMpz(&f.ctx, sum1, expectedSum.v, "pre-GC add");
    checkIntEqMpz(&f.ctx, and1, expectedAnd.v, "pre-GC and");

    // 两轮完整 GC：builtin module / Int class / __op_table 均经 pin 的 module 可达
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    biu_object *cls = f.intClass();
    REQUIRE(cls != nullptr);
    biu_ptr tablePtr = biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]);
    REQUIRE(tablePtr != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_op_table_check(&f.ctx, tablePtr));
    CHECK(f.ctx.exception == nullptr);

    // 回收前的操作数 / 结果仍完好
    checkIntEqMpz(&f.ctx, sum1, expectedSum.v, "post-GC sum1");
    checkIntEqMpz(&f.ctx, and1, expectedAnd.v, "post-GC and1");
    Mpz cmpMpz;
    snapshotInt(&f.ctx, cmp1, cmpMpz.v);
    CHECK(mpz_sgn(cmpMpz.v) > 0); // a > b

    // 回收后重新分派：数值行为与回收前一致
    biu_ptr sum2 = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_ADD, a, b));
    biu_ptr and2 = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_BIT_AND, a, b));
    biu_ptr cmp2 = f.keep(biu_call_op_at(&f.ctx, BIU_OP_IDX_COMPARE, a, b));
    REQUIRE(sum2 != nullptr);
    REQUIRE(and2 != nullptr);
    REQUIRE(cmp2 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    checkIntEqMpz(&f.ctx, sum2, expectedSum.v, "post-GC add");
    checkIntEqMpz(&f.ctx, and2, expectedAnd.v, "post-GC and");
    Mpz cmp2Mpz;
    snapshotInt(&f.ctx, cmp2, cmp2Mpz.v);
    CHECK(mpz_cmp(cmp2Mpz.v, cmpMpz.v) == 0);

    // 回收后 Hash 稳定
    uint32_t hash2 = 0;
    REQUIRE(biu_int_hash32(&f.ctx, a, &hash2));
    CHECK(hash2 == hash1);

    // 回收后比较协议仍可用
    biu_ptr lt = biu_op_symbol_at(&f.ctx, BIU_OP_POS_LT);
    REQUIRE(lt != nullptr);
    f.ctx.exception = nullptr;
    biu_ptr boolRes = biu_compare(&f.ctx, lt, a, b);
    REQUIRE(boolRes != nullptr);
    CHECK(boolRes == biu_builtin_var(&f.ctx, "False")); // a > b → a < b 为假
}

TEST_CASE("Int.BiuNewZero", "[int]")
{
    IntFixture f;

    // biu_new(builtin.Int) → 实例（容量 1），成员预填充把 $impl 写为零值载荷
    biu_ptr instPtr = (biu_ptr)biu_new(&f.ctx, (biu_ptr)f.intClass(), (biu_ptr)f.state->emptyTuple, nullptr);
    REQUIRE(instPtr != nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_object *inst = (biu_object *)instPtr;
    CHECK(inst->head.type == GC_TYPE_OBJECT);
    CHECK(inst->extendType == 0);
    CHECK(inst->type == (biu_ptr)f.intClass());
    CHECK(inst->size == 1);

    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, instPtr);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == 0); // Int() = 0
    CHECK(f.payloadSize(instPtr) == sizeof(biu_int_impl));
    pinGCItem(f.state, instPtr);
}

TEST_CASE("Int.MemberAccess", "[int]")
{
    IntFixture f;

    biu_ptr v = f.keep(biu_int_from_u64(&f.ctx, 42));
    REQUIRE(v != nullptr);

    // 成员索引表生效：按名 "$impl" 取到实例 body[0] 的同一对象（ops.h §3）
    biu_bytes *name = makeBytes(f.state, "$impl");
    biu_ptr got = biu_get(&f.ctx, v, name);
    REQUIRE(got != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(got == biu_slot_ptr(((biu_object *)v)->body[BIU_INT_IMPL_SLOT]));
    CHECK(((biu_object *)got)->head.type == GC_TYPE_BYTES);
}

TEST_CASE("Int.GCSurvival", "[int]")
{
    IntFixture f;

    biu_ptr v = biu_int_from_i64(&f.ctx, -12345);
    REQUIRE(v != nullptr);
    pinGCItem(f.state, v);

    // 两周期收集后（builtin module 与实例均 pin）实例 / 载荷仍可读
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);

    CHECK(biu_int_is(&f.ctx, v));
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, v);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == -1);
    CHECK(impl->limbs[0] == (mp_limb_t)12345);

    unpinGCItem(v);
}
