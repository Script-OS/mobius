// builtin.Str —— UTF-8 字符串 class、方法、Add/Compare/Hash 与只读迭代器
// （docs/runtime/string.md）。

#include "str.h"

#include "bigint.h"
#include "builtin_var_enum.h"
#include "utf8.h"
#include "murmur/MurmurHash3.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// 错误哨兵：仅作非 NULL 标志（非 GC 对象）。
static gc_head string_error_sentinel = {0};

static void str_error(runtime_ctx *ctx)
{
    if (ctx != NULL)
        ctx->error = (biu_ptr)&string_error_sentinel;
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
    biu_object *cls = createGCObject(state, false, (biu_ptr)classType, NULL, capacity);
    if (cls == NULL)
        return NULL;
    cls->extendType = BIU_CLASS_EXTEND_TYPE;
    object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mk_bytes(state, name), FIELD_TAG_COMMON);
    return cls;
}

static biu_tuple *mk_member_index(GCState *state, const char *const *names,
                                  const biu_ptr *constraints, size_t count)
{
    biu_tuple *t = createGCTuple(state, false, count * BIU_MEMBER_INDEX_STRIDE);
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

// 函数描述对象 + 函数对象（self 槽留空；selfType 非 NULL 时写入 Self 上下文）。
static biu_object *mk_func(GCState *state, biu_object *funcType, biu_object *selfType,
                           const char *name, BIU_FN native, biu_ptr ret,
                           const char *const *paramNames, const biu_ptr *paramTypes,
                           size_t paramCount)
{
    biu_object *desc = createGCObject(state, false, (biu_ptr)funcType, NULL, 6);
    if (desc == NULL)
        return NULL;
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)mk_bytes(state, name), FIELD_TAG_COMMON);
    biu_native *fn = createGCNative(state, false, (uintptr_t)native);
    if (fn == NULL)
        return NULL;
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)fn, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, ret, FIELD_TAG_COMMON);
    if (paramCount != 0)
    {
        biu_tuple *params = createGCTuple(state, false, paramCount * BIU_PARAM_STRIDE);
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
    }
    biu_object *obj = createGCObject(state, false, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    if (obj == NULL)
        return NULL;
    if (selfType != NULL)
        object_set_field(obj, BIU_FUNC_OBJ_SELF_TYPE_FIELD, selfType, FIELD_TAG_COMMON);
    return obj;
}

static biu_tuple *mk_op_list(GCState *state, biu_ptr left, biu_ptr right, biu_ptr fn)
{
    biu_tuple *t = createGCTuple(state, false, BIU_OP_IMPL_STRIDE);
    if (t == NULL)
        return NULL;
    t->value[BIU_OP_IMPL_LEFT_OFF] = left;
    t->value[BIU_OP_IMPL_RIGHT_OFF] = right;
    t->value[BIU_OP_IMPL_FUNC_OFF] = fn;
    return t;
}

// ---- 类型 / 载荷 ----

biu_ptr biu_str_class(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr cls = biu_builtin_var_at(ctx, BIU_BUILTIN_STR);
    if (cls == NULL || ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return cls;
}

bool biu_str_is(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL || obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *o = (biu_object *)obj;
    if (o->extendType != 0)
        return false;
    biu_ptr cls = biu_str_class(ctx);
    if (cls == NULL)
        return false;
    return biu_class_of(o->type) == (biu_object *)cls;
}

const biu_bytes *biu_str_impl_of(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL)
        return NULL;
    if (!biu_str_is(ctx, obj))
    {
        str_error(ctx); // 非 Str 实例
        return NULL;
    }
    biu_ptr payload = biu_slot_ptr(((biu_object *)obj)->body[BIU_STR_IMPL_SLOT]);
    if (payload == NULL || ((biu_object *)payload)->head.type != GC_TYPE_BYTES)
    {
        str_error(ctx); // $impl 缺失 / 非 bytes
        return NULL;
    }
    return (const biu_bytes *)payload;
}

