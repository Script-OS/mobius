#include "exception.h"
// builtin.List —— 泛型可变顺序容器（docs/runtime/list.md）。

#include "list.h"

#include "bigint.h"
#include "builtin_var_enum.h"
#include "ops.h"
#include "type_sys.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>


// builtin.List 的 Elem 默认值：Any（`List{}` 等价 `List{Any}`）。
// 与参数默认值工厂同一契约：特化时以 (ctx, class, emptyTuple) 调用。
static biu_ptr list_default_elem(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    (void)args;
    return biu_builtin_var_at(ctx, BIU_BUILTIN_ANY);
}

static void list_error(runtime_ctx *ctx)
{
    biu_exception_set_legacy(ctx);
}

// ---- class / 小工具 ----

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
        unpinGCItem(fn);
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
        unpinGCItem(desc);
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

// ---- 类型 / 泛型参数 ----

biu_ptr biu_list_class(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr cls = biu_builtin_var_at(ctx, BIU_BUILTIN_LIST);
    if (cls == NULL || ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return cls;
}

bool biu_list_is(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL || obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)obj)->extendType != 0)
        return false;
    biu_ptr cls = biu_list_class(ctx);
    if (cls == NULL)
        return false;
    return biu_class_of(biu_self_type_of(obj)) == (biu_object *)cls;
}

// 从 List{Elem} 实例的类型特化层取 Elem；失败置错。
static bool list_elem_type(runtime_ctx *ctx, biu_ptr list, biu_ptr *out)
{
    if (ctx == NULL || list == NULL || out == NULL || ((biu_object *)list)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_ptr cls = biu_list_class(ctx);
    biu_object *inst = (biu_object *)list;
    if (cls == NULL || inst->type == NULL || ((biu_object *)inst->type)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)inst->type)->extendType != BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        list_error(ctx); // 裸 List() / 非特化实例
        return false;
    }
    biu_object *spec = (biu_object *)inst->type;
    biu_ptr raw = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_RAW_FIELD]);
    biu_ptr layersPtr = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    if (raw != cls || layersPtr == NULL || ((biu_object *)layersPtr)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)layersPtr)->size != 1)
    {
        list_error(ctx);
        return false;
    }
    biu_ptr layerPtr = ((biu_tuple *)layersPtr)->value[0];
    if (layerPtr == NULL || ((biu_object *)layerPtr)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)layerPtr)->size != 1)
    {
        list_error(ctx);
        return false;
    }
    *out = ((biu_tuple *)layerPtr)->value[0];
    return true;
}

static bool list_check_elem(runtime_ctx *ctx, biu_ptr list, biu_ptr value)
{
    biu_ptr elem = NULL;
    if (!list_elem_type(ctx, list, &elem))
        return false;
    if (elem == NULL)
    {
        if (value != NULL)
        {
            list_error(ctx); // List{None} 只接受 None
            return false;
        }
        return true;
    }
    if (!biu_obj_is_type(ctx, value, elem))
    {
        list_error(ctx);
        return false;
    }
    return true;
}

// 两个 Elem 类型对象是否等价（双向扩展；NULL/None 单独处理）。
static bool list_same_elem(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    if (a == b)
        return true;
    if (a == NULL || b == NULL)
        return false;
    if (!biu_type_is_type(ctx, a, b) || ctx->exception != NULL)
        return false;
    return biu_type_is_type(ctx, b, a) && ctx->exception == NULL;
}

// ---- 存储 ----

const biu_tuple *biu_list_impl_of(runtime_ctx *ctx, biu_ptr list)
{
    if (ctx == NULL)
        return NULL;
    if (!biu_list_is(ctx, list))
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr impl = biu_slot_ptr(((biu_object *)list)->body[BIU_LIST_IMPL_SLOT]);
    if (impl == NULL || ((biu_object *)impl)->head.type != GC_TYPE_TUPLE)
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr sizePtr = biu_slot_ptr(((biu_object *)list)->body[BIU_LIST_SIZE_SLOT]);
    const biu_int_impl *s = biu_int_impl_of(ctx, sizePtr);
    if (s == NULL || s->size < 0 || s->size > 2)
    {
        list_error(ctx);
        return NULL;
    }
    uint64_t n = 0;
    for (int32_t i = 0; i < s->size; ++i)
        n |= (uint64_t)s->limbs[i] << (i * GMP_LIMB_BITS);
    if (n > ((biu_tuple *)impl)->size)
    {
        list_error(ctx);
        return NULL;
    }
    return (const biu_tuple *)impl;
}

bool biu_list_size_of(runtime_ctx *ctx, biu_ptr list, size_t *out)
{
    if (ctx == NULL || out == NULL)
        return false;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL)
        return false;
    const biu_int_impl *s = biu_int_impl_of(ctx, biu_slot_ptr(((biu_object *)list)->body[BIU_LIST_SIZE_SLOT]));
    if (s == NULL || s->size < 0 || s->size > 2)
    {
        list_error(ctx);
        return false;
    }
    uint64_t n = 0;
    for (int32_t i = 0; i < s->size; ++i)
        n |= (uint64_t)s->limbs[i] << (i * GMP_LIMB_BITS);
    if (n > impl->size)
    {
        list_error(ctx);
        return false;
    }
    *out = (size_t)n;
    return true;
}

