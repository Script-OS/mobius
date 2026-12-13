// builtin.Int —— 大整数载荷校验、构造、算术 / 位运算 / 移位 / 比较 / 哈希与运算符装配
//（docs/runtime/bigint.md）。
//
// 算术层只使用 libgmp 的 mpn（low-level）接口：mpn_cmp / mpn_add / mpn_sub / mpn_mul /
// mpn_mul_1 / mpn_tdiv_qr / mpn_lshift / mpn_rshift / mpn_add_1 / mpn_sub_1 / mpn_copyi /
// mpn_zero。临时 limb 缓冲用 malloc（不进 GC 堆），每条出口成对释放；结果一律交
// biu_int_new 规范化（裁剪高位零 limb、零归 size = 0）。
//
// 数值语义：除 / 取余截断向零；位运算与右移为无限二进制补码 / 算术右移；Hash 返回
// [0, 2^32) 的非负 Int。载荷格式、不变量、对齐前提与错误/GC 纪律见 bigint.h 头注释。

#include "bigint.h"

#include "layout.h"
#include "op_enum.h"
#include "runtime.h"
#include "type_sys.h"
#include "murmur/MurmurHash3.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- 编译期前提（bigint.h §对齐）----
// limbs 紧随 8 字节头（64 位 limb 时）；biu_bytes.value 位于对象内偏移 16。
// 两者同为 _Alignof(mp_limb_t) 的整数倍，故 createGCBytes 的对齐分配即可满足
// mp_limb_t 对齐要求。
_Static_assert(sizeof(biu_int_impl) % _Alignof(mp_limb_t) == 0,
               "biu_int_impl 头部大小必须是 mp_limb_t 对齐的整数倍");
_Static_assert(offsetof(biu_bytes, value) % _Alignof(mp_limb_t) == 0,
               "biu_bytes.value 必须满足 mp_limb_t 对齐");

// 错误哨兵：仅作非 NULL 标志（绝非 GC 对象，不会被追踪）。
static gc_head biu_int_error_sentinel = {0};

static void biu_int_error(runtime_ctx *ctx)
{
    if (ctx != NULL)
        ctx->error = (biu_ptr)&biu_int_error_sentinel;
}

