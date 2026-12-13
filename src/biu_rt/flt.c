// builtin.Float —— 64 位 IEEE 754 binary64、算术 / 比较 / 显式转换
// （docs/runtime/float.md）。

#include "flt.h"

#include "bigint.h"
#include "builtin_var_enum.h"
#include "type_sys.h"

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// 错误哨兵：仅作非 NULL 标志（非 GC 对象）。
static gc_head float_error_sentinel = {0};

static void float_error(runtime_ctx *ctx)
{
    if (ctx != NULL)
        ctx->error = (biu_ptr)&float_error_sentinel;
}

// ---- 小工具 ----

static biu_bytes *mk_bytes(GCState *state, const char *text)
{
    const size_t len = strlen(text);
    biu_bytes *b = createGCBytes(state, false, len);
    if (b == NULL)
        return NULL;
    memcpy(b->value, text, len);
    return b;
}

static biu_object *mk_class_obj(GCState *state, biu_object *classType, const char *name,
                               uint32_t capacity)
{
    biu_object *cls = createGCObject(state, true, (biu_ptr)classType, NULL, capacity);
    if (cls == NULL)
        return NULL;
    cls->extendType = BIU_CLASS_EXTEND_TYPE;
    object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mk_bytes(state, name), FIELD_TAG_COMMON);
    return cls;
}

static biu_tuple *mk_member_index(GCState *state, const char *const *names,
                                  const biu_ptr *constraints, size_t count)
{
    biu_tuple *t = createGCTuple(state, true, count * BIU_MEMBER_INDEX_STRIDE);
    if (t == NULL)
        return NULL;
    for (size_t i = 0; i < count; ++i)
    {
        t->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
            (biu_ptr)mk_bytes(state, names[i]);
        t->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] =
            constraints == NULL ? NULL : constraints[i];
    }
    return t;
}

// 函数描述对象 + 函数对象。pin=true 时返回 pinned 函数对象，调用方挂接后负责 unpin。
static biu_object *mk_func(GCState *state, biu_object *funcType, biu_object *selfType,
                           const char *name, BIU_FN native, biu_ptr ret,
                           const char *const *paramNames, const biu_ptr *paramTypes,
                           size_t paramCount, bool pin)
{
    biu_object *desc = createGCObject(state, pin, (biu_ptr)funcType, NULL, 6);
    if (desc == NULL)
        return NULL;
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)mk_bytes(state, name), FIELD_TAG_COMMON);
    biu_native *fn = createGCNative(state, pin, (uintptr_t)native);
    if (fn == NULL)
        return NULL;
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)fn, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, ret, FIELD_TAG_COMMON);
    if (pin)
        unpinGCItem(fn); // 经 desc 保活
    if (paramCount != 0)
    {
        biu_tuple *params = createGCTuple(state, pin, paramCount * BIU_PARAM_STRIDE);
        if (params == NULL)
            return NULL;
        for (size_t i = 0; i < paramCount; ++i)
        {
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] =
                (biu_ptr)mk_bytes(state, paramNames[i]);
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = paramTypes[i];
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = NULL;
        }
        object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)params, FIELD_TAG_COMMON);
        if (pin)
            unpinGCItem(params);
    }
    biu_object *obj = createGCObject(state, pin, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    if (obj == NULL)
        return NULL;
    if (selfType != NULL)
        object_set_field(obj, BIU_FUNC_OBJ_SELF_TYPE_FIELD, selfType, FIELD_TAG_COMMON);
    if (pin)
        unpinGCItem(desc); // 经 obj->type 保活
    return obj;
}

static biu_tuple *mk_op_list(GCState *state, biu_ptr left, biu_ptr right, biu_ptr fn, bool pin)
{
    biu_tuple *t = createGCTuple(state, pin, BIU_OP_IMPL_STRIDE);
    if (t == NULL)
        return NULL;
    t->value[BIU_OP_IMPL_LEFT_OFF] = left;
    t->value[BIU_OP_IMPL_RIGHT_OFF] = right;
    t->value[BIU_OP_IMPL_FUNC_OFF] = fn;
    return t;
}

// ---- 类型 / 载荷 ----