// 计算目标容量：新元素数 newSize；allowShrink 时按 1/4 低水位循环减半。
static size_t list_capacity_for(size_t oldCap, size_t newSize, bool allowShrink)
{
    size_t cap = oldCap < BIU_LIST_INITIAL_CAPACITY ? BIU_LIST_INITIAL_CAPACITY : oldCap;
    while (cap < newSize)
    {
        if (cap > SIZE_MAX / 2)
            return newSize; // 交给分配失败
        cap *= 2;
    }
    if (allowShrink)
    {
        while (cap > BIU_LIST_INITIAL_CAPACITY && newSize <= cap / 4)
            cap /= 2;
    }
    return cap;
}

// 提交新存储：values[0..newSize) 必须指向可达对象（由调用方/旧存储保活）。
static bool list_commit(runtime_ctx *ctx, biu_ptr list, size_t newSize, size_t newCap,
                        biu_ptr *values)
{
    biu_ptr newSizeInt = biu_int_from_u64(ctx, (uint64_t)newSize);
    if (newSizeInt == NULL)
        return false;
    pinGCItem(ctx->state, newSizeInt); // 防止 tuple 分配期间被回收
    biu_tuple *tuple = createGCTuple(ctx->state, true, newCap);
    if (tuple == NULL)
    {
        unpinGCItem(newSizeInt);
        list_error(ctx);
        return false;
    }
    for (size_t i = 0; i < newSize; ++i)
        tuple->value[i] = values[i];
    object_set_field((biu_object *)list, BIU_LIST_IMPL_SLOT, (biu_ptr)tuple, FIELD_TAG_COMMON);
    object_set_field((biu_object *)list, BIU_LIST_SIZE_SLOT, newSizeInt, FIELD_TAG_COMMON);
    unpinGCItem(tuple);
    unpinGCItem(newSizeInt);
    return true;
}

static biu_ptr *list_values_from(const biu_tuple *impl, size_t n)
{
    if (n == 0)
        return NULL;
    biu_ptr *v = (biu_ptr *)malloc(n * sizeof(biu_ptr));
    if (v == NULL)
        return NULL;
    for (size_t i = 0; i < n; ++i)
        v[i] = impl->value[i];
    return v;
}

// ---- 方法实现 ----

biu_ptr biu_list_push(runtime_ctx *ctx, biu_ptr list, biu_ptr value)
{
    size_t n = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !biu_list_size_of(ctx, list, &n) || !list_check_elem(ctx, list, value))
        return NULL;
    biu_ptr *v = (biu_ptr *)malloc((n + 1) * sizeof(biu_ptr));
    if (v == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    for (size_t i = 0; i < n; ++i)
        v[i] = impl->value[i];
    v[n] = value;
    const size_t cap = list_capacity_for(impl->size, n + 1, false);
    const bool ok = list_commit(ctx, list, n + 1, cap, v);
    free(v);
    (void)ok;
    return NULL; // 成功 = None（NULL）；失败也 NULL，错误已置
}

biu_ptr biu_list_pop(runtime_ctx *ctx, biu_ptr list)
{
    size_t n = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !biu_list_size_of(ctx, list, &n))
        return NULL;
    if (n == 0)
    {
        list_error(ctx); // 空 List
        return NULL;
    }
    biu_ptr removed = impl->value[n - 1];
    if (removed != NULL)
        pinGCItem(ctx->state, removed);
    biu_ptr *v = list_values_from(impl, n - 1);
    if (n > 1 && v == NULL)
    {
        if (removed != NULL)
            unpinGCItem(removed);
        list_error(ctx);
        return NULL;
    }
    const size_t cap = list_capacity_for(impl->size, n - 1, true);
    const bool ok = list_commit(ctx, list, n - 1, cap, v);
    free(v);
    if (!ok)
    {
        if (removed != NULL)
            unpinGCItem(removed);
        return NULL;
    }
    if (removed != NULL)
        unpinGCItem(removed);
    return removed;
}

biu_ptr biu_list_insert(runtime_ctx *ctx, biu_ptr list, biu_ptr index, biu_ptr value)
{
    size_t n = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !biu_list_size_of(ctx, list, &n) || !list_check_elem(ctx, list, value))
        return NULL;
    const biu_int_impl *idx = biu_int_impl_of(ctx, index);
    if (idx == NULL || idx->size < 0)
    {
        list_error(ctx);
        return NULL;
    }
    uint64_t i = 0;
    for (int32_t k = 0; k < idx->size; ++k)
        i |= (uint64_t)idx->limbs[k] << (k * GMP_LIMB_BITS);
    if (i > n)
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr *v = (biu_ptr *)malloc((n + 1) * sizeof(biu_ptr));
    if (v == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    for (size_t k = 0; k < i; ++k)
        v[k] = impl->value[k];
    v[i] = value;
    for (size_t k = (size_t)i; k < n; ++k)
        v[k + 1] = impl->value[k];
    const size_t cap = list_capacity_for(impl->size, n + 1, false);
    const bool ok = list_commit(ctx, list, n + 1, cap, v);
    free(v);
    (void)ok;
    return NULL; // 成功 = None（NULL）；失败也 NULL，错误已置
}