// biu_bytes 与 C 字符串比较（成员名定位用）
static bool biu_int_bytes_eq_cstr(biu_ptr p, const char *s)
{
    if (p == NULL || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
        return false;
    biu_bytes *b = (biu_bytes *)p;
    size_t len = strlen(s);
    return b->size == len && memcmp(b->value, s, len) == 0;
}

static biu_bytes *biu_int_mk_bytes(GCState *state, const char *text)
{
    size_t len = strlen(text);
    biu_bytes *b = createGCBytes(state, false, len);
    if (b != NULL && len > 0)
        memcpy(b->value, text, len);
    return b;
}

// ---- 类型对象与载荷视图 ----

biu_ptr biu_int_class(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr cls = biu_builtin_var(ctx, "Int");
    if (cls == NULL || ((biu_object *)cls)->head.type != GC_TYPE_OBJECT)
        return NULL;
    if (((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return cls;
}

bool biu_int_is(runtime_ctx *ctx, biu_ptr obj)
{
    if (obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *o = (biu_object *)obj;
    if (o->extendType != 0)
        return false; // 类型对象 / module 等扩展形态不是实例
    biu_object *cls = (biu_object *)biu_int_class(ctx);
    if (cls == NULL)
        return false; // builtin 未注册 → 无 builtin.Int 概念
    return biu_class_of(o->type) == cls;
}

const biu_int_impl *biu_int_impl_of(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL)
        return NULL; // 无 ctx 无法置错
    if (!biu_int_is(ctx, obj))
    {
        biu_int_error(ctx);
        return NULL;
    }
    biu_object *o = (biu_object *)obj;
    // 容量固定 1（成员索引表恰 1 项），槽位常量即 $impl
    biu_ptr payloadPtr = biu_slot_ptr(o->body[BIU_INT_IMPL_SLOT]);
    if (payloadPtr == NULL || ((biu_object *)payloadPtr)->head.type != GC_TYPE_BYTES)
    {
        biu_int_error(ctx); // $impl 缺失 / 非 bytes
        return NULL;
    }
    biu_bytes *payload = (biu_bytes *)payloadPtr;
    const size_t header = sizeof(biu_int_impl);
    const size_t limbSize = sizeof(mp_limb_t);
    if (payload->size < header || (payload->size - header) % limbSize != 0)
    {
        biu_int_error(ctx); // 载荷过短 / 长度非 limb 整数倍
        return NULL;
    }
    if ((uintptr_t)payload->value % _Alignof(biu_int_impl) != 0)
    {
        biu_int_error(ctx); // 未对齐（理论上不可达，防御性）
        return NULL;
    }
    const biu_int_impl *impl = (const biu_int_impl *)payload->value;
    const size_t capacity = (payload->size - header) / limbSize;
    if (capacity > (size_t)INT32_MAX)
    {
        biu_int_error(ctx); // 容量超出带符号 limb 计数的表示范围
        return NULL;
    }
    const int32_t size = impl->size;
    if (size == INT32_MIN)
    {
        biu_int_error(ctx); // -size 不可表示
        return NULL;
    }
    const size_t mag = (size < 0) ? (size_t)(-(int64_t)size) : (size_t)size;
    if (mag > capacity)
    {
        biu_int_error(ctx); // 计数超出容量
        return NULL;
    }
    if (mag > 0 && impl->limbs[mag - 1] == 0)
    {
        biu_int_error(ctx); // 非规范化（最高位 limb 为 0）
        return NULL;
    }
    return impl;
}

// ---- 内部辅助：幅值 / 符号 / 容量 / 临时缓冲 ----

// |size|（limb 数）。调用方须保证 impl 已经过 biu_int_impl_of 校验。
static size_t biu_int_mag_size(const biu_int_impl *impl)
{
    return impl->size < 0 ? (size_t)(-(int64_t)impl->size) : (size_t)impl->size;
}

// 数值符号：-1 / 0 / +1（size 的符号即数值符号）。
static int biu_int_sign_value(const biu_int_impl *impl)
{
    return (impl->size > 0) - (impl->size < 0);
}

// 结果 limb 数是否可表示：<= INT32_MAX（载荷 size 的上限）且载荷字节数不溢出。
static bool biu_int_limb_count_ok(size_t n)
{
    return n <= (size_t)INT32_MAX &&
           n <= (SIZE_MAX - sizeof(biu_int_impl)) / sizeof(mp_limb_t);
}

// 临时 limb 缓冲（malloc；不进 GC 堆）。n == 0 返回 NULL（合法，调用方按幅值为零处理）。
static mp_limb_t *biu_int_alloc_limbs(size_t n)
{
    if (n == 0)
        return NULL;
    if (n > SIZE_MAX / sizeof(mp_limb_t))
        return NULL;
    return (mp_limb_t *)malloc(n * sizeof(mp_limb_t));
}

// 幅值比较：先比 limb 数，等长用 mpn_cmp（两级都假定输入已规范化）。
static int biu_int_cmp_mag(const mp_limb_t *a, size_t ma, const mp_limb_t *b, size_t mb)
{
    if (ma != mb)
        return ma < mb ? -1 : 1;
    if (ma == 0)
        return 0;
    int r = mpn_cmp(a, b, (mp_size_t)ma);
    return (r > 0) - (r < 0);
}

// 复制为新的规范 Int 实例。
static biu_ptr biu_int_copy(runtime_ctx *ctx, const biu_int_impl *a)
{
    size_t m = biu_int_mag_size(a);
    return biu_int_new(ctx, biu_int_sign_value(a), m ? a->limbs : NULL, m);
}

// ---- 构造 ----

biu_ptr biu_int_new(runtime_ctx *ctx, int sign, const mp_limb_t *limbs, size_t n)
{
    if (ctx == NULL || ctx->state == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    if (n > (size_t)INT32_MAX)
    {
        biu_int_error(ctx); // limb 计数超出 int32 表示
        return NULL;
    }
    if (n > 0 && limbs == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    biu_object *cls = (biu_object *)biu_int_class(ctx);
    if (cls == NULL)
    {
        biu_int_error(ctx); // builtin 未注册 → 无法确定实例类型
        return NULL;
    }
    // 规范化：裁剪高位零 limb；幅值为 0 时符号归零（零的唯一表示）
    size_t mag = n;
    while (mag > 0 && limbs[mag - 1] == 0)
        --mag;
    int32_t size = 0;
    if (mag > 0)
        size = (sign < 0) ? -(int32_t)mag : (int32_t)mag;
    // $impl 载荷：容量按调用方给出的 n 分配（>= mag）
    const size_t limbSize = sizeof(mp_limb_t);
    const size_t payloadSize = sizeof(biu_int_impl) + n * limbSize;
    biu_bytes *payload = createGCBytes(ctx->state, true, payloadSize);
    if (payload == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    biu_int_impl *impl = (biu_int_impl *)payload->value;
    impl->size = size;
    if (mag > 0)
        mpn_copyi(impl->limbs, limbs, (mp_size_t)mag);
    if (n > mag)
        mpn_zero(impl->limbs + mag, (mp_size_t)(n - mag));
    // 实例：普通对象（extendType == 0），容量 1，body[0] = $impl
    biu_object *inst = createGCObject(ctx->state, true, (biu_ptr)cls, NULL, 1);
    if (inst == NULL)
    {
        unpinGCItem(payload);
        biu_int_error(ctx);
        return NULL;
    }
    object_set_field(inst, BIU_INT_IMPL_SLOT, (biu_ptr)payload, FIELD_TAG_COMMON);
    // 载荷经实例 body 槽可达；两者均为本次调用私有 → 交调用方前解除 pin
    unpinGCItem(payload);
    unpinGCItem(inst);
    return (biu_ptr)inst;
}

// 符号 + 64 位幅值 → 实例（按 GMP_LIMB_BITS 切分 limb）
static biu_ptr biu_int_from_u64_sign(runtime_ctx *ctx, int sign, uint64_t value)
{
    mp_limb_t tmp[(64 + GMP_LIMB_BITS - 1) / GMP_LIMB_BITS];
    size_t n = 0;
#if GMP_LIMB_BITS >= 64
    if (value != 0)
    {
        tmp[0] = (mp_limb_t)value;
        n = 1;
    }
#else
    {
        uint64_t v = value;
        while (v != 0)
        {
            tmp[n++] = (mp_limb_t)v;
            v >>= GMP_LIMB_BITS;
        }
    }
#endif
    return biu_int_new(ctx, sign, (n == 0) ? NULL : tmp, n);
}

biu_ptr biu_int_from_u64(runtime_ctx *ctx, uint64_t value)
{
    return biu_int_from_u64_sign(ctx, 1, value);
}

biu_ptr biu_int_from_i64(runtime_ctx *ctx, int64_t value)
{
    if (value < 0)
    {
        // INT64_MIN 安全：先 +1 再取负，再补 1
        const uint64_t mag = (uint64_t)(-(value + 1)) + 1;
        return biu_int_from_u64_sign(ctx, -1, mag);
    }
    return biu_int_from_u64_sign(ctx, 1, (uint64_t)value);
}

// ---- 十进制数字串 → 实例（docs/grammar/exp.md §9.3 的大整数字面量）----

biu_ptr biu_int_from_decimal(runtime_ctx *ctx, const char *digits, size_t len)
{
    if (ctx == NULL || ctx->state == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    if (digits == NULL || len == 0)
    {
        biu_int_error(ctx); // 空字面量
        return NULL;
    }
    for (size_t i = 0; i < len; ++i)
    {
        if (digits[i] < '0' || digits[i] > '9')
        {
            biu_int_error(ctx); // 非十进制数字（符号 / 分隔符应由前端处理）
            return NULL;
        }
    }
    // 剥前导零（'0' 串 = 规范零，不需要任何 limb）
    size_t first = 0;
    while (first < len && digits[first] == '0')
        ++first;
    biu_object *cls = (biu_object *)biu_int_class(ctx);
    if (cls == NULL)
    {
        biu_int_error(ctx); // builtin 未注册 → 无法确定实例类型
        return NULL;
    }
    if (first == len)
    {
        // 全零 → 规范零（容量 0 的载荷）
        return biu_int_new(ctx, 1, NULL, 0);
    }
    const size_t sig = len - first; // 有效数字位数
    // 容量上界：每位十进制至多 4 bit（log2(10) ≈ 3.32），再留 1 个 limb 余量。
    // 两次溢出守护：sig*4 与 capacity 都不得溢出 / 超出 int32 表示。
    if (sig > (SIZE_MAX - 8) / 4)
    {
        biu_int_error(ctx); // 位数过多（容量计算会溢出）
        return NULL;
    }
    const size_t capacity = sig * 4 / GMP_LIMB_BITS + 2;
    if (capacity > (size_t)INT32_MAX)
    {
        biu_int_error(ctx); // 容量超出带符号 limb 计数的表示范围
        return NULL;
    }
    const size_t limbSize = sizeof(mp_limb_t);
    const size_t payloadSize = sizeof(biu_int_impl) + capacity * limbSize;
    biu_bytes *payload = createGCBytes(ctx->state, /*pin=*/true, payloadSize);
    if (payload == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    biu_int_impl *impl = (biu_int_impl *)payload->value;
    // 逐位 base-10 累加：value = value*10 + digit（mpn_mul_1 / mpn_add_1，rp == sp 原地）。
    // 注：不用 mpn_set_str——它接受的是**二进制编码的数字**（每字节 0..base-1），不是
    // ASCII 数字字符；这里直接累加既省一次 ASCII→digits 的临时缓冲，也不必按平台
    // 判断 GMP 的 digit 约定。容量上界（4 bit/位）保证不会写出界。
    mp_size_t written = 0;
    for (size_t i = first; i < len; ++i)
    {
        const mp_limb_t digit = (mp_limb_t)(digits[i] - '0');
        if (written == 0)
        {
            // 首个非零数字：0*10 + d = d。不能用 mpn_add_1(…, 0, d) —— n == 0 时
            // 它的返回值语义是「进位」（只可能是 0/1），装不下 2..9。
            if (digit != 0)
            {
                impl->limbs[0] = digit;
                written = 1;
            }
            continue;
        }
        mp_limb_t carry = mpn_mul_1(impl->limbs, impl->limbs, written, 10);
        if (carry != 0)
            impl->limbs[written++] = carry;
        carry = mpn_add_1(impl->limbs, impl->limbs, written, digit);
        if (carry != 0)
            impl->limbs[written++] = carry;
    }
    impl->size = (int32_t)written;
    // 未用到的容量尾部清零：载荷内容确定（不变量只要求 |size| 个 limb，但与
    // biu_int_new 的分配形态保持一致）
    if ((size_t)written < capacity)
        mpn_zero(impl->limbs + written, (mp_size_t)(capacity - (size_t)written));
    // 实例：普通对象（extendType == 0），容量 1，body[0] = $impl
    biu_object *inst = createGCObject(ctx->state, /*pin=*/true, (biu_ptr)cls, NULL, 1);
    if (inst == NULL)
    {
        unpinGCItem(payload);
        biu_int_error(ctx);
        return NULL;
    }
    object_set_field(inst, BIU_INT_IMPL_SLOT, (biu_ptr)payload, FIELD_TAG_COMMON);
    // 载荷经实例 body 槽可达；两者均为本次调用私有 → 交调用方前解除 pin
    unpinGCItem(payload);
    unpinGCItem(inst);
    return (biu_ptr)inst;
}

// ---- 数值原语：比较 / 取负 / 加 / 减 ----

biu_ptr biu_int_compare(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ib = biu_int_impl_of(ctx, b);
    if (ib == NULL)
        return NULL;
    const int sa = biu_int_sign_value(ia);
    const int sb = biu_int_sign_value(ib);
    int cmp;
    if (sa != sb)
    {
        cmp = sa < sb ? -1 : 1; // 异号：符号即大小关系（含零）
    }
    else if (sa == 0)
    {
        cmp = 0; // 0 == 0
    }
    else
    {
        cmp = biu_int_cmp_mag(ia->limbs, biu_int_mag_size(ia), ib->limbs, biu_int_mag_size(ib));
        if (sa < 0)
            cmp = -cmp; // 同为负：幅值大者数值小
    }
    return biu_int_from_i64(ctx, (int64_t)cmp);
}

biu_ptr biu_int_neg(runtime_ctx *ctx, biu_ptr a)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const int sign = biu_int_sign_value(ia);
    const size_t m = biu_int_mag_size(ia);
    return biu_int_new(ctx, -sign, m ? ia->limbs : NULL, m);
}

// 公共加减实现：negateB 时把 b 的符号取反（Sub = Add(a, -b)，不额外分配中间对象）。
static biu_ptr biu_int_add_signed(runtime_ctx *ctx, biu_ptr a, biu_ptr b, bool negateB)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ib = biu_int_impl_of(ctx, b);
    if (ib == NULL)
        return NULL;

    const int sa = biu_int_sign_value(ia);
    const int sb = negateB ? -biu_int_sign_value(ib) : biu_int_sign_value(ib);
    const size_t ma = biu_int_mag_size(ia);
    const size_t mb = biu_int_mag_size(ib);

    // 一方为零：复制另一方（零只在双方都为零时出现，由 biu_int_new 归一）
    if (sa == 0)
        return biu_int_new(ctx, sb, mb ? ib->limbs : NULL, mb);
    if (sb == 0)
        return biu_int_new(ctx, sa, ma ? ia->limbs : NULL, ma);

    if (sa == sb)
    {
        // 同号相加：容量 max+1（进位），mpn_add 要求第一个操作数不短于第二个
        if (ma > (size_t)INT32_MAX - 1)
        {
            biu_int_error(ctx);
            return NULL;
        }
        const size_t n = (ma > mb ? ma : mb) + 1;
        if (!biu_int_limb_count_ok(n))
        {
            biu_int_error(ctx);
            return NULL;
        }
        mp_limb_t *buf = biu_int_alloc_limbs(n);
        if (buf == NULL)
        {
            biu_int_error(ctx);
            return NULL;
        }
        const mp_limb_t *ap = ia->limbs;
        const mp_limb_t *bp = ib->limbs;
        mp_size_t an = (mp_size_t)ma;
        mp_size_t bn = (mp_size_t)mb;
        if (an < bn)
        {
            const mp_limb_t *tp = ap;
            ap = bp;
            bp = tp;
            const mp_size_t tn = an;
            an = bn;
            bn = tn;
        }
        const mp_limb_t carry = mpn_add(buf, ap, an, bp, bn);
        size_t len = (ma > mb ? ma : mb);
        if (carry != 0)
            buf[len++] = carry;
        // 只传实际有效 limb 数：carry == 0 时 buf[max] 未被 mpn_add 写入（容量留作进位）
        biu_ptr r = biu_int_new(ctx, sa, buf, len);
        free(buf);
        return r;
    }

    // 异号：先比幅值；相等 → 规范零；否则大幅值减小幅值，符号取大幅值一方
    const int magCmp = biu_int_cmp_mag(ia->limbs, ma, ib->limbs, mb);
    if (magCmp == 0)
        return biu_int_new(ctx, 1, NULL, 0);
    const mp_limb_t *large = (magCmp > 0) ? ia->limbs : ib->limbs;
    const mp_limb_t *small = (magCmp > 0) ? ib->limbs : ia->limbs;
    const size_t nlarge = (magCmp > 0) ? ma : mb;
    const size_t nsmall = (magCmp > 0) ? mb : ma;
    const int sign = (magCmp > 0) ? sa : sb;
    mp_limb_t *buf = biu_int_alloc_limbs(nlarge);
    if (buf == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    mpn_sub(buf, large, (mp_size_t)nlarge, small, (mp_size_t)nsmall);
    biu_ptr r = biu_int_new(ctx, sign, buf, nlarge);
    free(buf);
    return r;
}

biu_ptr biu_int_add(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    return biu_int_add_signed(ctx, a, b, false);
}

biu_ptr biu_int_sub(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    return biu_int_add_signed(ctx, a, b, true);
}

// ---- 数值原语：乘法 ----

biu_ptr biu_int_mul(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ib = biu_int_impl_of(ctx, b);
    if (ib == NULL)
        return NULL;
    const size_t ma = biu_int_mag_size(ia);
    const size_t mb = biu_int_mag_size(ib);
    if (ma == 0 || mb == 0)
        return biu_int_new(ctx, 1, NULL, 0); // 任一为零 → 规范零
    if (ma > (size_t)INT32_MAX - mb)
    {
        biu_int_error(ctx); // 容量 nA+nB 超出 limb 计数表示
        return NULL;
    }
    const size_t n = ma + mb;
    if (!biu_int_limb_count_ok(n))
    {
        biu_int_error(ctx);
        return NULL;
    }
    mp_limb_t *buf = biu_int_alloc_limbs(n);
    if (buf == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    const mp_limb_t *ap = ia->limbs;
    const mp_limb_t *bp = ib->limbs;
    size_t an = ma;
    size_t bn = mb;
    if (an < bn)
    {
        const mp_limb_t *tp = ap;
        ap = bp;
        bp = tp;
        const size_t tn = an;
        an = bn;
        bn = tn;
    }
    if (bn == 1)
    {
        // 单 limb 因子：mpn_mul_1（写入 an 个 limb，返回高位进位）
        buf[an] = mpn_mul_1(buf, ap, (mp_size_t)an, bp[0]);
    }
    else
    {
        mpn_mul(buf, ap, (mp_size_t)an, bp, (mp_size_t)bn);
    }
    const int sign = biu_int_sign_value(ia) * biu_int_sign_value(ib);
    biu_ptr r = biu_int_new(ctx, sign, buf, n);
    free(buf);
    return r;
}

// ---- 数值原语：除法 / 取余（截断向零）----

// 前导零计数（除数为 0 不可达；防御性返回 limb 宽度）。
static unsigned biu_int_leading_zeros(mp_limb_t x)
{
    if (x == 0)
        return (unsigned)GMP_LIMB_BITS;
    unsigned n = 0;
    const mp_limb_t top = (mp_limb_t)1 << (GMP_LIMB_BITS - 1);
    while ((x & top) == 0)
    {
        x <<= 1;
        ++n;
    }
    return n;
}

// 内部 divmod：按幅值算 |q| / |r|，再按截断语义定符号。
// 成功写出两个**未 pin** 的新实例（q 在 r 构造期间临时 pin）；调用方负责让最终结果可达。
static bool biu_int_divmod_impl(runtime_ctx *ctx, const biu_int_impl *a, const biu_int_impl *b,
                                biu_ptr *qOut, biu_ptr *rOut)
{
    *qOut = NULL;
    *rOut = NULL;
    if (ctx == NULL || ctx->state == NULL)
        return false; // 无法置错 / 无法分配

    const int sa = biu_int_sign_value(a);
    const int sb = biu_int_sign_value(b);
    const size_t ma = biu_int_mag_size(a);
    const size_t mb = biu_int_mag_size(b);
    if (sb == 0)
    {
        biu_int_error(ctx); // 除数为零
        return false;
    }

    // 被除数为零 → 商余皆零
    if (sa == 0)
    {
        biu_ptr q = biu_int_new(ctx, 1, NULL, 0);
        if (q == NULL)
            return false;
        pinGCItem(ctx->state, q);
        biu_ptr r = biu_int_new(ctx, 1, NULL, 0);
        unpinGCItem(q);
        if (r == NULL)
            return false;
        *qOut = q;
        *rOut = r;
        return true;
    }

    const int magCmp = biu_int_cmp_mag(a->limbs, ma, b->limbs, mb);

    // |a| == |b| → 商 ±1、余 0
    if (magCmp == 0)
    {
        biu_ptr q = biu_int_from_i64(ctx, (sa == sb) ? 1 : -1);
        if (q == NULL)
            return false;
        pinGCItem(ctx->state, q);
        biu_ptr r = biu_int_new(ctx, 1, NULL, 0);
        unpinGCItem(q);
        if (r == NULL)
            return false;
        *qOut = q;
        *rOut = r;
        return true;
    }

    // |a| < |b| → 商 0、余 a（复制，符号随 a）
    if (magCmp < 0)
    {
        biu_ptr q = biu_int_new(ctx, 1, NULL, 0);
        if (q == NULL)
            return false;
        pinGCItem(ctx->state, q);
        biu_ptr r = biu_int_copy(ctx, a);
        unpinGCItem(q);
        if (r == NULL)
            return false;
        *qOut = q;
        *rOut = r;
        return true;
    }

    // |b| == 1 → 商 = ±a、余 0
    if (mb == 1 && b->limbs[0] == 1)
    {
        biu_ptr q = biu_int_new(ctx, sa * sb, a->limbs, ma);
        if (q == NULL)
            return false;
        pinGCItem(ctx->state, q);
        biu_ptr r = biu_int_new(ctx, 1, NULL, 0);
        unpinGCItem(q);
        if (r == NULL)
            return false;
        *qOut = q;
        *rOut = r;
        return true;
    }

    // 一般情形：GMP 除法要求除数最高位为 1，故先左移 clz 位、算完把余数右移还原。
    const unsigned shift = biu_int_leading_zeros(b->limbs[mb - 1]);
    mp_limb_t *dp = biu_int_alloc_limbs(mb);
    mp_limb_t *np = biu_int_alloc_limbs(ma + 1);
    if (dp == NULL || np == NULL)
    {
        free(dp);
        free(np);
        biu_int_error(ctx);
        return false;
    }
    if (shift != 0)
        mpn_lshift(dp, b->limbs, (mp_size_t)mb, shift);
    else
        mpn_copyi(dp, b->limbs, (mp_size_t)mb);

    mp_limb_t top = 0;
    if (shift != 0)
        top = mpn_lshift(np, a->limbs, (mp_size_t)ma, shift);
    else
        mpn_copyi(np, a->limbs, (mp_size_t)ma);
    np[ma] = top;
    // 归一化后被除数的有效长度（最高 limb 可能为零）
    const size_t na = (np[ma] != 0) ? (ma + 1) : ma;
    const size_t qn = na - mb + 1; // nn >= dn（前面已保证 |a| > |b|）

    mp_limb_t *qp = biu_int_alloc_limbs(qn);
    mp_limb_t *rp = biu_int_alloc_limbs(mb);
    mp_limb_t *rden = biu_int_alloc_limbs(mb);
    if (qp == NULL || rp == NULL || rden == NULL)
    {
        free(dp);
        free(np);
        free(qp);
        free(rp);
        free(rden);
        biu_int_error(ctx);
        return false;
    }
    mpn_tdiv_qr(qp, rp, 0, np, (mp_size_t)na, dp, (mp_size_t)mb);

    size_t qlen = qn;
    while (qlen > 0 && qp[qlen - 1] == 0)
        --qlen;
    if (shift != 0)
        mpn_rshift(rden, rp, (mp_size_t)mb, shift);
    else
        mpn_copyi(rden, rp, (mp_size_t)mb);
    size_t rlen = mb;
    while (rlen > 0 && rden[rlen - 1] == 0)
        --rlen;

    // 截断语义：商符号 = sign(a)·sign(b)，余数符号随 a、零归规范零
    biu_ptr q = biu_int_new(ctx, sa * sb, qlen ? qp : NULL, qlen);
    biu_ptr r = NULL;
    if (q != NULL)
    {
        pinGCItem(ctx->state, q);
        r = biu_int_new(ctx, sa, rlen ? rden : NULL, rlen);
        unpinGCItem(q);
    }
    free(dp);
    free(np);
    free(qp);
    free(rp);
    free(rden);
    if (q == NULL || r == NULL)
    {
        if (q == NULL && ctx->error == NULL)
            biu_int_error(ctx);
        return false;
    }
    *qOut = q;
    *rOut = r;
    return true;
}

biu_ptr biu_int_div(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ib = biu_int_impl_of(ctx, b);
    if (ib == NULL)
        return NULL;
    biu_ptr q = NULL;
    biu_ptr r = NULL;
    if (!biu_int_divmod_impl(ctx, ia, ib, &q, &r))
        return NULL;
    (void)r; // 余数不可达 → 交 GC（公开入口只返回一个结果，见 bigint.h）
    return q;
}

biu_ptr biu_int_mod(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ib = biu_int_impl_of(ctx, b);
    if (ib == NULL)
        return NULL;
    biu_ptr q = NULL;
    biu_ptr r = NULL;
    if (!biu_int_divmod_impl(ctx, ia, ib, &q, &r))
        return NULL;
    (void)q; // 商不可达 → 交 GC
    return r;
}

// ---- 数值原语：位运算（无限二进制补码）----

// 把 v 写成 n limb 的二进制补码表示（n >= |v|+1；dst 全部被写满）。
static void biu_int_to_twos(mp_limb_t *dst, const biu_int_impl *v, size_t n)
{
    const size_t m = biu_int_mag_size(v);
    mpn_zero(dst, (mp_size_t)n);
    if (m != 0)
        mpn_copyi(dst, v->limbs, (mp_size_t)m);
    if (v->size < 0)
    {
        for (size_t i = 0; i < n; ++i)
            dst[i] = ~dst[i];
        const mp_limb_t carry = mpn_add_1(dst, dst, (mp_size_t)n, 1);
        (void)carry; // n = max|v|+1：最高 limb 留有一位符号扩展，进位必为 0
    }
}

// n limb 补码 → 新 Int 实例（最高位为符号位；负结果取反加一还原幅值）。
static biu_ptr biu_int_from_twos(runtime_ctx *ctx, mp_limb_t *buf, size_t n)
{
    const bool negative = ((buf[n - 1] >> (GMP_LIMB_BITS - 1)) & 1) != 0;
    if (negative)
    {
        for (size_t i = 0; i < n; ++i)
            buf[i] = ~buf[i];
        const mp_limb_t carry = mpn_add_1(buf, buf, (mp_size_t)n, 1);
        (void)carry; // 同上：多余的最高 limb 吸收进位
    }
    return biu_int_new(ctx, negative ? -1 : 1, buf, n);
}

typedef enum biu_int_bit_kind
{
    BIU_INT_BIT_AND = 0,
    BIU_INT_BIT_OR,
    BIU_INT_BIT_XOR,
} biu_int_bit_kind;

static biu_ptr biu_int_bitwise(runtime_ctx *ctx, biu_ptr a, biu_ptr b, biu_int_bit_kind kind)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ib = biu_int_impl_of(ctx, b);
    if (ib == NULL)
        return NULL;
    const size_t ma = biu_int_mag_size(ia);
    const size_t mb = biu_int_mag_size(ib);
    const size_t m = (ma > mb ? ma : mb) + 1; // 多 1 limb 容纳符号位
    if (!biu_int_limb_count_ok(m))
    {
        biu_int_error(ctx);
        return NULL;
    }
    mp_limb_t *ta = biu_int_alloc_limbs(m);
    mp_limb_t *tb = biu_int_alloc_limbs(m);
    if (ta == NULL || tb == NULL)
    {
        free(ta);
        free(tb);
        biu_int_error(ctx);
        return NULL;
    }
    biu_int_to_twos(ta, ia, m);
    biu_int_to_twos(tb, ib, m);
    switch (kind)
    {
    case BIU_INT_BIT_AND:
        for (size_t i = 0; i < m; ++i)
            ta[i] &= tb[i];
        break;
    case BIU_INT_BIT_OR:
        for (size_t i = 0; i < m; ++i)
            ta[i] |= tb[i];
        break;
    case BIU_INT_BIT_XOR:
    default:
        for (size_t i = 0; i < m; ++i)
            ta[i] ^= tb[i];
        break;
    }
    biu_ptr r = biu_int_from_twos(ctx, ta, m);
    free(ta);
    free(tb);
    return r;
}

biu_ptr biu_int_bit_not(runtime_ctx *ctx, biu_ptr a)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const int sa = biu_int_sign_value(ia);
    const size_t m = biu_int_mag_size(ia);
    if (sa == 0)
        return biu_int_from_i64(ctx, -1); // ~0 = -1
    if (sa > 0)
    {
        // ~x（x > 0）= -(x+1)：幅值加一、符号取负
        if (!biu_int_limb_count_ok(m + 1))
        {
            biu_int_error(ctx);
            return NULL;
        }
        mp_limb_t *buf = biu_int_alloc_limbs(m + 1);
        if (buf == NULL)
        {
            biu_int_error(ctx);
            return NULL;
        }
        mpn_zero(buf, (mp_size_t)(m + 1));
        mpn_copyi(buf, ia->limbs, (mp_size_t)m);
        const mp_limb_t carry = mpn_add_1(buf, buf, (mp_size_t)(m + 1), 1);
        (void)carry; // 最高 limb 初始为 0，进位必为 0
        biu_ptr r = biu_int_new(ctx, -1, buf, m + 1);
        free(buf);
        return r;
    }
    // ~x（x < 0）= |x|-1：幅值减一、符号为正（|x| == 1 时归一为零）
    mp_limb_t *buf = biu_int_alloc_limbs(m);
    if (buf == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    const mp_limb_t borrow = mpn_sub_1(buf, ia->limbs, (mp_size_t)m, 1);
    (void)borrow; // |x| >= 1，不会借位
    biu_ptr r = biu_int_new(ctx, 1, buf, m);
    free(buf);
    return r;
}

biu_ptr biu_int_bit_and(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    return biu_int_bitwise(ctx, a, b, BIU_INT_BIT_AND);
}

biu_ptr biu_int_bit_or(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    return biu_int_bitwise(ctx, a, b, BIU_INT_BIT_OR);
}

biu_ptr biu_int_bit_xor(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    return biu_int_bitwise(ctx, a, b, BIU_INT_BIT_XOR);
}

// ---- 数值原语：移位 ----

// 解析移位计数：负 → 错误；超出 64 位可表示范围 → huge（左移报错 / 右移饱和）。
static bool biu_int_parse_shift(runtime_ctx *ctx, const biu_int_impl *count, bool *huge,
                                uint64_t *value)
{
    *huge = false;
    *value = 0;
    if (count->size < 0)
    {
        biu_int_error(ctx); // 负移位计数
        return false;
    }
    if (count->size == 0)
        return true;
    const size_t m = biu_int_mag_size(count);
    if (m * GMP_LIMB_BITS > 64)
    {
        *huge = true;
        return true;
    }
#if GMP_LIMB_BITS >= 64
    // 64 位 limb：m 只能是 1（m > 1 已在上面归为 huge）
    *value = (uint64_t)count->limbs[0];
    return true;
#else
    uint64_t v = 0;
    for (size_t i = m; i-- > 0;)
    {
        if (v > (UINT64_MAX >> GMP_LIMB_BITS))
        {
            *huge = true;
            return true;
        }
        v = (v << GMP_LIMB_BITS) | (uint64_t)count->limbs[i];
    }
    *value = v;
    return true;
#endif
}

// 右移饱和结果：非负 → 0，负 → -1。
static biu_ptr biu_int_shift_saturate(runtime_ctx *ctx, int sign)
{
    if (sign < 0)
        return biu_int_from_i64(ctx, -1);
    return biu_int_new(ctx, 1, NULL, 0);
}

biu_ptr biu_int_shl(runtime_ctx *ctx, biu_ptr a, biu_ptr count)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ic = biu_int_impl_of(ctx, count);
    if (ic == NULL)
        return NULL;
    bool huge = false;
    uint64_t sh = 0;
    if (!biu_int_parse_shift(ctx, ic, &huge, &sh))
        return NULL;
    if (ia->size == 0)
        return biu_int_copy(ctx, ia); // 0 << n = 0（n 已确认非负）
    if (huge)
    {
        biu_int_error(ctx); // 结果 limb 数超出可表示上限
        return NULL;
    }
    const size_t m = biu_int_mag_size(ia);
    const uint64_t limbShift64 = sh / GMP_LIMB_BITS;
    const unsigned bitShift = (unsigned)(sh % GMP_LIMB_BITS);
    if (limbShift64 > (uint64_t)INT32_MAX)
    {
        biu_int_error(ctx);
        return NULL;
    }
    const size_t limbShift = (size_t)limbShift64;
    if (m > (size_t)INT32_MAX - limbShift - 1)
    {
        biu_int_error(ctx);
        return NULL;
    }
    const size_t n = m + limbShift + 1;
    if (!biu_int_limb_count_ok(n))
    {
        biu_int_error(ctx);
        return NULL;
    }
    mp_limb_t *buf = biu_int_alloc_limbs(n);
    if (buf == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    mpn_zero(buf, (mp_size_t)n);
    if (bitShift == 0)
    {
        mpn_copyi(buf + limbShift, ia->limbs, (mp_size_t)m);
    }
    else
    {
        const mp_limb_t carry = mpn_lshift(buf + limbShift, ia->limbs, (mp_size_t)m, bitShift);
        buf[limbShift + m] = carry;
    }
    biu_ptr r = biu_int_new(ctx, biu_int_sign_value(ia), buf, n);
    free(buf);
    return r;
}

biu_ptr biu_int_shr(runtime_ctx *ctx, biu_ptr a, biu_ptr count)
{
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return NULL;
    const biu_int_impl *ic = biu_int_impl_of(ctx, count);
    if (ic == NULL)
        return NULL;
    bool huge = false;
    uint64_t sh = 0;
    if (!biu_int_parse_shift(ctx, ic, &huge, &sh))
        return NULL;
    const int sign = biu_int_sign_value(ia);
    if (sign == 0)
        return biu_int_copy(ctx, ia); // 0 >> n = 0
    if (huge)
        return biu_int_shift_saturate(ctx, sign);
    const size_t m = biu_int_mag_size(ia);
    if (sh == 0)
        return biu_int_copy(ctx, ia); // 新副本
    const uint64_t totalBits = (uint64_t)m * GMP_LIMB_BITS;
    if (sh >= totalBits)
        return biu_int_shift_saturate(ctx, sign);
    const size_t limbShift = (size_t)(sh / GMP_LIMB_BITS);
    const unsigned bitShift = (unsigned)(sh % GMP_LIMB_BITS);

    if (sign > 0)
    {
        const size_t outLen = m - limbShift;
        mp_limb_t *buf = biu_int_alloc_limbs(outLen);
        if (buf == NULL)
        {
            biu_int_error(ctx);
            return NULL;
        }
        if (bitShift == 0)
            mpn_copyi(buf, ia->limbs + limbShift, (mp_size_t)outLen);
        else
            mpn_rshift(buf, ia->limbs + limbShift, (mp_size_t)outLen, bitShift);
        biu_ptr r = biu_int_new(ctx, 1, buf, outLen);
        free(buf);
        return r;
    }

    // 负值算术右移：-ceil(|a| / 2^n) = -(((|a|-1) >> n) + 1)
    mp_limb_t *tmp = biu_int_alloc_limbs(m);
    if (tmp == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    const mp_limb_t borrow = mpn_sub_1(tmp, ia->limbs, (mp_size_t)m, 1);
    (void)borrow; // |a| >= 1，不会借位
    size_t mt = m;
    while (mt > 0 && tmp[mt - 1] == 0)
        --mt;
    if (mt == 0 || sh >= (uint64_t)mt * GMP_LIMB_BITS)
    {
        // (|a|-1) >> n == 0 → 幅值 1
        free(tmp);
        const mp_limb_t one = 1;
        return biu_int_new(ctx, -1, &one, 1);
    }
    const size_t lsh = (size_t)(sh / GMP_LIMB_BITS);
    const unsigned bsh = (unsigned)(sh % GMP_LIMB_BITS);
    const size_t slen = mt - lsh;
    mp_limb_t *buf = biu_int_alloc_limbs(slen + 1);
    if (buf == NULL)
    {
        free(tmp);
        biu_int_error(ctx);
        return NULL;
    }
    mpn_zero(buf, (mp_size_t)(slen + 1));
    if (bsh == 0)
        mpn_copyi(buf, tmp + lsh, (mp_size_t)slen);
    else
        mpn_rshift(buf, tmp + lsh, (mp_size_t)slen, bsh);
    free(tmp);
    size_t len = slen;
    while (len > 0 && buf[len - 1] == 0)
        --len;
    if (len == 0)
    {
        buf[0] = 1;
        len = 1;
    }
    else
    {
        const mp_limb_t carry = mpn_add_1(buf, buf, (mp_size_t)len, 1);
        if (carry != 0)
            buf[len++] = carry;
    }
    biu_ptr r = biu_int_new(ctx, -1, buf, len);
    free(buf);
    return r;
}

// ---- 数值原语：Hash 协议（非负 32 位 Int）----

bool biu_int_hash32(runtime_ctx *ctx, biu_ptr a, uint32_t *out)
{
    if (ctx == NULL)
        return false; // 无法置错
    if (out == NULL)
    {
        biu_int_error(ctx);
        return false;
    }
    const biu_int_impl *ia = biu_int_impl_of(ctx, a);
    if (ia == NULL)
        return false;
    const size_t m = biu_int_mag_size(ia);
    const size_t limbBytes = sizeof(mp_limb_t);
    if (m > (SIZE_MAX - 1) / limbBytes)
    {
        biu_int_error(ctx); // 编码长度溢出
        return false;
    }
    const size_t len = 1 + m * limbBytes;
    if (len > (size_t)INT_MAX)
    {
        biu_int_error(ctx); // murmur 长度参数为 int
        return false;
    }
    unsigned char *buf = (unsigned char *)malloc(len);
    if (buf == NULL)
    {
        biu_int_error(ctx);
        return false;
    }
    // 规范编码：符号码（0 零 / 1 正 / 2 负）+ 小端 limb 字节（不依赖宿主字节序）
    buf[0] = (unsigned char)(ia->size == 0 ? 0 : (ia->size > 0 ? 1 : 2));
    for (size_t i = 0; i < m; ++i)
    {
        const mp_limb_t v = ia->limbs[i];
        for (size_t b = 0; b < limbBytes; ++b)
            buf[1 + i * limbBytes + b] = (unsigned char)((v >> (8 * b)) & 0xFF);
    }
    uint32_t h = 0;
    MurmurHash3_x86_32(buf, (int)len, 0, &h);
    free(buf);
    *out = h;
    return true;
}

// ---- biu_new 成员预填充：$impl 零值 ----

// 预填充函数（BIU_FN）：args = (实例, 实例化用成员索引表)；按名定位 $impl 并写入
// 零值载荷。失败置 ctx->error（biu_run_prefill 不检查返回值，调用方经 error 感知）。
static biu_ptr biu_int_prefill(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL || ctx->state == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        biu_int_error(ctx);
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    if (a->size < 2)
    {
        biu_int_error(ctx);
        return NULL;
    }
    biu_object *inst = (biu_object *)a->value[0];
    biu_ptr indexPtr = a->value[1];
    if (inst == NULL || inst->head.type != GC_TYPE_OBJECT ||
        indexPtr == NULL || ((biu_object *)indexPtr)->head.type != GC_TYPE_TUPLE)
    {
        biu_int_error(ctx);
        return NULL;
    }
    biu_tuple *index = (biu_tuple *)indexPtr;
    size_t slot = (size_t)-1;
    for (size_t j = 0; j + 1 < index->size; j += BIU_MEMBER_INDEX_STRIDE)
    {
        if (biu_int_bytes_eq_cstr(index->value[j], "$impl"))
        {
            slot = j / BIU_MEMBER_INDEX_STRIDE;
            break;
        }
    }
    if (slot == (size_t)-1 || slot >= inst->size)
    {
        biu_int_error(ctx); // 成员索引表里没有 $impl（或槽位越界）
        return NULL;
    }
    biu_bytes *payload = createGCBytes(ctx->state, true, sizeof(biu_int_impl));
    if (payload == NULL)
    {
        biu_int_error(ctx);
        return NULL;
    }
    ((biu_int_impl *)payload->value)->size = 0; // 零值：无 limb
    object_set_field(inst, slot, (biu_ptr)payload, FIELD_TAG_COMMON);
    unpinGCItem(payload);
    return NULL;
}

void biu_int_install_prefill(GCState *state, biu_object *intClass, biu_object *funcMetatype)
{
    if (state == NULL || intClass == NULL || intClass->head.type != GC_TYPE_OBJECT)
        return;
    // 函数描述对象（type_sys.md §2）：type → builtin.Func，extendType = FUNC，
    // body[0] 名称、body[3] 原生函数指针；spec_desc / arg_desc 留空（预填充直调，
    // 不经 biu_call 的参数装配）。
    // body[4]（返回约束）保持 NULL：按 docs/runtime/call.md §4，可调用描述对象的
    // body[4] == NULL 表示「严格 builtin.None」，而 biu_int_prefill 成功路径**恒返回
    // NULL**（零值预填充，见上），故 NULL 正是与本实现一致的约束，无需另赋值。
    biu_object *desc = createGCObject(state, false, (biu_ptr)funcMetatype, NULL, 6);
    if (desc == NULL)
        return;
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD,
                     (biu_ptr)biu_int_mk_bytes(state, "builtin.Int.__prefill"), FIELD_TAG_COMMON);
    biu_native *native = createGCNative(state, false, (uintptr_t)biu_int_prefill);
    if (native == NULL)
        return;
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)native, FIELD_TAG_COMMON);
    // 函数对象（layout.md §5.1）：type → 上述描述对象，容量 1；self 槽留空
    biu_object *fn = createGCObject(state, false, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    if (fn == NULL)
        return;
    object_set_field(intClass, BIU_CLASS_AST_FIELD, (biu_ptr)fn, FIELD_TAG_COMMON);
}

// ---- 运算符实现（BIU_FN）与 __op_table 装配 ----

// 实参元组校验：槽数必须等于 arity；槽值经 biu_slot_ptr 归一（tag / 全 F 哨兵）。
static bool biu_int_op_args(runtime_ctx *ctx, biu_ptr args, size_t arity, biu_ptr *out)
{
    if (ctx == NULL)
        return false;
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        biu_int_error(ctx);
        return false;
    }
    biu_tuple *a = (biu_tuple *)args;
    if (a->size != arity)
    {
        biu_int_error(ctx);
        return false;
    }
    for (size_t i = 0; i < arity; ++i)
        out[i] = biu_slot_ptr(a->value[i]);
    return true;
}

#define BIU_INT_UNARY_OP_FN(fname, prim)                         \
    static biu_ptr fname(runtime_ctx *ctx, biu_ptr callee, biu_ptr args) \
    {                                                            \
        (void)callee;                                            \
        biu_ptr op[1];                                           \
        if (!biu_int_op_args(ctx, args, 1, op))                  \
            return NULL;                                         \
        return prim(ctx, op[0]);                                 \
    }

#define BIU_INT_BINARY_OP_FN(fname, prim)                         \
    static biu_ptr fname(runtime_ctx *ctx, biu_ptr callee, biu_ptr args) \
    {                                                             \
        (void)callee;                                             \
        biu_ptr op[2];                                            \
        if (!biu_int_op_args(ctx, args, 2, op))                   \
            return NULL;                                          \
        return prim(ctx, op[0], op[1]);                           \
    }

BIU_INT_UNARY_OP_FN(biu_int_op_neg, biu_int_neg)
BIU_INT_UNARY_OP_FN(biu_int_op_bit_not, biu_int_bit_not)
BIU_INT_BINARY_OP_FN(biu_int_op_add, biu_int_add)
BIU_INT_BINARY_OP_FN(biu_int_op_sub, biu_int_sub)
BIU_INT_BINARY_OP_FN(biu_int_op_mul, biu_int_mul)
BIU_INT_BINARY_OP_FN(biu_int_op_div, biu_int_div)
BIU_INT_BINARY_OP_FN(biu_int_op_mod, biu_int_mod)
BIU_INT_BINARY_OP_FN(biu_int_op_bit_and, biu_int_bit_and)
BIU_INT_BINARY_OP_FN(biu_int_op_bit_or, biu_int_bit_or)
BIU_INT_BINARY_OP_FN(biu_int_op_bit_xor, biu_int_bit_xor)
BIU_INT_BINARY_OP_FN(biu_int_op_shl, biu_int_shl)
BIU_INT_BINARY_OP_FN(biu_int_op_shr, biu_int_shr)
BIU_INT_BINARY_OP_FN(biu_int_op_compare, biu_int_compare)

// Hash：32 位哈希 → [0, 2^32) 的非负 Int（协议见 docs/runtime/bigint.md §4.5）
static biu_ptr biu_int_op_hash(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr op[1];
    if (!biu_int_op_args(ctx, args, 1, op))
        return NULL;
    uint32_t h = 0;
    if (!biu_int_hash32(ctx, op[0], &h))
        return NULL;
    return biu_int_from_u64(ctx, (uint64_t)h);
}

typedef struct biu_int_op_entry
{
    biu_op_index index; // __op_table 槽位（op_enum.h）
    const char *shortName;
    int arity;
    BIU_FN fn;
} biu_int_op_entry;

// Index / LogicNot 不重载，其余 14 项全部登记。
static const biu_int_op_entry biu_int_op_entries[] = {
    {BIU_OP_IDX_NEG, "Neg", 1, biu_int_op_neg},
    {BIU_OP_IDX_BIT_NOT, "BitNot", 1, biu_int_op_bit_not},
    {BIU_OP_IDX_MUL, "Mul", 2, biu_int_op_mul},
    {BIU_OP_IDX_DIV, "Div", 2, biu_int_op_div},
    {BIU_OP_IDX_MOD, "Mod", 2, biu_int_op_mod},
    {BIU_OP_IDX_ADD, "Add", 2, biu_int_op_add},
    {BIU_OP_IDX_SUB, "Sub", 2, biu_int_op_sub},
    {BIU_OP_IDX_SHIFT_LEFT, "ShiftLeft", 2, biu_int_op_shl},
    {BIU_OP_IDX_SHIFT_RIGHT, "ShiftRight", 2, biu_int_op_shr},
    {BIU_OP_IDX_BIT_AND, "BitAnd", 2, biu_int_op_bit_and},
    {BIU_OP_IDX_BIT_XOR, "BitXor", 2, biu_int_op_bit_xor},
    {BIU_OP_IDX_BIT_OR, "BitOr", 2, biu_int_op_bit_or},
    {BIU_OP_IDX_COMPARE, "Compare", 2, biu_int_op_compare},
    {BIU_OP_IDX_HASH, "Hash", 1, biu_int_op_hash},
};
_Static_assert(sizeof(biu_int_op_entries) / sizeof(biu_int_op_entries[0]) == BIU_OP_COUNT - 3,
               "builtin.Int 必须重载 14 个运算符（Index / LogicNot / Convert 除外）");

// 新建 biu_bytes（pin=true；调用方挂接后 unpin）。
static biu_bytes *biu_int_mk_bytes_pinned(GCState *state, const char *text)
{
    const size_t len = strlen(text);
    biu_bytes *b = createGCBytes(state, true, len);
    if (b != NULL && len != 0)
        memcpy(b->value, text, len);
    return b;
}

// 构造一个运算符实现函数对象：
//   描述对象 6 槽（name = builtin.Int.<名>、body[3] = native、body[4] = Self、
//   body[5] = arity 个 (param, Self, NULL)）；函数对象 2 槽，body[1] = intClass。
// 返回 pin=true 的函数对象（调用方挂接到表后 unpin）；失败出口不遗留 pin。
static biu_object *biu_int_mk_op_fn(GCState *state, biu_object *intClass, biu_object *funcMetatype,
                                    biu_object *selfVar, const biu_int_op_entry *entry)
{
    char fullName[64];
    const int written = snprintf(fullName, sizeof(fullName), "builtin.Int.%s", entry->shortName);
    if (written < 0 || (size_t)written >= sizeof(fullName))
        return NULL;
    biu_object *desc = createGCObject(state, true, (biu_ptr)funcMetatype, NULL, 6);
    if (desc == NULL)
        return NULL;
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    biu_bytes *name = biu_int_mk_bytes_pinned(state, fullName);
    if (name == NULL)
    {
        unpinGCItem(desc);
        return NULL;
    }
    object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)name, FIELD_TAG_COMMON);
    unpinGCItem(name);
    biu_native *native = createGCNative(state, true, (uintptr_t)entry->fn);
    if (native == NULL)
    {
        unpinGCItem(desc);
        return NULL;
    }
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)native, FIELD_TAG_COMMON);
    unpinGCItem(native);
    biu_tuple *params = createGCTuple(state, true,
                                      (size_t)entry->arity * BIU_PARAM_STRIDE);
    if (params == NULL)
    {
        unpinGCItem(desc);
        return NULL;
    }
    for (int i = 0; i < entry->arity; ++i)
    {
        const char *pname = (entry->arity == 1) ? "value" : (i == 0 ? "left" : "right");
        biu_bytes *nb = biu_int_mk_bytes_pinned(state, pname);
        if (nb == NULL)
        {
            unpinGCItem(params);
            unpinGCItem(desc);
            return NULL;
        }
        params->value[(size_t)i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)nb;
        params->value[(size_t)i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = (biu_ptr)selfVar;
        params->value[(size_t)i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = NULL;
        unpinGCItem(nb); // 经 params 保活
    }
    object_set_field(desc, BIU_FUNC_RET_FIELD, (biu_ptr)selfVar, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)params, FIELD_TAG_COMMON);
    unpinGCItem(params);
    biu_object *fn = createGCObject(state, true, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    if (fn == NULL)
    {
        unpinGCItem(desc);
        return NULL;
    }
    // Self 上下文槽 = builtin.Int：biu_call 步骤 3.1 据此把参数 / 返回约束的 Self
    // 解析为 builtin.Int，从而在调用协议层校验操作数与结果（docs/type_sys.md §5.2.2）。
    object_set_field(fn, BIU_FUNC_OBJ_SELF_TYPE_FIELD, (biu_ptr)intClass, FIELD_TAG_COMMON);
    unpinGCItem(desc); // desc 经 fn->type 保活
    return fn;
}

void biu_int_install_ops(GCState *state, biu_object *intClass, biu_object *funcMetatype,
                         biu_object *typeVarMetatype)
{
    if (state == NULL || intClass == NULL || intClass->head.type != GC_TYPE_OBJECT ||
        funcMetatype == NULL || typeVarMetatype == NULL)
        return;
    if (intClass->size > BIU_CLASS_OP_TABLE_FIELD &&
        biu_slot_ptr(intClass->body[BIU_CLASS_OP_TABLE_FIELD]) != NULL)
        return; // 已装配（幂等防护；不覆盖既有表）

    // 共享的无名 type_var = Self（name 槽零值 → NULL，即「当前类型」）
    biu_object *selfVar = createGCObject(state, true, (biu_ptr)typeVarMetatype, NULL, 1);
    if (selfVar == NULL)
        return;
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
    biu_tuple *table = createGCTuple(state, true, BIU_OP_COUNT);
    if (table == NULL)
    {
        unpinGCItem(selfVar);
        return;
    }
    for (int i = 0; i < BIU_OP_COUNT; ++i)
        table->value[i] = NULL;

    biu_object *fns[BIU_OP_COUNT] = {NULL};
    const size_t count = sizeof(biu_int_op_entries) / sizeof(biu_int_op_entries[0]);
    bool ok = true;
    for (size_t i = 0; i < count; ++i)
    {
        biu_object *fn = biu_int_mk_op_fn(state, intClass, funcMetatype, selfVar,
                                          &biu_int_op_entries[i]);
        if (fn == NULL)
        {
            ok = false;
            break;
        }
        fns[biu_int_op_entries[i].index] = fn;
    }
    if (ok)
    {
        for (size_t i = 0; i < count; ++i)
        {
            const biu_op_index index = biu_int_op_entries[i].index;
            biu_tuple *list = createGCTuple(state, true, BIU_OP_IMPL_STRIDE);
            if (list == NULL)
            {
                ok = false;
                break;
            }
            list->value[BIU_OP_IMPL_LEFT_OFF] = (biu_ptr)selfVar;
            list->value[BIU_OP_IMPL_RIGHT_OFF] =
                (biu_int_op_entries[i].arity == 2) ? (biu_ptr)selfVar : NULL;
            list->value[BIU_OP_IMPL_FUNC_OFF] = (biu_ptr)fns[index];
            table->value[index] = (biu_ptr)list;
            unpinGCItem(list);          // 经 table 保活
            unpinGCItem(fns[index]);    // 经 list 保活
            fns[index] = NULL;
        }
    }
    if (ok)
    {
        // 一次性挂接：此前失败不会留下半成品表
        object_set_field(intClass, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
        unpinGCItem(table);
        unpinGCItem(selfVar); // 经表项 / 参数约束可达
        return;
    }
    for (int i = 0; i < BIU_OP_COUNT; ++i)
    {
        if (fns[i] != NULL)
            unpinGCItem(fns[i]);
    }
    unpinGCItem(table);
    unpinGCItem(selfVar);
}
