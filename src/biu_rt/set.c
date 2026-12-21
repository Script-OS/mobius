#include "set.h"

#include "bigint.h"
#include "builtin_var_enum.h"
#include "exception.h"
#include "hash_map.h"
#include "ops.h"
#include "type_sys.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Set 的 Elem 默认类型参数为 Any（`Set{}` ≡ `Set{Any}`）。
static biu_ptr set_default_any(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    (void)args;
    return biu_builtin_var_at(ctx, BIU_BUILTIN_ANY);
}

static void set_error(runtime_ctx *ctx)
{
    biu_exception_set_legacy(ctx);
}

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

// ---- 类型 / Hashable ----

biu_ptr biu_set_class(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr cls = biu_builtin_var_at(ctx, BIU_BUILTIN_SET);
    if (cls == NULL || ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return cls;
}

bool biu_set_is(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL || obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)obj)->extendType != 0)
        return false;
    biu_ptr cls = biu_set_class(ctx);
    if (cls == NULL)
        return false;
    return biu_class_of(biu_self_type_of(obj)) == (biu_object *)cls;
}

biu_object *biu_set_impl_of(runtime_ctx *ctx, biu_ptr set)
{
    if (!biu_set_is(ctx, set))
    {
        set_error(ctx);
        return NULL;
    }
    biu_ptr impl = biu_slot_ptr(((biu_object *)set)->body[BIU_SET_IMPL_SLOT]);
    if (impl == NULL || ((biu_object *)impl)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)impl)->extendType != BIU_HASH_MAP_EXTEND_TYPE)
    {
        set_error(ctx);
        return NULL;
    }
    return (biu_object *)impl;
}

// 从 Set{Elem} 实例 type_spec 取唯一实参。
static bool set_param_type(runtime_ctx *ctx, biu_ptr set, biu_ptr *elemType)
{
    if (ctx == NULL || set == NULL || ((biu_object *)set)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_ptr cls = biu_set_class(ctx);
    biu_object *inst = (biu_object *)set;
    if (cls == NULL || inst->type == NULL || ((biu_object *)inst->type)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)inst->type)->extendType != BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        set_error(ctx);
        return false;
    }
    biu_object *spec = (biu_object *)inst->type;
    biu_ptr raw = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_RAW_FIELD]);
    biu_ptr layersPtr = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    if (raw != cls || layersPtr == NULL || ((biu_object *)layersPtr)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)layersPtr)->size != 1)
    {
        set_error(ctx);
        return false;
    }
    biu_ptr layerPtr = ((biu_tuple *)layersPtr)->value[0];
    if (layerPtr == NULL || ((biu_object *)layerPtr)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)layerPtr)->size != 1)
    {
        set_error(ctx);
        return false;
    }
    *elemType = ((biu_tuple *)layerPtr)->value[0];
    return true;
}

// Hash 协议：返回低 32 位；失败置错。Hash 自身的返回值必须是 builtin.Int。
static bool set_hash_key(runtime_ctx *ctx, biu_ptr key, uint32_t *out)
{
    if (ctx == NULL || out == NULL || key == NULL)
    {
        set_error(ctx);
        return false;
    }
    const biu_ptr prior = ctx->exception;
    biu_ptr hash = biu_call_op_at(ctx, BIU_OP_IDX_HASH, key, NULL);
    if (hash == NULL || ctx->exception != prior)
    {
        set_error(ctx);
        return false;
    }
    const biu_int_impl *impl = biu_int_impl_of(ctx, hash);
    if (impl == NULL)
    {
        set_error(ctx);
        return false;
    }
    uint32_t h = 0;
    if (impl->size > 0)
        h = (uint32_t)impl->limbs[0];
    *out = h;
    return true;
}

static bool set_key_hashable(runtime_ctx *ctx, biu_ptr key)
{
    uint32_t h = 0;
    return set_hash_key(ctx, key, &h);
}