biu_ptr biu_float_class(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr cls = biu_builtin_var_at(ctx, BIU_BUILTIN_FLOAT);
    if (cls == NULL || ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return cls;
}

bool biu_float_is(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL || obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *o = (biu_object *)obj;
    if (o->extendType != 0)
        return false;
    biu_ptr cls = biu_float_class(ctx);
    if (cls == NULL)
        return false;
    return biu_class_of(o->type) == (biu_object *)cls;
}

const biu_bytes *biu_float_impl_of(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL)
        return NULL;
    if (!biu_float_is(ctx, obj))
    {
        float_error(ctx);
        return NULL;
    }
    biu_ptr payload = biu_slot_ptr(((biu_object *)obj)->body[BIU_FLOAT_IMPL_SLOT]);
    if (payload == NULL || ((biu_object *)payload)->head.type != GC_TYPE_BYTES ||
        ((biu_bytes *)payload)->size != sizeof(double))
    {
        float_error(ctx);
        return NULL;
    }
    return (const biu_bytes *)payload;
}

bool biu_float_to_double(runtime_ctx *ctx, biu_ptr obj, double *out)
{
    if (ctx == NULL || out == NULL)
        return false;
    const biu_bytes *impl = biu_float_impl_of(ctx, obj);
    if (impl == NULL)
        return false;
    memcpy(out, impl->value, sizeof(double));
    return true;
}

biu_ptr biu_float_from_double(runtime_ctx *ctx, double value)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    biu_ptr cls = biu_float_class(ctx);
    if (cls == NULL)
    {
        float_error(ctx);
        return NULL;
    }
    biu_object *inst = createGCObject(ctx->state, true, cls, NULL,
                                      BIU_FLOAT_INSTANCE_MEMBER_COUNT);
    if (inst == NULL)
    {
        float_error(ctx);
        return NULL;
    }
    biu_bytes *payload = createGCBytes(ctx->state, true, sizeof(double));
    if (payload == NULL)
    {
        unpinGCItem(inst);
        float_error(ctx);
        return NULL;
    }
    memcpy(payload->value, &value, sizeof(double));
    object_set_field(inst, BIU_FLOAT_IMPL_SLOT, (biu_ptr)payload, FIELD_TAG_COMMON);
    unpinGCItem(payload);
    unpinGCItem(inst);
    return (biu_ptr)inst;
}

// ---- 预填充 ----

static biu_ptr float_prefill(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size < 3)
    {
        float_error(ctx);
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    biu_ptr inst = biu_slot_ptr(a->value[0]);
    biu_ptr cls = biu_slot_ptr(a->value[2]);
    if (inst == NULL || cls == NULL || ((biu_object *)inst)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)inst)->extendType != 0 ||
        ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
    {
        float_error(ctx);
        return NULL;
    }
    biu_bytes *payload = createGCBytes(ctx->state, true, sizeof(double));
    if (payload == NULL)
    {
        float_error(ctx);
        return NULL;
    }
    const double zero = 0.0;
    memcpy(payload->value, &zero, sizeof(double));
    object_set_field((biu_object *)inst, BIU_FLOAT_IMPL_SLOT, (biu_ptr)payload, FIELD_TAG_COMMON);
    unpinGCItem(payload);
    return NULL; // 成功路径恒 None
}

static biu_ptr float_prefill_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    return float_prefill(ctx, callee, args);
}

// ---- 算术 ----

static biu_ptr float_unary(runtime_ctx *ctx, biu_ptr value, double (*fn)(double))
{
    double v = 0.0;
    if (!biu_float_to_double(ctx, value, &v))
        return NULL;
    return biu_float_from_double(ctx, fn(v));
}

static biu_ptr float_binary(runtime_ctx *ctx, biu_ptr left, biu_ptr right,
                            double (*fn)(double, double))
{
    double a = 0.0;
    double b = 0.0;
    if (!biu_float_to_double(ctx, left, &a) || !biu_float_to_double(ctx, right, &b))
        return NULL;
    return biu_float_from_double(ctx, fn(a, b));
}

static double float_neg_value(double v) { return -v; }
static double float_add_value(double a, double b) { return a + b; }
static double float_sub_value(double a, double b) { return a - b; }
static double float_mul_value(double a, double b) { return a * b; }
static double float_div_value(double a, double b) { return a / b; }

biu_ptr biu_float_neg(runtime_ctx *ctx, biu_ptr value)
{
    return float_unary(ctx, value, float_neg_value);
}

biu_ptr biu_float_add(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    return float_binary(ctx, left, right, float_add_value);
}

biu_ptr biu_float_sub(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    return float_binary(ctx, left, right, float_sub_value);
}

biu_ptr biu_float_mul(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    return float_binary(ctx, left, right, float_mul_value);
}

biu_ptr biu_float_div(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    return float_binary(ctx, left, right, float_div_value);
}