biu_ptr biu_list_remove(runtime_ctx *ctx, biu_ptr list, biu_ptr index)
{
    size_t n = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !biu_list_size_of(ctx, list, &n))
        return NULL;
    const biu_int_impl *idx = biu_int_impl_of(ctx, index);
    if (idx == NULL || idx->size < 0)
    {
        list_error(ctx);
        return NULL;
    }
    uint64_t i = 0;
    for (int32_t k = 0; k < idx->size; ++k)
        i |= (uint64_t)idx->limbs[k] << (k * GMP_LIMB_BITS);
    if (i >= n)
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr removed = impl->value[i];
    if (removed != NULL)
        pinGCItem(ctx->state, removed);
    biu_ptr *v = (biu_ptr *)malloc((n - 1) * sizeof(biu_ptr));
    if (n > 1 && v == NULL)
    {
        if (removed != NULL)
            unpinGCItem(removed);
        list_error(ctx);
        return NULL;
    }
    for (size_t k = 0, j = 0; k < n; ++k)
        if (k != i)
            v[j++] = impl->value[k];
    const size_t cap = list_capacity_for(impl->size, n - 1, true);
    const bool ok = list_commit(ctx, list, n - 1, cap, v);
    free(v);
    if (!ok)
    {
        if (removed != NULL)
            unpinGCItem(removed);
        return NULL;
    }
    if (removed != NULL)
        unpinGCItem(removed);
    return removed;
}

// 构造同 Elem 的空 List（splice 返回值 / 测试用）。
biu_ptr biu_list_new(runtime_ctx *ctx, biu_ptr elemType)
{
    if (ctx == NULL || ctx->state == NULL)
        return NULL;
    biu_ptr cls = biu_list_class(ctx);
    if (cls == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    biu_tuple *args = createGCTuple(ctx->state, true, 1);
    if (args == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    args->value[0] = elemType;
    biu_ptr spec = biu_type_spec(ctx, cls, (biu_ptr)args);
    unpinGCItem(args);
    if (spec == NULL)
        return NULL;
    pinGCItem(ctx->state, spec);
    biu_ptr result = biu_new(ctx, spec, (biu_ptr)ctx->state->emptyTuple, NULL);
    unpinGCItem(spec);
    return result;
}

biu_ptr biu_list_splice(runtime_ctx *ctx, biu_ptr list, biu_ptr index, biu_ptr nArg,
                        biu_ptr elements)
{
    size_t n = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !biu_list_size_of(ctx, list, &n))
        return NULL;
    if (!biu_list_is(ctx, elements))
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr elem = NULL;
    biu_ptr srcElem = NULL;
    if (!list_elem_type(ctx, list, &elem) || !list_elem_type(ctx, elements, &srcElem) ||
        !list_same_elem(ctx, elem, srcElem))
    {
        list_error(ctx);
        return NULL;
    }
    const biu_int_impl *idx = biu_int_impl_of(ctx, index);
    const biu_int_impl *nimpl = biu_int_impl_of(ctx, nArg);
    if (idx == NULL || nimpl == NULL || idx->size < 0 || nimpl->size < 0)
    {
        list_error(ctx);
        return NULL;
    }
    uint64_t at = 0;
    uint64_t count = 0;
    for (int32_t k = 0; k < idx->size; ++k)
        at |= (uint64_t)idx->limbs[k] << (k * GMP_LIMB_BITS);
    for (int32_t k = 0; k < nimpl->size; ++k)
        count |= (uint64_t)nimpl->limbs[k] << (k * GMP_LIMB_BITS);
    if (at > n)
    {
        list_error(ctx);
        return NULL;
    }
    if (count > n - at)
        count = n - at;
    size_t srcN = 0;
    const biu_tuple *srcImpl = biu_list_impl_of(ctx, elements);
    if (srcImpl == NULL || !biu_list_size_of(ctx, elements, &srcN))
        return NULL;
    biu_ptr *ins = list_values_from(srcImpl, srcN); // 自身 splice 时先快照
    if (srcN != 0 && ins == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    // 被删除元素组成的新 List
    biu_ptr removedList = biu_list_new(ctx, elem);
    if (removedList == NULL)
    {
        free(ins);
        return NULL;
    }
    pinGCItem(ctx->state, removedList); // 填充期间必须保活（push 会分配）
    for (size_t k = 0; k < count; ++k)
    {
        if (biu_list_push(ctx, removedList, impl->value[at + k]) == NULL && ctx->exception != NULL)
        {
            unpinGCItem(removedList);
            free(ins);
            return NULL;
        }
    }
    const size_t newSize = n - (size_t)count + srcN;
    biu_ptr *v = (biu_ptr *)malloc((newSize == 0 ? 1 : newSize) * sizeof(biu_ptr));
    if (v == NULL)
    {
        unpinGCItem(removedList);
        free(ins);
        list_error(ctx);
        return NULL;
    }
    size_t w = 0;
    for (size_t k = 0; k < at; ++k)
        v[w++] = impl->value[k];
    for (size_t k = 0; k < srcN; ++k)
        v[w++] = ins[k];
    for (size_t k = (size_t)at + count; k < n; ++k)
        v[w++] = impl->value[k];
    free(ins);
    const size_t cap = list_capacity_for(impl->size, newSize, true);
    const bool ok = list_commit(ctx, list, newSize, cap, v);
    free(v);
    if (!ok)
    {
        unpinGCItem(removedList);
        return NULL;
    }
    unpinGCItem(removedList);
    return removedList;
}

static bool list_pointer_true(runtime_ctx *ctx, biu_ptr value)
{
    return value != NULL && value == biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE);
}

// find：identity 优先；否则 Compare EQ，失败/不可用回退 identity（返回 false）。
static bool list_equal(runtime_ctx *ctx, biu_ptr a, biu_ptr b)
{
    if (a == b)
        return true;
    if (a == NULL || b == NULL)
        return false;
    const biu_ptr prior = ctx->exception;
    ctx->exception = NULL; // Compare 的失败由本函数转换为 identity fallback
    biu_ptr sym = biu_op_symbol_at(ctx, BIU_OP_POS_EQ);
    if (sym == NULL)
    {
        ctx->exception = prior;
        return false;
    }
    biu_ptr r = biu_compare(ctx, sym, a, b);
    if (r == NULL)
    {
        ctx->exception = prior; // Compare 不可用 / 失败 → identity fallback
        return false;
    }
    const bool eq = list_pointer_true(ctx, r);
    ctx->exception = prior;
    return eq;
}

biu_ptr biu_list_find(runtime_ctx *ctx, biu_ptr list, biu_ptr value)
{
    size_t n = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !biu_list_size_of(ctx, list, &n))
        return NULL;
    for (size_t i = 0; i < n; ++i)
    {
        if (list_equal(ctx, impl->value[i], value))
            return biu_int_from_u64(ctx, (uint64_t)i);
    }
    return biu_int_from_i64(ctx, -1);
}