// 严格 UTF-8 校验；失败置错。
static bool str_validate(runtime_ctx *ctx, const biu_bytes *impl)
{
    if (impl == NULL)
    {
        str_error(ctx);
        return false;
    }
    if (!biu_utf8_validate(impl->value, impl->size))
    {
        str_error(ctx); // 非法 UTF-8
        return false;
    }
    return true;
}

// 非负 Int → uint64（超出 64 位 / 负数 → 错误）。
static bool str_int_to_u64(runtime_ctx *ctx, biu_ptr p, uint64_t *out)
{
    if (ctx == NULL || out == NULL)
        return false;
    const biu_int_impl *impl = biu_int_impl_of(ctx, p);
    if (impl == NULL)
        return false;
    if (impl->size < 0)
    {
        str_error(ctx); // 负数（char / dup 均不接受）
        return false;
    }
    const size_t n = (size_t)impl->size;
    if (n > (sizeof(uint64_t) / sizeof(mp_limb_t)))
    {
        str_error(ctx); // 超出 64 位
        return false;
    }
    uint64_t value = 0;
    for (size_t i = 0; i < n; ++i)
        value |= (uint64_t)impl->limbs[i] << (i * GMP_LIMB_BITS);
    *out = value;
    return true;
}

// ---- 实例构造 / 预填充 ----

// 把 data/len 填入已存在的 Str 实例：$impl + 四个派生方法。
static bool str_fill_instance(runtime_ctx *ctx, biu_object *inst, biu_object *cls,
                              const char *data, size_t len)
{
    if (ctx == NULL || ctx->state == NULL || inst == NULL || cls == NULL ||
        inst->head.type != GC_TYPE_OBJECT || cls->head.type != GC_TYPE_OBJECT ||
        cls->extendType != BIU_CLASS_EXTEND_TYPE || inst->size < BIU_STR_INSTANCE_MEMBER_COUNT)
    {
        str_error(ctx);
        return false;
    }
    if (len != 0 && data == NULL)
    {
        str_error(ctx);
        return false;
    }
    if (len != 0 && !biu_utf8_validate((const uint8_t *)data, len))
    {
        str_error(ctx); // 构造入口只接受合法 UTF-8
        return false;
    }
    biu_bytes *payload = createGCBytes(ctx->state, true, len);
    if (payload == NULL)
    {
        str_error(ctx);
        return false;
    }
    if (len != 0)
        memcpy(payload->value, data, len);
    object_set_field(inst, BIU_STR_IMPL_SLOT, (biu_ptr)payload, FIELD_TAG_COMMON);
    unpinGCItem(payload);

    // 四个实例方法：从 class 原型的描述对象派生（共享描述对象，写 self）。
    static const int slots[4] = {BIU_STR_DUP_SLOT, BIU_STR_LENGTH_SLOT, BIU_STR_SIZE_SLOT,
                                 BIU_STR_ITER_SLOT};
    static const int classSlots[4] = {BIU_STR_CLASS_DUP_SLOT, BIU_STR_CLASS_LENGTH_SLOT,
                                      BIU_STR_CLASS_SIZE_SLOT, BIU_STR_CLASS_ITER_SLOT};
    for (size_t i = 0; i < 4; ++i)
    {
        biu_ptr proto = biu_slot_ptr(cls->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->extendType != 0 || ((biu_object *)proto)->size < BIU_FUNC_OBJ_SIZE ||
            ((biu_object *)proto)->type == NULL ||
            ((biu_object *)((biu_object *)proto)->type)->head.type != GC_TYPE_OBJECT ||
            (((biu_object *)((biu_object *)proto)->type)->extendType != BIU_FUNC_EXTEND_TYPE &&
             ((biu_object *)((biu_object *)proto)->type)->extendType != BIU_TYPE_SPEC_EXTEND_TYPE))
        {
            str_error(ctx); // 原型缺失 / 非法
            return false;
        }
        biu_object *fn = createGCObject(ctx->state, false,
                                        ((biu_object *)proto)->type, NULL, BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            str_error(ctx);
            return false;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)inst, FIELD_TAG_COMMON);
        object_set_field(inst, slots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    return true;
}

// biu_new 的 Str 成员预填充：空串 + 方法。
static biu_ptr str_prefill(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size < 3)
    {
        str_error(ctx);
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    biu_ptr inst = biu_slot_ptr(a->value[0]);
    biu_ptr cls = biu_slot_ptr(a->value[2]);
    if (inst == NULL || cls == NULL ||
        !str_fill_instance(ctx, (biu_object *)inst, (biu_object *)cls, NULL, 0))
        return NULL;
    return NULL; // 成功路径恒 None
}

biu_ptr biu_str_from_utf8(runtime_ctx *ctx, const char *data, size_t len)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    if (len != 0 && data == NULL)
    {
        str_error(ctx);
        return NULL;
    }
    if (len != 0 && !biu_utf8_validate((const uint8_t *)data, len))
    {
        str_error(ctx);
        return NULL;
    }
    biu_ptr clsPtr = biu_str_class(ctx);
    if (clsPtr == NULL)
    {
        str_error(ctx);
        return NULL;
    }
    biu_object *inst = createGCObject(ctx->state, true, clsPtr, NULL,
                                      BIU_STR_INSTANCE_MEMBER_COUNT);
    if (inst == NULL)
    {
        str_error(ctx);
        return NULL;
    }
    if (!str_fill_instance(ctx, inst, (biu_object *)clsPtr, data, len))
    {
        unpinGCItem(inst);
        return NULL;
    }
    unpinGCItem(inst);
    return (biu_ptr)inst;
}

