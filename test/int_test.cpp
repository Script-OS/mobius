// 单元测试：builtin.Int 大整数类型（docs/runtime/bigint.md + src/biu_rt/bigint.h/.c）
//
// 覆盖（本轮范围 = 类型定义 + 载荷 + 构造 + biu_new 零值预填充，**不含任何算术**）：
//   1. 类型对象：builtin.Int 是普通 class（extendType = CLASS、type → builtin.Class、
//      成员索引表恰 1 项 `$impl`、__op_table 为 NULL、body[5] 装有预填充函数对象）；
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

    // 本轮不含运算符：__op_table 留空
    CHECK(biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]) == nullptr);

    // class body[5]（成员预填充函数）已安装（biu_new 零值构造，bigint.md §biu_new）
    CHECK(biu_slot_ptr(cls->body[BIU_CLASS_AST_FIELD]) != nullptr);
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
    f.ctx.error = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "", 0) == nullptr);
    CHECK(f.ctx.error != nullptr);
    f.ctx.error = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "1_0", 3) == nullptr);
    CHECK(f.ctx.error != nullptr);
    f.ctx.error = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "-1", 2) == nullptr);
    CHECK(f.ctx.error != nullptr);
    f.ctx.error = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, nullptr, 4) == nullptr);
    CHECK(f.ctx.error != nullptr);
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
    CHECK(f.ctx.error != nullptr);
    f.ctx.error = nullptr;

    // n 超出 int32 计数范围（在分配前拒绝）
    CHECK(biu_int_new(&f.ctx, 1, nullptr, (size_t)INT32_MAX + 1) == nullptr);
    CHECK(f.ctx.error != nullptr);
    f.ctx.error = nullptr;

    // builtin 未注册 → 无法确定实例类型
    runtime_ctx noBuiltins = f.ctx;
    noBuiltins.builtins = nullptr;
    noBuiltins.error = nullptr;
    CHECK(biu_int_new(&noBuiltins, 1, nullptr, 0) == nullptr);
    CHECK(noBuiltins.error != nullptr);
    CHECK(biu_int_class(&noBuiltins) == nullptr); // 纯查询不置错
    CHECK(noBuiltins.error != nullptr);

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
        f.ctx.error = nullptr;
        CHECK(biu_int_impl_of(&f.ctx, inst) == nullptr);
        CHECK(f.ctx.error != nullptr);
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

    f.ctx.error = nullptr;
    CHECK(biu_int_impl_of(&f.ctx, (biu_ptr)f.intClass()) == nullptr);
    CHECK(f.ctx.error != nullptr);
}

TEST_CASE("Int.BiuNewZero", "[int]")
{
    IntFixture f;

    // biu_new(builtin.Int) → 实例（容量 1），成员预填充把 $impl 写为零值载荷
    biu_ptr instPtr = (biu_ptr)biu_new(&f.ctx, (biu_ptr)f.intClass(), (biu_ptr)f.state->emptyTuple, nullptr);
    REQUIRE(instPtr != nullptr);
    CHECK(f.ctx.error == nullptr);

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
    CHECK(f.ctx.error == nullptr);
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