biu_ptr biu_float_compare(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    double a = 0.0;
    double b = 0.0;
    if (!biu_float_to_double(ctx, left, &a) || !biu_float_to_double(ctx, right, &b))
        return NULL;
    if (isnan(a) || isnan(b))
    {
        float_error(ctx); // Compare 只能表达三值，NaN 必须报错
        return NULL;
    }
    const int cmp = (a < b) ? -1 : (a > b) ? 1 : 0;
    return biu_int_from_i64(ctx, cmp);
}

// ---- Int ↔ Float 转换 ----

// Int→Float：取绝对值后按二进制位做 **round-to-nearest, ties-to-even**。
// 不使用 mpf_get_d 的默认舍入（其 tie 行为不保证偶数优先）；shift 后显式比较余数。
static bool float_from_int_value(runtime_ctx *ctx, biu_ptr value, double *out)
{
    const biu_int_impl *impl = biu_int_impl_of(ctx, value);
    if (impl == NULL)
        return false;
    const size_t n = impl->size < 0 ? (size_t)(-(int64_t)impl->size) : (size_t)impl->size;
    mpz_t z;
    mpz_init(z);
    if (n != 0)
        mpz_import(z, n, -1, sizeof(mp_limb_t), 0, 0, impl->limbs);
    if (mpz_sgn(z) == 0)
    {
        mpz_clear(z);
        *out = 0.0;
        return true;
    }

    const size_t bits = (size_t)mpz_sizeinbase(z, 2);
    if (bits > 1024)
    {
        mpz_clear(z);
        float_error(ctx); // 超出 binary64 有限范围
        return false;
    }

    size_t shift = bits > 53 ? bits - 53 : 0;
    mpz_t q;
    mpz_init(q);
    if (shift == 0)
    {
        mpz_set(q, z);
    }
    else
    {
        mpz_t r;
        mpz_t half;
        mpz_init(r);
        mpz_init(half);
        mpz_tdiv_q_2exp(q, z, shift);
        mpz_tdiv_r_2exp(r, z, shift);
        mpz_mul_2exp(r, r, 1); // 2 * remainder
        mpz_set_ui(half, 1);
        mpz_mul_2exp(half, half, shift); // 2^shift
        const int cmp = mpz_cmp(r, half);
        if (cmp > 0 || (cmp == 0 && mpz_odd_p(q)))
            mpz_add_ui(q, q, 1);
        // 进位可能把 53 位尾数变成 2^53：归一化为 2^52 并增大指数。
        if (mpz_sizeinbase(q, 2) > 53)
        {
            mpz_tdiv_q_2exp(q, q, 1);
            ++shift;
        }
        mpz_clear(half);
        mpz_clear(r);
    }
    double d = mpz_get_d(q);
    mpz_clear(q);
    mpz_clear(z);
    d = ldexp(d, (int)shift);
    if (!isfinite(d))
    {
        float_error(ctx); // 舍入到 2^1024 等溢出
        return false;
    }
    if (impl->size < 0)
        d = -d;
    *out = d;
    return true;
}

biu_ptr biu_float_from_int(runtime_ctx *ctx, biu_ptr value)
{
    double d = 0.0;
    if (ctx == NULL || !float_from_int_value(ctx, value, &d))
        return NULL;
    return biu_float_from_double(ctx, d);
}

biu_ptr biu_float_to_int(runtime_ctx *ctx, biu_ptr value)
{
    double d = 0.0;
    if (!biu_float_to_double(ctx, value, &d))
        return NULL;
    if (!isfinite(d))
    {
        float_error(ctx); // NaN / ±Inf 无整数表示
        return NULL;
    }
    mpz_t z;
    mpz_init(z);
    mpz_set_d(z, d); // 向零截断
    const int sign = mpz_sgn(z);
    if (sign == 0)
    {
        mpz_clear(z);
        return biu_int_from_u64(ctx, 0);
    }
    const size_t bits = (size_t)mpz_sizeinbase(z, 2);
    const size_t n = (bits + GMP_NUMB_BITS - 1) / GMP_NUMB_BITS;
    mp_limb_t *limbs = (mp_limb_t *)calloc(n, sizeof(mp_limb_t));
    if (limbs == NULL)
    {
        mpz_clear(z);
        float_error(ctx);
        return NULL;
    }
    size_t written = 0;
    mpz_export(limbs, &written, -1, sizeof(mp_limb_t), 0, 0, z);
    biu_ptr result = biu_int_new(ctx, sign, limbs, written);
    free(limbs);
    mpz_clear(z);
    return result;
}

// ---- native 包装 ----

static bool float_args(runtime_ctx *ctx, biu_ptr args, size_t arity, biu_ptr *out)
{
    if (ctx == NULL)
        return false;
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
    {
        float_error(ctx);
        return false;
    }
    biu_tuple *a = (biu_tuple *)args;
    if (a->size != arity)
    {
        float_error(ctx);
        return false;
    }
    for (size_t i = 0; i < arity; ++i)
        out[i] = biu_slot_ptr(a->value[i]);
    return true;
}