// ---- 方法原语 ----

biu_ptr biu_str_char(runtime_ctx *ctx, biu_ptr code)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    uint64_t cp = 0;
    if (!str_int_to_u64(ctx, code, &cp))
        return NULL;
    if (!biu_utf8_is_scalar((uint32_t)cp) || cp > 0x10FFFFu)
    {
        str_error(ctx);
        return NULL;
    }
    uint8_t buf[4];
    const size_t n = biu_utf8_encode((uint32_t)cp, buf);
    if (n == 0)
    {
        str_error(ctx);
        return NULL;
    }
    return biu_str_from_utf8(ctx, (const char *)buf, n);
}

biu_ptr biu_str_order(runtime_ctx *ctx, biu_ptr character)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    const biu_bytes *impl = biu_str_impl_of(ctx, character);
    if (impl == NULL || !str_validate(ctx, impl))
        return NULL;
    if (impl->size == 0)
    {
        str_error(ctx);
        return NULL;
    }
    size_t pos = 0;
    uint32_t cp = 0;
    if (!biu_utf8_decode_one(impl->value, impl->size, &pos, &cp))
    {
        str_error(ctx);
        return NULL;
    }
    return biu_int_from_u64(ctx, cp);
}

biu_ptr biu_str_length(runtime_ctx *ctx, biu_ptr self)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    const biu_bytes *impl = biu_str_impl_of(ctx, self);
    if (impl == NULL || !str_validate(ctx, impl))
        return NULL;
    size_t pos = 0;
    uint64_t count = 0;
    uint32_t cp = 0;
    while (pos < impl->size)
    {
        if (!biu_utf8_decode_one(impl->value, impl->size, &pos, &cp))
        {
            str_error(ctx);
            return NULL;
        }
        ++count;
    }
    return biu_int_from_u64(ctx, count);
}

biu_ptr biu_str_size(runtime_ctx *ctx, biu_ptr self)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    const biu_bytes *impl = biu_str_impl_of(ctx, self);
    if (impl == NULL)
        return NULL;
    return biu_int_from_u64(ctx, impl->size);
}