biu_ptr biu_list_size(runtime_ctx *ctx, biu_ptr list)
{
    size_t n = 0;
    if (!biu_list_size_of(ctx, list, &n))
        return NULL;
    return biu_int_from_u64(ctx, (uint64_t)n);
}

// ---- Index ref ----

static bool list_iterator_parts(runtime_ctx *ctx, biu_ptr iter, biu_ptr *list, biu_ptr *pos);
static bool list_iterator_parts(runtime_ctx *ctx, biu_ptr iter, biu_ptr *list, biu_ptr *pos)
{
    if (ctx == NULL || iter == NULL || ((biu_object *)iter)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)iter)->extendType != 0)
    {
        list_error(ctx);
        return false;
    }
    biu_object *o = (biu_object *)iter;
    biu_ptr cls = biu_list_class(ctx);
    biu_ptr iterCls = cls != NULL ? biu_slot_ptr(((biu_object *)cls)->body[BIU_LIST_ITERATOR_CLASS_SLOT]) : NULL;
    if (iterCls == NULL || biu_class_of(biu_self_type_of(iter)) != (biu_object *)iterCls)
    {
        list_error(ctx);
        return false;
    }
    *list = biu_slot_ptr(o->body[BIU_LIST_ITER_LIST_SLOT]);
    *pos = biu_slot_ptr(o->body[BIU_LIST_ITER_POS_SLOT]);
    return true;
}

static bool list_index_value(runtime_ctx *ctx, biu_ptr list, biu_ptr index, size_t *out)
{
    const biu_int_impl *idx = biu_int_impl_of(ctx, index);
    if (idx == NULL || idx->size < 0)
    {
        list_error(ctx);
        return false;
    }
    uint64_t i = 0;
    for (int32_t k = 0; k < idx->size; ++k)
        i |= (uint64_t)idx->limbs[k] << (k * GMP_LIMB_BITS);
    size_t n = 0;
    if (!biu_list_size_of(ctx, list, &n) || i >= n)
    {
        list_error(ctx);
        return false;
    }
    *out = (size_t)i;
    return true;
}

static biu_ptr list_index_get_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr closure = biu_callee_closure(ctx, callee);
    if (closure == NULL || ((biu_object *)closure)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)closure)->size < BIU_CLOSURE_VAR_BASE + 2)
    {
        list_error(ctx);
        return NULL;
    }
    biu_tuple *c = (biu_tuple *)closure;
    biu_ptr list = biu_slot_ptr(c->value[BIU_CLOSURE_VAR_BASE + 0]);
    biu_ptr index = biu_slot_ptr(c->value[BIU_CLOSURE_VAR_BASE + 1]);
    size_t i = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !list_index_value(ctx, list, index, &i))
        return NULL;
    return impl->value[i];
}