// 通用相等性：identity → Compare EQ；Compare 不可用/失败 → identity 结果。
static bool set_equal(runtime_ctx *ctx, biu_ptr a, biu_ptr b, bool *out)
{
    if (out == NULL)
        return false;
    if (a == b)
    {
        *out = true;
        return true;
    }
    if (a == NULL || b == NULL)
    {
        *out = false;
        return true;
    }
    const biu_ptr prior = ctx->exception;
    biu_ptr eqSymbol = biu_op_symbol_at(ctx, BIU_OP_POS_EQ);
    if (eqSymbol == NULL)
    {
        ctx->exception = prior;
        *out = false;
        return true; // 无 Compare 协议 → identity
    }
    biu_ptr result = biu_compare(ctx, eqSymbol, a, b);
    if (ctx->exception != prior)
    {
        ctx->exception = prior; // Compare 不可用/失败 → identity
        *out = false;
        return true;
    }
    *out = result != NULL && result == biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE);
    return true;
}

static biu_ptr set_hash_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 1)
    {
        set_error(ctx);
        return NULL;
    }
    biu_ptr key = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    uint32_t h = 0;
    if (!set_hash_key(ctx, key, &h))
        return NULL;
    return (biu_ptr)(uintptr_t)h;
}

static biu_ptr set_eq_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 2)
    {
        set_error(ctx);
        return NULL;
    }
    biu_ptr a = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    biu_ptr b = biu_slot_ptr(((biu_tuple *)args)->value[1]);
    bool eq = false;
    if (!set_equal(ctx, a, b, &eq))
        return NULL;
    return eq ? (biu_ptr)(uintptr_t)1 : NULL;
}

// ---- 操作 ----

static bool set_elem_type_ok(runtime_ctx *ctx, biu_ptr set, biu_ptr elem)
{
    biu_ptr elemType = NULL;
    if (!set_param_type(ctx, set, &elemType))
        return false;
    if (!biu_obj_is_type(ctx, elem, elemType))
    {
        set_error(ctx);
        return false;
    }
    return true;
}

biu_ptr biu_set_insert(runtime_ctx *ctx, biu_ptr set, biu_ptr elem)
{
    biu_object *impl = biu_set_impl_of(ctx, set);
    if (impl == NULL || !set_elem_type_ok(ctx, set, elem) || !set_key_hashable(ctx, elem))
        return NULL;
    const biu_ptr prior = ctx->exception;
    bool exists = biu_hash_map_contains(ctx, impl, elem);
    if (ctx->exception != prior)
    {
        set_error(ctx);
        return NULL;
    }
    if (exists)
    {
        set_error(ctx); // 重复元素是错误，不改写
        return NULL;
    }
    if (!biu_hash_map_set(ctx, impl, elem, elem))
    {
        set_error(ctx);
        return NULL;
    }
    if (ctx->exception != prior)
        return NULL;
    return NULL;
}

biu_ptr biu_set_remove(runtime_ctx *ctx, biu_ptr set, biu_ptr elem)
{
    biu_object *impl = biu_set_impl_of(ctx, set);
    if (impl == NULL || !set_elem_type_ok(ctx, set, elem) || !set_key_hashable(ctx, elem))
        return NULL;
    const biu_ptr prior = ctx->exception;
    bool exists = biu_hash_map_contains(ctx, impl, elem);
    if (ctx->exception != prior)
    {
        set_error(ctx);
        return NULL;
    }
    if (!exists)
        return NULL; // 缺失元素：None，不置错
    biu_ptr value = biu_hash_map_get(ctx, impl, elem);
    if (ctx->exception != prior)
    {
        set_error(ctx);
        return NULL;
    }
    if (!biu_hash_map_remove(ctx, impl, elem))
    {
        set_error(ctx);
        return NULL;
    }
    if (ctx->exception != prior)
        return NULL;
    return value;
}

biu_ptr biu_set_size(runtime_ctx *ctx, biu_ptr set)
{
    biu_object *impl = biu_set_impl_of(ctx, set);
    if (impl == NULL)
        return NULL;
    return biu_int_from_u64(ctx, (uint64_t)biu_hash_map_size(impl));
}