biu_ptr biu_str_dup(runtime_ctx *ctx, biu_ptr self, biu_ptr count)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    const biu_bytes *impl = biu_str_impl_of(ctx, self);
    if (impl == NULL || !str_validate(ctx, impl))
        return NULL;
    uint64_t n = 0;
    if (!str_int_to_u64(ctx, count, &n))
        return NULL;
    if (n == 0 || impl->size == 0)
        return biu_str_from_utf8(ctx, NULL, 0);
    if (n > SIZE_MAX / impl->size)
    {
        str_error(ctx); // 长度溢出
        return NULL;
    }
    const size_t total = (size_t)n * impl->size;
    char *buf = (char *)malloc(total);
    if (buf == NULL)
    {
        str_error(ctx);
        return NULL;
    }
    for (size_t i = 0; i < (size_t)n; ++i)
        memcpy(buf + i * impl->size, impl->value, impl->size);
    biu_ptr result = biu_str_from_utf8(ctx, buf, total);
    free(buf);
    return result;
}

biu_ptr biu_str_add(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    const biu_bytes *a = biu_str_impl_of(ctx, left);
    if (a == NULL || !str_validate(ctx, a))
        return NULL;
    const biu_bytes *b = biu_str_impl_of(ctx, right);
    if (b == NULL || !str_validate(ctx, b))
        return NULL;
    if (a->size > SIZE_MAX - b->size)
    {
        str_error(ctx);
        return NULL;
    }
    const size_t total = a->size + b->size;
    char *buf = (char *)malloc(total == 0 ? 1 : total);
    if (buf == NULL)
    {
        str_error(ctx);
        return NULL;
    }
    if (a->size != 0)
        memcpy(buf, a->value, a->size);
    if (b->size != 0)
        memcpy(buf + a->size, b->value, b->size);
    biu_ptr result = biu_str_from_utf8(ctx, total == 0 ? NULL : buf, total);
    free(buf);
    return result;
}

biu_ptr biu_str_compare(runtime_ctx *ctx, biu_ptr left, biu_ptr right)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    const biu_bytes *a = biu_str_impl_of(ctx, left);
    if (a == NULL || !str_validate(ctx, a))
        return NULL;
    const biu_bytes *b = biu_str_impl_of(ctx, right);
    if (b == NULL || !str_validate(ctx, b))
        return NULL;
    size_t pa = 0;
    size_t pb = 0;
    while (pa < a->size && pb < b->size)
    {
        uint32_t ca = 0;
        uint32_t cb = 0;
        if (!biu_utf8_decode_one(a->value, a->size, &pa, &ca) ||
            !biu_utf8_decode_one(b->value, b->size, &pb, &cb))
        {
            str_error(ctx);
            return NULL;
        }
        if (ca < cb)
            return biu_int_from_i64(ctx, -1);
        if (ca > cb)
            return biu_int_from_i64(ctx, 1);
    }
    if (pa < a->size)
        return biu_int_from_i64(ctx, 1);
    if (pb < b->size)
        return biu_int_from_i64(ctx, -1);
    return biu_int_from_i64(ctx, 0);
}

bool biu_str_hash32(runtime_ctx *ctx, biu_ptr self, uint32_t *out)
{
    if (ctx == NULL || out == NULL)
        return false;
    const biu_bytes *impl = biu_str_impl_of(ctx, self);
    if (impl == NULL || !str_validate(ctx, impl))
        return false;
    if (impl->size > (size_t)INT_MAX)
    {
        str_error(ctx);
        return false;
    }
    MurmurHash3_x86_32(impl->value, (int)impl->size, 0, out);
    return true;
}

// ---- 只读迭代器 ----

static biu_object *str_iter_class(runtime_ctx *ctx)
{
    biu_ptr cls = biu_str_class(ctx);
    if (cls == NULL)
        return NULL;
    biu_ptr iter = biu_slot_ptr(((biu_object *)cls)->body[BIU_STR_ITERATOR_CLASS_SLOT]);
    if (iter == NULL || ((biu_object *)iter)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)iter)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return (biu_object *)iter;
}