static biu_ptr list_index_set_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 1)
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr value = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    biu_ptr closure = biu_callee_closure(ctx, callee);
    if (closure == NULL || ((biu_object *)closure)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)closure)->size < BIU_CLOSURE_VAR_BASE + 2)
    {
        list_error(ctx);
        return NULL;
    }
    biu_tuple *c = (biu_tuple *)closure;
    biu_ptr list = biu_slot_ptr(c->value[BIU_CLOSURE_VAR_BASE + 0]);
    biu_ptr index = biu_slot_ptr(c->value[BIU_CLOSURE_VAR_BASE + 1]);
    size_t i = 0;
    if (!biu_list_is(ctx, list))
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr implPtr = biu_slot_ptr(((biu_object *)list)->body[BIU_LIST_IMPL_SLOT]);
    if (implPtr == NULL || ((biu_object *)implPtr)->head.type != GC_TYPE_TUPLE ||
        !list_index_value(ctx, list, index, &i) || !list_check_elem(ctx, list, value))
        return NULL;
    ((biu_tuple *)implPtr)->value[i] = value;
    return NULL;
}

biu_ptr biu_list_index(runtime_ctx *ctx, biu_ptr list, biu_ptr index)
{
    size_t i = 0;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    if (impl == NULL || !list_index_value(ctx, list, index, &i))
        return NULL;
    (void)i;
    biu_tuple *closure = biu_closure_create_with_parent(ctx->state, true, 2, NULL);
    if (closure == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    closure->value[BIU_CLOSURE_VAR_BASE + 0] = list;
    closure->value[BIU_CLOSURE_VAR_BASE + 1] = index;

    const char *getterName = "builtin.List.__index_get";
    const char *setterName = "builtin.List.__index_set";
    biu_ptr getterNameB = (biu_ptr)mk_bytes(ctx->state, getterName);
    biu_ptr setterNameB = (biu_ptr)mk_bytes(ctx->state, setterName);
    biu_ptr getterNative = biu_native_new(ctx, (biu_ptr)(uintptr_t)&list_index_get_native);
    biu_ptr setterNative = biu_native_new(ctx, (biu_ptr)(uintptr_t)&list_index_set_native);
    if (getterNameB == NULL || setterNameB == NULL || getterNative == NULL || setterNative == NULL)
    {
        unpinGCItem(closure);
        return NULL;
    }
    biu_tuple *setterArgs = createGCTuple(ctx->state, true, BIU_PARAM_STRIDE);
    if (setterArgs == NULL)
    {
        unpinGCItem(closure);
        return NULL;
    }
    setterArgs->value[BIU_PARAM_NAME_OFF] = (biu_ptr)mk_bytes(ctx->state, "value");
    setterArgs->value[BIU_PARAM_TYPE_OFF] = (biu_ptr)biu_builtin_var(ctx, "Any");
    setterArgs->value[BIU_PARAM_DEFAULT_OFF] = NULL;
    biu_ptr getter = biu_func_new(ctx, getterNameB, NULL, NULL, getterNative,
                                  (biu_ptr)biu_builtin_var(ctx, "Any"), (biu_ptr)closure);
    biu_ptr setter = biu_func_new(ctx, setterNameB, NULL, (biu_ptr)setterArgs, setterNative,
                                  (biu_ptr)biu_builtin_var(ctx, "Any"), (biu_ptr)closure);
    unpinGCItem(setterArgs);
    unpinGCItem(closure);
    if (getter == NULL || setter == NULL)
        return NULL;
    return biu_ref_new(ctx, getter, setter);
}

// ---- 迭代器 ----

biu_ptr biu_list_iter(runtime_ctx *ctx, biu_ptr list)
{
    if (biu_list_impl_of(ctx, list) == NULL)
        return NULL;
    biu_ptr cls = biu_list_class(ctx);
    biu_ptr iterCls = cls != NULL ? biu_slot_ptr(((biu_object *)cls)->body[BIU_LIST_ITERATOR_CLASS_SLOT]) : NULL;
    if (iterCls == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    biu_object *iter = createGCObject(ctx->state, true, iterCls, NULL,
                                      BIU_LIST_ITER_INSTANCE_MEMBER_COUNT);
    if (iter == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr zero = biu_int_from_u64(ctx, 0);
    if (zero == NULL)
    {
        unpinGCItem(iter);
        return NULL;
    }
    object_set_field(iter, BIU_LIST_ITER_LIST_SLOT, list, FIELD_TAG_COMMON);
    object_set_field(iter, BIU_LIST_ITER_POS_SLOT, zero, FIELD_TAG_COMMON);
    static const int instSlots[2] = {BIU_LIST_ITER_NEXT_SLOT, BIU_LIST_ITER_DONE_SLOT};
    static const int classSlots[2] = {BIU_LIST_ITER_CLASS_NEXT_SLOT, BIU_LIST_ITER_CLASS_DONE_SLOT};
    for (size_t i = 0; i < 2; ++i)
    {
        biu_ptr proto = biu_slot_ptr(((biu_object *)iterCls)->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->type == NULL)
        {
            unpinGCItem(iter);
            list_error(ctx);
            return NULL;
        }
        biu_object *fn = createGCObject(ctx->state, false, ((biu_object *)proto)->type, NULL,
                                        BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            unpinGCItem(iter);
            list_error(ctx);
            return NULL;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)iter, FIELD_TAG_COMMON);
        object_set_field(iter, instSlots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    unpinGCItem(iter);
    return (biu_ptr)iter;
}

bool biu_list_iter_done(runtime_ctx *ctx, biu_ptr iterator)
{
    biu_ptr list = NULL;
    biu_ptr pos = NULL;
    if (!list_iterator_parts(ctx, iterator, &list, &pos))
        return false;
    size_t n = 0, i = 0;
    if (!biu_list_size_of(ctx, list, &n))
        return false;
    const biu_int_impl *p = biu_int_impl_of(ctx, pos);
    if (p == NULL || p->size < 0)
    {
        list_error(ctx);
        return false;
    }
    for (int32_t k = 0; k < p->size; ++k)
        i |= (uint64_t)p->limbs[k] << (k * GMP_LIMB_BITS);
    return i >= n;
}

biu_ptr biu_list_iter_next(runtime_ctx *ctx, biu_ptr iterator)
{
    biu_ptr list = NULL;
    biu_ptr pos = NULL;
    if (!list_iterator_parts(ctx, iterator, &list, &pos))
        return NULL;
    const biu_tuple *impl = biu_list_impl_of(ctx, list);
    size_t n = 0, i = 0;
    const biu_int_impl *p = biu_int_impl_of(ctx, pos);
    if (impl == NULL || !biu_list_size_of(ctx, list, &n) || p == NULL || p->size < 0)
    {
        list_error(ctx);
        return NULL;
    }
    for (int32_t k = 0; k < p->size; ++k)
        i |= (uint64_t)p->limbs[k] << (k * GMP_LIMB_BITS);
    if (i >= n)
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr value = impl->value[i];
    biu_ptr nextPos = biu_int_from_u64(ctx, (uint64_t)(i + 1));
    if (nextPos == NULL)
        return NULL;
    object_set_field((biu_object *)iterator, BIU_LIST_ITER_POS_SLOT, nextPos, FIELD_TAG_COMMON);
    return value;
}

// ---- native 包装 ----

static biu_ptr list_method_self(runtime_ctx *ctx, biu_ptr callee)
{
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL || !biu_list_is(ctx, self))
    {
        list_error(ctx);
        return NULL;
    }
    return self;
}

static bool list_args(runtime_ctx *ctx, biu_ptr args, size_t arity, biu_ptr *out)
{
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != arity)
    {
        list_error(ctx);
        return false;
    }
    for (size_t i = 0; i < arity; ++i)
        out[i] = biu_slot_ptr(((biu_tuple *)args)->value[i]);
    return true;
}

static biu_ptr list_push_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 1, v))
        return NULL;
    return biu_list_push(ctx, self, v[0]);
}