biu_ptr biu_set_has(runtime_ctx *ctx, biu_ptr set, biu_ptr elem)
{
    biu_object *impl = biu_set_impl_of(ctx, set);
    if (impl == NULL || !set_elem_type_ok(ctx, set, elem) || !set_key_hashable(ctx, elem))
        return NULL;
    const biu_ptr prior = ctx->exception;
    bool exists = biu_hash_map_contains(ctx, impl, elem);
    if (ctx->exception != prior)
    {
        set_error(ctx);
        return NULL;
    }
    return biu_builtin_var_at(ctx, exists ? BIU_BUILTIN_TRUE : BIU_BUILTIN_FALSE);
}

biu_ptr biu_set_find(runtime_ctx *ctx, biu_ptr set, biu_ptr value)
{
    biu_object *impl = biu_set_impl_of(ctx, set);
    if (impl == NULL)
        return NULL;
    for (size_t idx = biu_hash_map_first(impl); idx != BIU_HASH_MAP_NPOS;
         idx = biu_hash_map_next(impl, idx))
    {
        biu_ptr stored = biu_hash_map_value_at(impl, idx);
        bool eq = false;
        if (!set_equal(ctx, stored, value, &eq))
            return NULL;
        if (eq)
            return biu_hash_map_key_at(impl, idx);
    }
    return NULL;
}

biu_ptr biu_set_new(runtime_ctx *ctx, biu_ptr elemType)
{
    biu_ptr cls = biu_set_class(ctx);
    if (cls == NULL)
    {
        set_error(ctx);
        return NULL;
    }
    biu_tuple *args = createGCTuple(ctx->state, true, 1);
    if (args == NULL)
    {
        set_error(ctx);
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

// ---- 迭代器 ----

static bool set_iterator_parts(runtime_ctx *ctx, biu_ptr iterator, biu_ptr *set, biu_ptr *pos)
{
    if (ctx == NULL || iterator == NULL || ((biu_object *)iterator)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)iterator)->extendType != 0 ||
        ((biu_object *)iterator)->size <= BIU_SET_ITER_POS_SLOT)
    {
        set_error(ctx);
        return false;
    }
    *set = biu_slot_ptr(((biu_object *)iterator)->body[BIU_SET_ITER_SET_SLOT]);
    *pos = biu_slot_ptr(((biu_object *)iterator)->body[BIU_SET_ITER_POS_SLOT]);
    if (biu_set_impl_of(ctx, *set) == NULL || *pos == NULL)
        return false;
    return true;
}

static bool set_pos_value(runtime_ctx *ctx, biu_ptr pos, int64_t *out)
{
    const biu_int_impl *p = biu_int_impl_of(ctx, pos);
    if (p == NULL)
        return false;
    if (p->size < 0)
    {
        *out = -1;
        return true;
    }
    if (p->size == 0)
    {
        *out = 0;
        return true;
    }
    if (p->size > 1)
    {
        set_error(ctx);
        return false;
    }
    *out = (int64_t)p->limbs[0];
    return true;
}