// 迭代器实例：str / pos 已填，方法从迭代器 class 原型派生。
static bool str_fill_iter_methods(runtime_ctx *ctx, biu_object *it, biu_object *iterClass)
{
    static const int slots[2] = {BIU_STR_ITER_NEXT_SLOT, BIU_STR_ITER_DONE_SLOT};
    static const int classSlots[2] = {BIU_STR_ITER_CLASS_NEXT_SLOT, BIU_STR_ITER_CLASS_DONE_SLOT};
    for (size_t i = 0; i < 2; ++i)
    {
        biu_ptr proto = biu_slot_ptr(iterClass->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->extendType != 0 || ((biu_object *)proto)->type == NULL)
        {
            str_error(ctx);
            return false;
        }
        biu_object *fn = createGCObject(ctx->state, false, ((biu_object *)proto)->type, NULL,
                                        BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            str_error(ctx);
            return false;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)it, FIELD_TAG_COMMON);
        object_set_field(it, slots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    return true;
}

biu_ptr biu_str_iter(runtime_ctx *ctx, biu_ptr self)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    const biu_bytes *impl = biu_str_impl_of(ctx, self);
    if (impl == NULL || !str_validate(ctx, impl))
        return NULL;
    biu_object *iterClass = str_iter_class(ctx);
    if (iterClass == NULL)
    {
        str_error(ctx);
        return NULL;
    }
    biu_object *it = createGCObject(ctx->state, true, (biu_ptr)iterClass, NULL,
                                    BIU_STR_ITER_INSTANCE_MEMBER_COUNT);
    if (it == NULL)
    {
        str_error(ctx);
        return NULL;
    }
    object_set_field(it, BIU_STR_ITER_STR_SLOT, self, FIELD_TAG_COMMON);
    biu_ptr zero = biu_int_from_u64(ctx, 0);
    if (zero == NULL)
    {
        unpinGCItem(it);
        return NULL;
    }
    object_set_field(it, BIU_STR_ITER_POS_SLOT, zero, FIELD_TAG_COMMON);
    if (!str_fill_iter_methods(ctx, it, iterClass))
    {
        unpinGCItem(it);
        return NULL;
    }
    unpinGCItem(it);
    return (biu_ptr)it;
}

// 取迭代器的 str / pos；不验证 UTF-8（由具体操作决定）。
static bool str_iter_parts(runtime_ctx *ctx, biu_ptr itPtr, biu_bytes **outStr,
                           uint64_t *outPos)
{
    if (ctx == NULL || itPtr == NULL || ((biu_object *)itPtr)->head.type != GC_TYPE_OBJECT)
    {
        str_error(ctx);
        return false;
    }
    biu_object *it = (biu_object *)itPtr;
    biu_object *iterClass = str_iter_class(ctx);
    if (iterClass == NULL || biu_class_of(it->type) != iterClass ||
        it->size < BIU_STR_ITER_INSTANCE_MEMBER_COUNT)
    {
        str_error(ctx);
        return false;
    }
    biu_ptr strPtr = biu_slot_ptr(it->body[BIU_STR_ITER_STR_SLOT]);
    biu_ptr posPtr = biu_slot_ptr(it->body[BIU_STR_ITER_POS_SLOT]);
    if (strPtr == NULL || posPtr == NULL)
    {
        str_error(ctx);
        return false;
    }
    const biu_bytes *impl = biu_str_impl_of(ctx, strPtr);
    if (impl == NULL)
        return false;
    uint64_t pos = 0;
    if (!str_int_to_u64(ctx, posPtr, &pos))
        return false;
    *outStr = (biu_bytes *)impl;
    *outPos = pos;
    return true;
}

bool biu_str_iter_done(runtime_ctx *ctx, biu_ptr it)
{
    biu_bytes *impl = NULL;
    uint64_t pos = 0;
    if (!str_iter_parts(ctx, it, &impl, &pos))
        return false;
    return pos >= impl->size;
}

biu_ptr biu_str_iter_next(runtime_ctx *ctx, biu_ptr it)
{
    biu_bytes *impl = NULL;
    uint64_t pos = 0;
    if (!str_iter_parts(ctx, it, &impl, &pos))
        return NULL;
    if (pos >= impl->size)
    {
        str_error(ctx); // 已耗尽
        return NULL;
    }
    if (!biu_utf8_validate(impl->value, impl->size))
    {
        str_error(ctx);
        return NULL;
    }
    size_t at = (size_t)pos;
    size_t start = at;
    uint32_t cp = 0;
    if (!biu_utf8_decode_one(impl->value, impl->size, &at, &cp))
    {
        str_error(ctx);
        return NULL;
    }
    biu_ptr result = biu_str_from_utf8(ctx, (const char *)impl->value + start, at - start);
    if (result == NULL)
        return NULL;
    biu_ptr newPos = biu_int_from_u64(ctx, at);
    if (newPos == NULL)
        return NULL;
    object_set_field((biu_object *)it, BIU_STR_ITER_POS_SLOT, newPos, FIELD_TAG_COMMON);
    return result;
}