static biu_ptr list_pop_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 0, v))
        return NULL;
    return biu_list_pop(ctx, self);
}

static biu_ptr list_insert_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[2];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 2, v))
        return NULL;
    return biu_list_insert(ctx, self, v[0], v[1]);
}

static biu_ptr list_remove_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 1, v))
        return NULL;
    return biu_list_remove(ctx, self, v[0]);
}

static biu_ptr list_splice_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[3];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 3, v))
        return NULL;
    return biu_list_splice(ctx, self, v[0], v[1], v[2]);
}

static biu_ptr list_find_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 1, v))
        return NULL;
    return biu_list_find(ctx, self, v[0]);
}

static biu_ptr list_size_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 0, v))
        return NULL;
    return biu_list_size(ctx, self);
}

static biu_ptr list_iter_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    biu_ptr self = list_method_self(ctx, callee);
    if (self == NULL || !list_args(ctx, args, 0, v))
        return NULL;
    return biu_list_iter(ctx, self);
}

static biu_ptr list_iter_next_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    return biu_list_iter_next(ctx, self);
}

static biu_ptr list_iter_done_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL)
    {
        list_error(ctx);
        return NULL;
    }
    if (biu_list_iter_done(ctx, self))
        return biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE);
    if (ctx->exception != NULL)
        return NULL;
    return biu_builtin_var_at(ctx, BIU_BUILTIN_FALSE);
}

static biu_ptr list_index_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!list_args(ctx, args, 2, v))
        return NULL;
    return biu_list_index(ctx, v[0], v[1]);
}

// ---- prefill ----