static biu_ptr float_neg_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[1];
    if (!float_args(ctx, args, 1, v))
        return NULL;
    return biu_float_neg(ctx, v[0]);
}

static biu_ptr float_add_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!float_args(ctx, args, 2, v))
        return NULL;
    return biu_float_add(ctx, v[0], v[1]);
}

static biu_ptr float_sub_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!float_args(ctx, args, 2, v))
        return NULL;
    return biu_float_sub(ctx, v[0], v[1]);
}

static biu_ptr float_mul_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!float_args(ctx, args, 2, v))
        return NULL;
    return biu_float_mul(ctx, v[0], v[1]);
}

static biu_ptr float_div_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!float_args(ctx, args, 2, v))
        return NULL;
    return biu_float_div(ctx, v[0], v[1]);
}

static biu_ptr float_compare_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!float_args(ctx, args, 2, v))
        return NULL;
    return biu_float_compare(ctx, v[0], v[1]);
}

static biu_ptr float_to_int_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[1];
    if (!float_args(ctx, args, 1, v))
        return NULL;
    return biu_float_to_int(ctx, v[0]);
}

static biu_ptr int_to_float_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[1];
    if (!float_args(ctx, args, 1, v))
        return NULL;
    return biu_float_from_int(ctx, v[0]);
}

// ---- class 构造 ----

biu_object *biu_float_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                   biu_object *intClass, biu_object *anyType,
                                   biu_object *typeVarType)
{
    if (state == NULL || classType == NULL || funcType == NULL || intClass == NULL ||
        anyType == NULL || typeVarType == NULL)
        return NULL;

    biu_object *floatClass = mk_class_obj(state, classType, "builtin.Float",
                                          BIU_CLASS_MEMBERS_BASE);
    if (floatClass == NULL)
        return NULL;
    floatClass->type = (biu_ptr)classType;

    static const char *const implNames[] = {"$impl"};
    const biu_ptr implTypes[] = {(biu_ptr)anyType};
    biu_tuple *memberIndex = mk_member_index(state, implNames, implTypes, 1);
    object_set_field(floatClass, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)memberIndex,
                     FIELD_TAG_COMMON);
    if (memberIndex != NULL)
        unpinGCItem(memberIndex);

    biu_object *prefill = mk_func(state, funcType, NULL, "builtin.Float.__prefill",
                                  float_prefill_native, NULL, NULL, NULL, 0, true);
    object_set_field(floatClass, BIU_CLASS_AST_FIELD, (biu_ptr)prefill, FIELD_TAG_COMMON);
    if (prefill != NULL)
        unpinGCItem(prefill);
    if (prefill == NULL)
        return floatClass;

    biu_object *selfVar = createGCObject(state, true, (biu_ptr)typeVarType, NULL, 1);
    if (selfVar == NULL)
        return floatClass;
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;

    static const char *const oneName[] = {"value"};
    static const char *const twoNames[] = {"left", "right"};
    const biu_ptr oneType[] = {(biu_ptr)selfVar};
    const biu_ptr twoType[] = {(biu_ptr)selfVar, (biu_ptr)selfVar};

    biu_object *fnNeg = mk_func(state, funcType, floatClass, "builtin.Float.neg",
                                float_neg_native, (biu_ptr)selfVar, oneName, oneType, 1, true);
    biu_object *fnAdd = mk_func(state, funcType, floatClass, "builtin.Float.add",
                                float_add_native, (biu_ptr)selfVar, twoNames, twoType, 2, true);
    biu_object *fnSub = mk_func(state, funcType, floatClass, "builtin.Float.sub",
                                float_sub_native, (biu_ptr)selfVar, twoNames, twoType, 2, true);
    biu_object *fnMul = mk_func(state, funcType, floatClass, "builtin.Float.mul",
                                float_mul_native, (biu_ptr)selfVar, twoNames, twoType, 2, true);
    biu_object *fnDiv = mk_func(state, funcType, floatClass, "builtin.Float.div",
                                float_div_native, (biu_ptr)selfVar, twoNames, twoType, 2, true);
    biu_object *fnCompare = mk_func(state, funcType, floatClass, "builtin.Float.compare",
                                    float_compare_native, (biu_ptr)intClass, twoNames, twoType, 2, true);
    biu_object *fnConvert = mk_func(state, funcType, floatClass, "builtin.Float.convert",
                                    float_to_int_native, (biu_ptr)intClass, oneName, oneType, 1, true);
    biu_tuple *table = createGCTuple(state, true, BIU_OP_COUNT);
    if (table == NULL || fnNeg == NULL || fnAdd == NULL || fnSub == NULL || fnMul == NULL ||
        fnDiv == NULL || fnCompare == NULL || fnConvert == NULL)
        return floatClass;
    for (int i = 0; i < BIU_OP_COUNT; ++i)
        table->value[i] = NULL;
    biu_tuple *lists[7];
    lists[0] = mk_op_list(state, (biu_ptr)selfVar, NULL, (biu_ptr)fnNeg, true);
    lists[1] = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnAdd, true);
    lists[2] = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnSub, true);
    lists[3] = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnMul, true);
    lists[4] = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnDiv, true);
    lists[5] = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnCompare, true);
    lists[6] = mk_op_list(state, (biu_ptr)intClass, NULL, (biu_ptr)fnConvert, true);
    table->value[BIU_OP_IDX_NEG] = (biu_ptr)lists[0];
    table->value[BIU_OP_IDX_ADD] = (biu_ptr)lists[1];
    table->value[BIU_OP_IDX_SUB] = (biu_ptr)lists[2];
    table->value[BIU_OP_IDX_MUL] = (biu_ptr)lists[3];
    table->value[BIU_OP_IDX_DIV] = (biu_ptr)lists[4];
    table->value[BIU_OP_IDX_COMPARE] = (biu_ptr)lists[5];
    table->value[BIU_OP_IDX_CONVERT] = (biu_ptr)lists[6];
    object_set_field(floatClass, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
    unpinGCItem(table);
    for (size_t i = 0; i < 7; ++i)
        if (lists[i] != NULL)
            unpinGCItem(lists[i]);
    biu_object *fns[7] = {fnNeg, fnAdd, fnSub, fnMul, fnDiv, fnCompare, fnConvert};
    for (size_t i = 0; i < 7; ++i)
        if (fns[i] != NULL)
            unpinGCItem(fns[i]);
    unpinGCItem(selfVar);
    return floatClass;
}