biu_ptr biu_set_iter(runtime_ctx *ctx, biu_ptr set)
{
    biu_object *impl = biu_set_impl_of(ctx, set);
    if (impl == NULL)
        return NULL;
    biu_ptr cls = biu_set_class(ctx);
    biu_ptr iterCls = cls != NULL ? biu_slot_ptr(((biu_object *)cls)->body[BIU_SET_ITERATOR_CLASS_SLOT]) : NULL;
    if (iterCls == NULL)
    {
        set_error(ctx);
        return NULL;
    }
    biu_object *iter = createGCObject(ctx->state, true, iterCls, NULL,
                                      BIU_SET_ITER_INSTANCE_MEMBER_COUNT);
    if (iter == NULL)
    {
        set_error(ctx);
        return NULL;
    }
    size_t first = biu_hash_map_first(impl);
    biu_ptr pos = biu_int_from_i64(ctx, first == BIU_HASH_MAP_NPOS ? -1 : (int64_t)first);
    if (pos == NULL)
    {
        unpinGCItem(iter);
        return NULL;
    }
    object_set_field(iter, BIU_SET_ITER_SET_SLOT, set, FIELD_TAG_COMMON);
    object_set_field(iter, BIU_SET_ITER_POS_SLOT, pos, FIELD_TAG_COMMON);
    static const int instSlots[2] = {BIU_SET_ITER_NEXT_SLOT, BIU_SET_ITER_DONE_SLOT};
    static const int classSlots[2] = {BIU_SET_ITER_CLASS_NEXT_SLOT, BIU_SET_ITER_CLASS_DONE_SLOT};
    for (size_t i = 0; i < 2; ++i)
    {
        biu_ptr proto = biu_slot_ptr(((biu_object *)iterCls)->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->type == NULL)
        {
            unpinGCItem(iter);
            set_error(ctx);
            return NULL;
        }
        biu_object *fn = createGCObject(ctx->state, false, ((biu_object *)proto)->type, NULL,
                                        BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            unpinGCItem(iter);
            set_error(ctx);
            return NULL;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)iter, FIELD_TAG_COMMON);
        object_set_field(iter, instSlots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    unpinGCItem(iter);
    return (biu_ptr)iter;
}

bool biu_set_iter_done(runtime_ctx *ctx, biu_ptr iterator)
{
    biu_ptr set = NULL, pos = NULL;
    if (!set_iterator_parts(ctx, iterator, &set, &pos))
        return false;
    int64_t p = 0;
    if (!set_pos_value(ctx, pos, &p))
        return false;
    return p < 0;
}

biu_ptr biu_set_iter_next(runtime_ctx *ctx, biu_ptr iterator)
{
    biu_ptr set = NULL, pos = NULL;
    if (!set_iterator_parts(ctx, iterator, &set, &pos))
        return NULL;
    biu_object *impl = biu_set_impl_of(ctx, set);
    int64_t p = 0;
    if (impl == NULL || !set_pos_value(ctx, pos, &p) || p < 0)
    {
        set_error(ctx);
        return NULL;
    }
    size_t idx = (size_t)p;
    biu_ptr key = biu_hash_map_key_at(impl, idx);
    size_t next = biu_hash_map_next(impl, idx);
    biu_ptr nextPos = biu_int_from_i64(ctx, next == BIU_HASH_MAP_NPOS ? -1 : (int64_t)next);
    if (key == NULL || nextPos == NULL)
    {
        set_error(ctx);
        return NULL;
    }
    object_set_field((biu_object *)iterator, BIU_SET_ITER_POS_SLOT, nextPos, FIELD_TAG_COMMON);
    return key;
}

// ---- 方法封装 ----

static bool set_args(runtime_ctx *ctx, biu_ptr args, size_t arity, biu_ptr *out)
{
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != arity)
    {
        set_error(ctx);
        return false;
    }
    for (size_t i = 0; i < arity; ++i)
        out[i] = biu_slot_ptr(((biu_tuple *)args)->value[i]);
    return true;
}

static biu_ptr set_method_self(runtime_ctx *ctx, biu_ptr callee)
{
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL || !biu_set_is(ctx, self))
    {
        set_error(ctx);
        return NULL;
    }
    return self;
}

static biu_ptr set_insert_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = set_method_self(ctx, callee);
    if (self == NULL || !set_args(ctx, args, 1, v))
        return NULL;
    return biu_set_insert(ctx, self, v[0]);
}

static biu_ptr set_remove_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = set_method_self(ctx, callee);
    if (self == NULL || !set_args(ctx, args, 1, v))
        return NULL;
    return biu_set_remove(ctx, self, v[0]);
}

static biu_ptr set_size_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    biu_ptr self = set_method_self(ctx, callee);
    if (self == NULL || !set_args(ctx, args, 0, v))
        return NULL;
    return biu_set_size(ctx, self);
}