static biu_ptr list_prefill(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size < 3)
    {
        list_error(ctx);
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    biu_ptr inst = biu_slot_ptr(a->value[0]);
    biu_ptr cls = biu_slot_ptr(a->value[2]);
    if (inst == NULL || cls == NULL || ((biu_object *)inst)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE ||
        ((biu_object *)inst)->size < BIU_LIST_INSTANCE_MEMBER_COUNT)
    {
        list_error(ctx);
        return NULL;
    }
    biu_ptr elem = NULL;
    if (!list_elem_type(ctx, inst, &elem))
        return NULL;
    (void)elem;
    biu_tuple *impl = createGCTuple(ctx->state, true, BIU_LIST_INITIAL_CAPACITY);
    biu_ptr zero = biu_int_from_u64(ctx, 0);
    if (impl == NULL || zero == NULL)
    {
        if (impl != NULL)
            unpinGCItem(impl);
        list_error(ctx);
        return NULL;
    }
    object_set_field((biu_object *)inst, BIU_LIST_IMPL_SLOT, (biu_ptr)impl, FIELD_TAG_COMMON);
    object_set_field((biu_object *)inst, BIU_LIST_SIZE_SLOT, zero, FIELD_TAG_COMMON);
    unpinGCItem(impl);

    static const int instSlots[8] = {BIU_LIST_PUSH_SLOT, BIU_LIST_POP_SLOT, BIU_LIST_INSERT_SLOT,
                                      BIU_LIST_REMOVE_SLOT, BIU_LIST_SPLICE_SLOT,
                                      BIU_LIST_FIND_SLOT, BIU_LIST_SIZE_METHOD_SLOT,
                                      BIU_LIST_ITER_SLOT};
    static const int classSlots[8] = {BIU_LIST_CLASS_PUSH_SLOT, BIU_LIST_CLASS_POP_SLOT,
                                       BIU_LIST_CLASS_INSERT_SLOT, BIU_LIST_CLASS_REMOVE_SLOT,
                                       BIU_LIST_CLASS_SPLICE_SLOT, BIU_LIST_CLASS_FIND_SLOT,
                                       BIU_LIST_CLASS_SIZE_SLOT, BIU_LIST_CLASS_ITER_SLOT};
    for (size_t i = 0; i < 8; ++i)
    {
        biu_ptr proto = biu_slot_ptr(((biu_object *)cls)->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->type == NULL)
        {
            list_error(ctx);
            return NULL;
        }
        biu_object *fn = createGCObject(ctx->state, false, ((biu_object *)proto)->type, NULL,
                                        BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            list_error(ctx);
            return NULL;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, inst, FIELD_TAG_COMMON);
        object_set_field((biu_object *)inst, instSlots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    return NULL;
}

static biu_ptr list_prefill_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    return list_prefill(ctx, callee, args);
}

// ---- class 构造 ----

biu_object *biu_list_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                  biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                  biu_object *iteratorType, biu_object *typeVarType)
{
    if (state == NULL || classType == NULL || funcType == NULL || intClass == NULL ||
        anyType == NULL || boolType == NULL || iteratorType == NULL || typeVarType == NULL)
        return NULL;
    biu_object *listClass = mk_class_obj(state, classType, "builtin.List", BIU_LIST_CLASS_CAPACITY);
    biu_object *iterClass = mk_class_obj(state, classType, "builtin.List.Iterator",
                                         BIU_LIST_ITER_CLASS_CAPACITY);
    if (listClass == NULL || iterClass == NULL)
        return NULL;
    listClass->type = (biu_ptr)classType;
    iterClass->type = (biu_ptr)classType;

    // Elem spec_desc
    biu_tuple *specDesc = createGCTuple(state, true, BIU_PARAM_STRIDE);
    if (specDesc == NULL)
        return listClass;
    specDesc->value[BIU_PARAM_NAME_OFF] = (biu_ptr)mk_bytes(state, "Elem");
    specDesc->value[BIU_PARAM_TYPE_OFF] = (biu_ptr)anyType;
    specDesc->value[BIU_PARAM_DEFAULT_OFF] =
        (biu_ptr)createGCNative(state, /*pin=*/false, (uintptr_t)list_default_elem);
    object_set_field(listClass, BIU_CLASS_SPEC_DESC_FIELD, (biu_ptr)specDesc, FIELD_TAG_COMMON);
    unpinGCItem(specDesc);

    static const char *const listInstNames[] = {"$impl", "$size", "push", "pop", "insert",
                                                "remove", "splice", "find", "size", "iter"};
    const biu_ptr listInstTypes[10] = {(biu_ptr)anyType, (biu_ptr)intClass, (biu_ptr)anyType,
                                       (biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                       (biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                       (biu_ptr)iteratorType};
    biu_tuple *listMI = mk_member_index(state, listInstNames, listInstTypes, 10);
    object_set_field(listClass, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)listMI, FIELD_TAG_COMMON);
    if (listMI != NULL)
        unpinGCItem(listMI);

    static const char *const listClassNames[] = {"push", "pop", "insert", "remove",
                                                 "splice", "find", "size", "iter"};
    const biu_ptr listClassTypes[8] = {(biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                       (biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                       (biu_ptr)anyType, (biu_ptr)iteratorType};
    biu_tuple *listCMI = mk_member_index(state, listClassNames, listClassTypes, 8);
    object_set_field(listClass, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)listCMI,
                     FIELD_TAG_COMMON);
    if (listCMI != NULL)
        unpinGCItem(listCMI);

    static const char *const iterInstNames[] = {"list", "pos", "next", "done"};
    const biu_ptr iterInstTypes[4] = {(biu_ptr)anyType, (biu_ptr)intClass, (biu_ptr)anyType,
                                      (biu_ptr)boolType};
    biu_tuple *iterMI = mk_member_index(state, iterInstNames, iterInstTypes, 4);
    object_set_field(iterClass, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)iterMI, FIELD_TAG_COMMON);
    if (iterMI != NULL)
        unpinGCItem(iterMI);
    static const char *const iterClassNames[] = {"next", "done"};
    const biu_ptr iterClassTypes[2] = {(biu_ptr)anyType, (biu_ptr)boolType};
    biu_tuple *iterCMI = mk_member_index(state, iterClassNames, iterClassTypes, 2);
    object_set_field(iterClass, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)iterCMI,
                     FIELD_TAG_COMMON);
    if (iterCMI != NULL)
        unpinGCItem(iterCMI);

    // 方法原型（参数 / 返回使用 Any；Elem 由 native 手动校验）
    static const char *const valueName[] = {"value"};
    static const char *const indexName[] = {"index"};
    static const char *const spliceNames[] = {"index", "n", "elements"};
    const biu_ptr valueAny[] = {(biu_ptr)anyType};
    const biu_ptr indexInt[] = {(biu_ptr)intClass};
    const biu_ptr spliceTypes[] = {(biu_ptr)intClass, (biu_ptr)intClass, (biu_ptr)anyType};
    biu_object *protos[8];
    protos[0] = mk_func(state, funcType, NULL, "builtin.List.push", list_push_native, NULL,
                        valueName, valueAny, 1, true);
    protos[1] = mk_func(state, funcType, NULL, "builtin.List.pop", list_pop_native,
                        (biu_ptr)anyType, NULL, NULL, 0, true);
    protos[2] = mk_func(state, funcType, NULL, "builtin.List.insert", list_insert_native, NULL,
                        spliceNames, spliceTypes, 2, true); // 前 2 个参数名 index/value?
    // insert 的参数名是 index/value；spliceNames 的前两项与类型匹配。
    protos[3] = mk_func(state, funcType, NULL, "builtin.List.remove", list_remove_native,
                        (biu_ptr)anyType, indexName, indexInt, 1, true);
    protos[4] = mk_func(state, funcType, NULL, "builtin.List.splice", list_splice_native,
                        (biu_ptr)anyType, spliceNames, spliceTypes, 3, true);
    protos[5] = mk_func(state, funcType, NULL, "builtin.List.find", list_find_native,
                        (biu_ptr)intClass, valueName, valueAny, 1, true);
    protos[6] = mk_func(state, funcType, NULL, "builtin.List.size", list_size_native,
                        (biu_ptr)intClass, NULL, NULL, 0, true);
    protos[7] = mk_func(state, funcType, NULL, "builtin.List.iter", list_iter_native,
                        (biu_ptr)iteratorType, NULL, NULL, 0, true);
    for (size_t i = 0; i < 8; ++i)
    {
        object_set_field(listClass, BIU_CLASS_MEMBERS_BASE + (uint32_t)i, (biu_ptr)protos[i],
                         FIELD_TAG_COMMON);
        if (protos[i] != NULL)
            unpinGCItem(protos[i]);
    }

    // 迭代器 next / done 原型
    biu_object *iterNext = mk_func(state, funcType, NULL, "builtin.List.Iterator.next",
                                   list_iter_next_native, (biu_ptr)anyType, NULL, NULL, 0, true);
    biu_object *iterDone = mk_func(state, funcType, NULL, "builtin.List.Iterator.done",
                                   list_iter_done_native, (biu_ptr)boolType, NULL, NULL, 0, true);
    object_set_field(iterClass, BIU_LIST_ITER_CLASS_NEXT_SLOT, (biu_ptr)iterNext, FIELD_TAG_COMMON);
    object_set_field(iterClass, BIU_LIST_ITER_CLASS_DONE_SLOT, (biu_ptr)iterDone, FIELD_TAG_COMMON);
    if (iterNext != NULL)
        unpinGCItem(iterNext);
    if (iterDone != NULL)
        unpinGCItem(iterDone);

    biu_object *prefill = mk_func(state, funcType, NULL, "builtin.List.__prefill",
                                  list_prefill_native, NULL, NULL, NULL, 0, true);
    object_set_field(listClass, BIU_CLASS_AST_FIELD, (biu_ptr)prefill, FIELD_TAG_COMMON);
    if (prefill != NULL)
        unpinGCItem(prefill);

    // Index 运算符
    biu_object *selfVar = createGCObject(state, true, (biu_ptr)typeVarType, NULL, 1);
    if (selfVar != NULL)
    {
        selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
        const biu_ptr indexTypes[] = {(biu_ptr)selfVar, (biu_ptr)intClass};
        static const char *const indexParamNames[] = {"self", "index"};
        biu_object *fnIndex = mk_func(state, funcType, listClass, "builtin.List.index",
                                      list_index_native, (biu_ptr)anyType, indexParamNames,
                                      indexTypes, 2, true);
        biu_tuple *table = createGCTuple(state, true, BIU_OP_COUNT);
        if (table != NULL && fnIndex != NULL)
        {
            for (int i = 0; i < BIU_OP_COUNT; ++i)
                table->value[i] = NULL;
            biu_tuple *list = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)intClass,
                                         (biu_ptr)fnIndex, true);
            if (list != NULL)
            {
                table->value[BIU_OP_IDX_INDEX] = (biu_ptr)list;
                object_set_field(listClass, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table,
                                 FIELD_TAG_COMMON);
                unpinGCItem(list);
            }
            unpinGCItem(table);
        }
        if (fnIndex != NULL)
            unpinGCItem(fnIndex);
        unpinGCItem(selfVar);
    }

    object_set_field(listClass, BIU_LIST_ITERATOR_CLASS_SLOT, (biu_ptr)iterClass, FIELD_TAG_COMMON);
    unpinGCItem(iterClass);
    return listClass;
}