// ---- 原生包装 ----

static bool str_args(runtime_ctx *ctx, biu_ptr args, size_t count, biu_ptr *out)
{
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != count)
    {
        str_error(ctx);
        return false;
    }
    biu_tuple *a = (biu_tuple *)args;
    for (size_t i = 0; i < count; ++i)
        out[i] = biu_slot_ptr(a->value[i]);
    return true;
}

static biu_ptr str_method_self(runtime_ctx *ctx, biu_ptr callee)
{
    if (ctx == NULL || callee == NULL || ((biu_object *)callee)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)callee)->size <= BIU_FUNC_OBJ_SELF_FIELD)
    {
        str_error(ctx);
        return NULL;
    }
    biu_ptr self = biu_slot_ptr(((biu_object *)callee)->body[BIU_FUNC_OBJ_SELF_FIELD]);
    if (self == NULL)
        str_error(ctx);
    return self;
}

static biu_ptr str_char_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[1];
    if (!str_args(ctx, args, 1, v))
        return NULL;
    return biu_str_char(ctx, v[0]);
}

static biu_ptr str_order_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[1];
    if (!str_args(ctx, args, 1, v))
        return NULL;
    return biu_str_order(ctx, v[0]);
}

static biu_ptr str_dup_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    if (!str_args(ctx, args, 1, v))
        return NULL;
    biu_ptr self = str_method_self(ctx, callee);
    if (self == NULL)
        return NULL;
    return biu_str_dup(ctx, self, v[0]);
}

static biu_ptr str_length_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    if (!str_args(ctx, args, 0, v))
        return NULL;
    biu_ptr self = str_method_self(ctx, callee);
    if (self == NULL)
        return NULL;
    return biu_str_length(ctx, self);
}

static biu_ptr str_size_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    if (!str_args(ctx, args, 0, v))
        return NULL;
    biu_ptr self = str_method_self(ctx, callee);
    if (self == NULL)
        return NULL;
    return biu_str_size(ctx, self);
}

static biu_ptr str_iter_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    if (!str_args(ctx, args, 0, v))
        return NULL;
    biu_ptr self = str_method_self(ctx, callee);
    if (self == NULL)
        return NULL;
    return biu_str_iter(ctx, self);
}

static biu_ptr str_iter_done_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    if (!str_args(ctx, args, 0, v))
        return NULL;
    biu_ptr self = str_method_self(ctx, callee);
    if (self == NULL)
        return NULL;
    const bool done = biu_str_iter_done(ctx, self);
    if (ctx->error != NULL)
        return NULL;
    return biu_builtin_var_at(ctx, done ? BIU_BUILTIN_TRUE : BIU_BUILTIN_FALSE);
}

static biu_ptr str_iter_next_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    if (!str_args(ctx, args, 0, v))
        return NULL;
    biu_ptr self = str_method_self(ctx, callee);
    if (self == NULL)
        return NULL;
    return biu_str_iter_next(ctx, self);
}

static biu_ptr str_add_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!str_args(ctx, args, 2, v))
        return NULL;
    return biu_str_add(ctx, v[0], v[1]);
}

static biu_ptr str_compare_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!str_args(ctx, args, 2, v))
        return NULL;
    return biu_str_compare(ctx, v[0], v[1]);
}

static biu_ptr str_hash_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[1];
    if (!str_args(ctx, args, 1, v))
        return NULL;
    uint32_t h = 0;
    if (!biu_str_hash32(ctx, v[0], &h))
        return NULL;
    return biu_int_from_u64(ctx, h);
}