static biu_ptr set_has_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = set_method_self(ctx, callee);
    if (self == NULL || !set_args(ctx, args, 1, v))
        return NULL;
    return biu_set_has(ctx, self, v[0]);
}

static biu_ptr set_find_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = set_method_self(ctx, callee);
    if (self == NULL || !set_args(ctx, args, 1, v))
        return NULL;
    return biu_set_find(ctx, self, v[0]);
}

static biu_ptr set_iter_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    biu_ptr self = set_method_self(ctx, callee);
    if (self == NULL || !set_args(ctx, args, 0, v))
        return NULL;
    return biu_set_iter(ctx, self);
}

static biu_ptr set_iter_next_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL)
    {
        set_error(ctx);
        return NULL;
    }
    return biu_set_iter_next(ctx, self);
}

static biu_ptr set_iter_done_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL)
    {
        set_error(ctx);
        return NULL;
    }
    if (biu_set_iter_done(ctx, self))
        return biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE);
    if (ctx->exception != NULL)
        return NULL;
    return biu_builtin_var_at(ctx, BIU_BUILTIN_FALSE);
}

// ---- 集合运算符 ----

// 按插入顺序扫描 set 的 key。
static biu_ptr set_has_checked(runtime_ctx *ctx, biu_ptr set, biu_ptr elem, bool *error)
{
    const biu_ptr prior = ctx->exception;
    biu_ptr h = biu_set_has(ctx, set, elem);
    if (ctx->exception != prior || h == NULL)
    {
        *error = true;
        return NULL;
    }
    return h;
}

static bool set_insert_checked(runtime_ctx *ctx, biu_ptr set, biu_ptr elem)
{
    const biu_ptr prior = ctx->exception;
    (void)biu_set_insert(ctx, set, elem);
    return ctx->exception == prior;
}

static bool set_op_contains(runtime_ctx *ctx, biu_ptr set, biu_ptr elem, bool *out)
{
    bool error = false;
    biu_ptr h = set_has_checked(ctx, set, elem, &error);
    if (error)
        return false;
    *out = h == biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE);
    return true;
}

static biu_ptr set_op_apply(runtime_ctx *ctx, biu_ptr args, int kind)
{
    if (ctx == NULL || ctx->exception != NULL)
        return NULL;
    biu_ptr v[2];
    if (!set_args(ctx, args, 2, v))
        return NULL;
    if (!biu_set_is(ctx, v[0]) || !biu_set_is(ctx, v[1]))
    {
        set_error(ctx);
        return NULL;
    }
    biu_ptr leftElem = NULL, rightElem = NULL;
    if (!set_param_type(ctx, v[0], &leftElem) || !set_param_type(ctx, v[1], &rightElem))
        return NULL;
    if (leftElem != rightElem)
    {
        set_error(ctx); // 两操作数必须是相同 Set{T}
        return NULL;
    }
    biu_object *leftImpl = biu_set_impl_of(ctx, v[0]);
    biu_object *rightImpl = biu_set_impl_of(ctx, v[1]);
    if (leftImpl == NULL || rightImpl == NULL)
        return NULL;

    biu_ptr result = biu_set_new(ctx, leftElem);
    if (result == NULL)
        return NULL;
    pinGCItem(ctx->state, result);

    // 0 = intersection, 1 = union, 2 = symmetric difference, 3 = difference
    bool ok = true;
    for (size_t idx = biu_hash_map_first(leftImpl); idx != BIU_HASH_MAP_NPOS && ok;
         idx = biu_hash_map_next(leftImpl, idx))
    {
        biu_ptr elem = biu_hash_map_key_at(leftImpl, idx);
        bool inRight = false;
        bool inLeft = false;
        if (!set_op_contains(ctx, v[1], elem, &inRight))
        {
            ok = false;
            break;
        }
        switch (kind)
        {
        case 0: // intersection
            if (inRight)
                ok = set_insert_checked(ctx, result, elem);
            break;
        case 1: // union: keep all left elements
            ok = set_insert_checked(ctx, result, elem);
            break;
        case 2: // symmetric difference: left-only first
            if (!inRight)
                ok = set_insert_checked(ctx, result, elem);
            break;
        case 3: // difference: left-only
            if (!inRight)
                ok = set_insert_checked(ctx, result, elem);
            break;
        default:
            ok = false;
            break;
        }
        (void)inLeft;
    }
    if (ok && kind != 0 && kind != 3)
    {
        // union 追加右独有；对称差追加右独有。交集/差集只取左。
        for (size_t idx = biu_hash_map_first(rightImpl); idx != BIU_HASH_MAP_NPOS && ok;
             idx = biu_hash_map_next(rightImpl, idx))
        {
            biu_ptr elem = biu_hash_map_key_at(rightImpl, idx);
            bool inLeft = false;
            if (!set_op_contains(ctx, v[0], elem, &inLeft))
            {
                ok = false;
                break;
            }
            if (!inLeft)
                ok = set_insert_checked(ctx, result, elem);
        }
    }
    if (!ok)
    {
        unpinGCItem(result);
        return NULL;
    }
    unpinGCItem(result);
    return result;
}