// ---- Int 表接入 ----

void biu_int_install_convert(GCState *state, biu_object *intClass, biu_object *floatClass,
                             biu_object *funcMetatype, biu_object *typeVarMetatype)
{
    if (state == NULL || intClass == NULL || floatClass == NULL || funcMetatype == NULL ||
        typeVarMetatype == NULL)
        return;

    biu_tuple *table = NULL;
    bool freshTable = false;
    biu_ptr tablePtr = intClass->size > BIU_CLASS_OP_TABLE_FIELD
                           ? biu_slot_ptr(intClass->body[BIU_CLASS_OP_TABLE_FIELD])
                           : NULL;
    if (tablePtr == NULL)
    {
        table = createGCTuple(state, true, BIU_OP_COUNT);
        if (table == NULL)
            return;
        for (int i = 0; i < BIU_OP_COUNT; ++i)
            table->value[i] = NULL;
        freshTable = true;
    }
    else
    {
        if (((biu_object *)tablePtr)->head.type != GC_TYPE_TUPLE ||
            ((biu_tuple *)tablePtr)->size != BIU_OP_COUNT)
            return;
        table = (biu_tuple *)tablePtr;
        if (table->value[BIU_OP_IDX_CONVERT] != NULL)
            return; // 幂等
    }

    biu_object *selfVar = createGCObject(state, true, (biu_ptr)typeVarMetatype, NULL, 1);
    if (selfVar == NULL)
    {
        if (freshTable)
            unpinGCItem(table);
        return;
    }
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;

    static const char *const oneName[] = {"value"};
    const biu_ptr oneType[] = {(biu_ptr)selfVar};
    biu_object *fn = mk_func(state, funcMetatype, intClass, "builtin.Int.convert",
                             int_to_float_native, (biu_ptr)floatClass, oneName, oneType, 1, true);
    if (fn == NULL)
    {
        unpinGCItem(selfVar);
        if (freshTable)
            unpinGCItem(table);
        return;
    }
    biu_tuple *list = mk_op_list(state, (biu_ptr)floatClass, NULL, (biu_ptr)fn, true);
    if (list == NULL)
    {
        unpinGCItem(fn);
        unpinGCItem(selfVar);
        if (freshTable)
            unpinGCItem(table);
        return;
    }
    table->value[BIU_OP_IDX_CONVERT] = (biu_ptr)list;
    if (freshTable)
    {
        object_set_field(intClass, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
        unpinGCItem(table);
    }
    unpinGCItem(list);
    unpinGCItem(fn);
    unpinGCItem(selfVar);
}