static biu_ptr str_prefill_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    return str_prefill(ctx, callee, args);
}

// ---- class 构造 ----

biu_object *biu_str_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                 biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                 biu_object *iteratorType, biu_object *typeVarType)
{
    if (state == NULL || classType == NULL || funcType == NULL || intClass == NULL ||
        anyType == NULL || boolType == NULL || iteratorType == NULL || typeVarType == NULL)
        return NULL;

    biu_object *strClass = mk_class_obj(state, classType, "builtin.Str",
                                        BIU_CLASS_MEMBERS_BASE + 7);
    biu_object *iterClass = mk_class_obj(state, classType, "builtin.Str.Iterator",
                                         BIU_CLASS_MEMBERS_BASE + 2);
    if (strClass == NULL || iterClass == NULL)
        return NULL;
    strClass->type = (biu_ptr)classType;
    iterClass->type = (biu_ptr)classType;

    // 内部迭代器 class 的实例 / 类成员索引。
    static const char *const iterInstNames[] = {"str", "pos", "next", "done"};
    const biu_ptr iterInstTypes[] = {(biu_ptr)anyType, (biu_ptr)intClass,
                                     (biu_ptr)anyType, (biu_ptr)boolType};
    static const char *const iterClassName[] = {"next", "done"};
    const biu_ptr iterClassTypes[] = {(biu_ptr)anyType, (biu_ptr)boolType};
    object_set_field(iterClass, BIU_CLASS_MEMBER_INDEX_FIELD,
                     (biu_ptr)mk_member_index(state, iterInstNames, iterInstTypes, 4),
                     FIELD_TAG_COMMON);
    object_set_field(iterClass, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD,
                     (biu_ptr)mk_member_index(state, iterClassName, iterClassTypes, 2),
                     FIELD_TAG_COMMON);

    // 迭代器 next / done 原型。
    iterClass->body[BIU_STR_ITER_CLASS_NEXT_SLOT] =
        (biu_ptr)mk_func(state, funcType, NULL, "builtin.Str.Iterator.next",
                         str_iter_next_native, (biu_ptr)anyType, NULL, NULL, 0);
    iterClass->body[BIU_STR_ITER_CLASS_DONE_SLOT] =
        (biu_ptr)mk_func(state, funcType, NULL, "builtin.Str.Iterator.done",
                         str_iter_done_native, (biu_ptr)boolType, NULL, NULL, 0);

    // Str 实例 / 类成员索引。
    static const char *const strInstNames[] = {"$impl", "dup", "length", "size", "iter"};
    const biu_ptr strInstTypes[] = {(biu_ptr)anyType, (biu_ptr)strClass, (biu_ptr)intClass,
                                    (biu_ptr)intClass, (biu_ptr)iteratorType};
    static const char *const strClassNames[] = {"char", "order", "dup", "length", "size", "iter"};
    const biu_ptr strClassTypes[] = {(biu_ptr)strClass, (biu_ptr)intClass, (biu_ptr)strClass,
                                     (biu_ptr)intClass, (biu_ptr)intClass, (biu_ptr)iteratorType};
    object_set_field(strClass, BIU_CLASS_MEMBER_INDEX_FIELD,
                     (biu_ptr)mk_member_index(state, strInstNames, strInstTypes, 5),
                     FIELD_TAG_COMMON);
    object_set_field(strClass, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD,
                     (biu_ptr)mk_member_index(state, strClassNames, strClassTypes, 6),
                     FIELD_TAG_COMMON);

    // Str 公开类成员（char/order 共享类方法；其余为实例方法原型）。
    static const char *const codeName[] = {"code"};
    static const char *const charName[] = {"character"};
    static const char *const countName[] = {"count"};
    const biu_ptr codeType[] = {(biu_ptr)intClass};
    const biu_ptr charType[] = {(biu_ptr)strClass};
    const biu_ptr countType[] = {(biu_ptr)intClass};
    strClass->body[BIU_STR_CLASS_CHAR_SLOT] =
        (biu_ptr)mk_func(state, funcType, strClass, "builtin.Str.char", str_char_native,
                         (biu_ptr)strClass, codeName, codeType, 1);
    strClass->body[BIU_STR_CLASS_ORDER_SLOT] =
        (biu_ptr)mk_func(state, funcType, strClass, "builtin.Str.order", str_order_native,
                         (biu_ptr)intClass, charName, charType, 1);
    strClass->body[BIU_STR_CLASS_DUP_SLOT] =
        (biu_ptr)mk_func(state, funcType, NULL, "builtin.Str.dup", str_dup_native,
                         (biu_ptr)strClass, countName, countType, 1);
    strClass->body[BIU_STR_CLASS_LENGTH_SLOT] =
        (biu_ptr)mk_func(state, funcType, NULL, "builtin.Str.length", str_length_native,
                         (biu_ptr)intClass, NULL, NULL, 0);
    strClass->body[BIU_STR_CLASS_SIZE_SLOT] =
        (biu_ptr)mk_func(state, funcType, NULL, "builtin.Str.size", str_size_native,
                         (biu_ptr)intClass, NULL, NULL, 0);
    // iter 的类成员索引约束是 builtin.Iterator（供迭代协议按类成员判定）；但函数描述
    // 的返回约束用 Any：biu_call 的返回校验走 biu_obj_is_type 的**实例级**接口检查，
    // 该方法式 Iterator（next/done 是函数对象）只能在类成员级识别。实际返回仍由
    // str_iter_native 保证是 builtin.Str.Iterator。
    strClass->body[BIU_STR_CLASS_ITER_SLOT] =
        (biu_ptr)mk_func(state, funcType, NULL, "builtin.Str.iter", str_iter_native,
                         (biu_ptr)anyType, NULL, NULL, 0);

    // 空的 Str 预填充函数对象（成功路径返回 None）。
    strClass->body[BIU_CLASS_AST_FIELD] =
        (biu_ptr)mk_func(state, funcType, NULL, "builtin.Str.__prefill", str_prefill_native,
                         NULL, NULL, NULL, 0);
    object_set_field(strClass, BIU_STR_ITERATOR_CLASS_SLOT, (biu_ptr)iterClass,
                     FIELD_TAG_COMMON);

    // __op_table：Add / Compare / Hash；其余 NULL。
    biu_object *selfVar = createGCObject(state, false, (biu_ptr)typeVarType, NULL, 1);
    if (selfVar == NULL)
        return strClass;
    selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
    biu_object *fnAdd = mk_func(state, funcType, strClass, "builtin.Str.add", str_add_native,
                                (biu_ptr)selfVar, (const char *const[]){"left", "right"},
                                (const biu_ptr[]){(biu_ptr)selfVar, (biu_ptr)selfVar}, 2);
    biu_object *fnCompare = mk_func(state, funcType, strClass, "builtin.Str.compare",
                                    str_compare_native, (biu_ptr)intClass,
                                    (const char *const[]){"left", "right"},
                                    (const biu_ptr[]){(biu_ptr)selfVar, (biu_ptr)selfVar}, 2);
    biu_object *fnHash = mk_func(state, funcType, strClass, "builtin.Str.hash", str_hash_native,
                                 (biu_ptr)intClass, (const char *const[]){"value"},
                                 (const biu_ptr[]){(biu_ptr)selfVar}, 1);
    biu_tuple *table = createGCTuple(state, false, BIU_OP_COUNT);
    if (table == NULL || fnAdd == NULL || fnCompare == NULL || fnHash == NULL)
        return strClass;
    for (int i = 0; i < BIU_OP_COUNT; ++i)
        table->value[i] = NULL;
    table->value[BIU_OP_IDX_ADD] =
        (biu_ptr)mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnAdd);
    table->value[BIU_OP_IDX_COMPARE] =
        (biu_ptr)mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar, (biu_ptr)fnCompare);
    table->value[BIU_OP_IDX_HASH] =
        (biu_ptr)mk_op_list(state, (biu_ptr)selfVar, NULL, (biu_ptr)fnHash);
    object_set_field(strClass, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
    return strClass;
}