static biu_ptr set_op_sub_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    return set_op_apply(ctx, args, 3);
}

static biu_ptr set_op_bit_and_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    return set_op_apply(ctx, args, 0);
}

static biu_ptr set_op_bit_or_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    return set_op_apply(ctx, args, 1);
}

static biu_ptr set_op_bit_xor_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    return set_op_apply(ctx, args, 2);
}

// ---- prefill / class ----

static biu_ptr set_prefill(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size < 3)
    {
        set_error(ctx);
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    biu_ptr inst = biu_slot_ptr(a->value[0]);
    biu_ptr cls = biu_slot_ptr(a->value[2]);
    if (inst == NULL || cls == NULL || ((biu_object *)inst)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE ||
        ((biu_object *)inst)->size < BIU_SET_INSTANCE_MEMBER_COUNT)
    {
        set_error(ctx);
        return NULL;
    }
    biu_ptr elemType = NULL;
    if (!set_param_type(ctx, (biu_ptr)inst, &elemType))
        return NULL;
    (void)elemType;
    biu_object *impl = biu_hash_map_create(ctx, /*pin=*/false, 0, set_hash_native, set_eq_native);
    if (impl == NULL)
    {
        set_error(ctx);
        return NULL;
    }
    object_set_field((biu_object *)inst, BIU_SET_IMPL_SLOT, (biu_ptr)impl, FIELD_TAG_COMMON);

    static const int instSlots[6] = {BIU_SET_INSERT_SLOT, BIU_SET_REMOVE_SLOT,
                                     BIU_SET_SIZE_METHOD_SLOT, BIU_SET_HAS_SLOT,
                                     BIU_SET_FIND_SLOT, BIU_SET_ITER_SLOT};
    static const int classSlots[6] = {BIU_SET_CLASS_INSERT_SLOT, BIU_SET_CLASS_REMOVE_SLOT,
                                      BIU_SET_CLASS_SIZE_SLOT, BIU_SET_CLASS_HAS_SLOT,
                                      BIU_SET_CLASS_FIND_SLOT, BIU_SET_CLASS_ITER_SLOT};
    for (size_t i = 0; i < 6; ++i)
    {
        biu_ptr proto = biu_slot_ptr(((biu_object *)cls)->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->type == NULL)
        {
            set_error(ctx);
            return NULL;
        }
        biu_object *fn = createGCObject(ctx->state, false, ((biu_object *)proto)->type, NULL,
                                        BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            set_error(ctx);
            return NULL;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, inst, FIELD_TAG_COMMON);
        object_set_field((biu_object *)inst, instSlots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    return NULL;
}

static biu_ptr set_prefill_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    return set_prefill(ctx, callee, args);
}

biu_object *biu_set_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                 biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                 biu_object *iteratorType, biu_object *typeVarType)
{
    if (state == NULL || classType == NULL || funcType == NULL || intClass == NULL ||
        anyType == NULL || boolType == NULL || iteratorType == NULL || typeVarType == NULL)
        return NULL;
    biu_object *setClass = mk_class_obj(state, classType, "builtin.Set", BIU_SET_CLASS_CAPACITY);
    biu_object *iterClass = mk_class_obj(state, classType, "builtin.Set.Iterator",
                                         BIU_SET_ITER_CLASS_CAPACITY);
    if (setClass == NULL || iterClass == NULL)
        return NULL;
    setClass->type = (biu_ptr)classType;
    iterClass->type = (biu_ptr)classType;

    // Elem spec_desc：一个类型参数，默认 Any（Set{} ≡ Set{Any}）。
    biu_tuple *specDesc = createGCTuple(state, true, BIU_PARAM_STRIDE);
    if (specDesc == NULL)
        return setClass;
    specDesc->value[BIU_PARAM_NAME_OFF] = (biu_ptr)mk_bytes(state, "Elem");
    specDesc->value[BIU_PARAM_TYPE_OFF] = (biu_ptr)anyType;
    biu_native *anyDefault = createGCNative(state, /*pin=*/false, (uintptr_t)set_default_any);
    specDesc->value[BIU_PARAM_DEFAULT_OFF] = (biu_ptr)anyDefault;
    object_set_field(setClass, BIU_CLASS_SPEC_DESC_FIELD, (biu_ptr)specDesc, FIELD_TAG_COMMON);
    unpinGCItem(specDesc);

    static const char *const instNames[] = {"$impl", "insert", "remove", "size", "has", "find", "iter"};
    const biu_ptr instTypes[7] = {(biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                  (biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                  (biu_ptr)iteratorType};
    biu_tuple *setMI = mk_member_index(state, instNames, instTypes, 7);
    object_set_field(setClass, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)setMI, FIELD_TAG_COMMON);
    if (setMI != NULL)
        unpinGCItem(setMI);

    static const char *const classNames[] = {"insert", "remove", "size", "has", "find", "iter"};
    const biu_ptr classTypes[6] = {(biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                   (biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)iteratorType};
    biu_tuple *setCMI = mk_member_index(state, classNames, classTypes, 6);
    object_set_field(setClass, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)setCMI,
                     FIELD_TAG_COMMON);
    if (setCMI != NULL)
        unpinGCItem(setCMI);

    static const char *const iterNames[] = {"set", "pos", "next", "done"};
    const biu_ptr iterTypes[4] = {(biu_ptr)anyType, (biu_ptr)intClass, (biu_ptr)anyType,
                                  (biu_ptr)boolType};
    biu_tuple *iterMI = mk_member_index(state, iterNames, iterTypes, 4);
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

    static const char *const elemName[] = {"elem"};
    static const char *const valueName[] = {"value"};
    const biu_ptr elemAny[] = {(biu_ptr)anyType};
    biu_object *protos[6];
    protos[0] = mk_func(state, funcType, NULL, "builtin.Set.insert", set_insert_native, NULL,
                        elemName, elemAny, 1, true);
    protos[1] = mk_func(state, funcType, NULL, "builtin.Set.remove", set_remove_native,
                        (biu_ptr)anyType, elemName, elemAny, 1, true);
    protos[2] = mk_func(state, funcType, NULL, "builtin.Set.size", set_size_native,
                        (biu_ptr)intClass, NULL, NULL, 0, true);
    protos[3] = mk_func(state, funcType, NULL, "builtin.Set.has", set_has_native,
                        (biu_ptr)boolType, elemName, elemAny, 1, true);
    protos[4] = mk_func(state, funcType, NULL, "builtin.Set.find", set_find_native,
                        (biu_ptr)anyType, valueName, elemAny, 1, true);
    protos[5] = mk_func(state, funcType, NULL, "builtin.Set.iter", set_iter_native,
                        (biu_ptr)iteratorType, NULL, NULL, 0, true);
    for (size_t i = 0; i < 6; ++i)
    {
        object_set_field(setClass, BIU_CLASS_MEMBERS_BASE + (uint32_t)i, (biu_ptr)protos[i],
                         FIELD_TAG_COMMON);
        if (protos[i] != NULL)
            unpinGCItem(protos[i]);
    }

    biu_object *iterNext = mk_func(state, funcType, NULL, "builtin.Set.Iterator.next",
                                   set_iter_next_native, (biu_ptr)anyType, NULL, NULL, 0, true);
    biu_object *iterDone = mk_func(state, funcType, NULL, "builtin.Set.Iterator.done",
                                   set_iter_done_native, (biu_ptr)boolType, NULL, NULL, 0, true);
    object_set_field(iterClass, BIU_SET_ITER_CLASS_NEXT_SLOT, (biu_ptr)iterNext, FIELD_TAG_COMMON);
    object_set_field(iterClass, BIU_SET_ITER_CLASS_DONE_SLOT, (biu_ptr)iterDone, FIELD_TAG_COMMON);
    if (iterNext != NULL)
        unpinGCItem(iterNext);
    if (iterDone != NULL)
        unpinGCItem(iterDone);

    biu_object *prefill = mk_func(state, funcType, NULL, "builtin.Set.__prefill",
                                  set_prefill_native, NULL, NULL, NULL, 0, true);
    object_set_field(setClass, BIU_CLASS_AST_FIELD, (biu_ptr)prefill, FIELD_TAG_COMMON);
    if (prefill != NULL)
        unpinGCItem(prefill);

    object_set_field(setClass, BIU_SET_ITERATOR_CLASS_SLOT, (biu_ptr)iterClass, FIELD_TAG_COMMON);
    unpinGCItem(iterClass);

    // 集合运算符：Sub / BitAnd / BitXor / BitOr。Self 在分派中落到 Set 家族；
    // 集合运算函数入口再校验两侧 Elem 相同并返回左 Elem 的新 Set。
    biu_object *selfVar = createGCObject(state, true, (biu_ptr)typeVarType, NULL, 1);
    if (selfVar != NULL)
    {
        selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
        biu_tuple *opTable = createGCTuple(state, true, BIU_OP_COUNT);
        if (opTable != NULL)
        {
            for (int i = 0; i < BIU_OP_COUNT; ++i)
                opTable->value[i] = NULL;
            struct SetOpDef
            {
                int index;
                const char *name;
                BIU_FN fn;
            };
            static const struct SetOpDef defs[4] = {
                {BIU_OP_IDX_SUB, "sub", set_op_sub_native},
                {BIU_OP_IDX_BIT_AND, "bitAnd", set_op_bit_and_native},
                {BIU_OP_IDX_BIT_XOR, "bitXor", set_op_bit_xor_native},
                {BIU_OP_IDX_BIT_OR, "bitOr", set_op_bit_or_native},
            };
            static const char *const paramNames[2] = {"left", "right"};
            const biu_ptr paramTypes[2] = {(biu_ptr)selfVar, (biu_ptr)selfVar};
            for (size_t i = 0; i < 4; ++i)
            {
                char fullName[64];
                snprintf(fullName, sizeof(fullName), "builtin.Set.%s", defs[i].name);
                biu_object *fn = mk_func(state, funcType, setClass, fullName,
                                         defs[i].fn, (biu_ptr)selfVar, paramNames,
                                         paramTypes, 2, true);
                if (fn == NULL)
                    continue;
                biu_tuple *list = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)selfVar,
                                             (biu_ptr)fn, true);
                if (list != NULL)
                {
                    opTable->value[defs[i].index] = (biu_ptr)list;
                    unpinGCItem(list);
                }
                unpinGCItem(fn);
            }
            object_set_field(setClass, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)opTable,
                             FIELD_TAG_COMMON);
            unpinGCItem(opTable);
        }
        unpinGCItem(selfVar);
    }
    return setClass;
}
