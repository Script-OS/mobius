// builtin.Int —— 大整数载荷校验、构造与 biu_new 零值预填充（docs/runtime/bigint.md）。
//
// 本轮范围：类型对象识别 / $impl 载荷视图 / 构造（limb 数组、u64、i64）/ 预填充。
// **不含任何算术**（cmp / add / sub / mul / div / 移位 / 位运算 / 十进制转换）——
// 下一轮基于 libgmp 的 mpn 接口实现（本文件已接入 gmp，仅用 mpn_copyi / mpn_zero
// 做表示层复制与清零，不涉及算术）。
//
// 载荷格式、不变量、对齐前提与错误/GC 纪律见 bigint.h 头注释（契约主文档）。

#include "bigint.h"

#include "layout.h"
#include "runtime.h"
#include "type_sys.h"

#include <stdint.h>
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
