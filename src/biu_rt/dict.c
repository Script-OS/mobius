#include "exception.h"
// builtin.Dict —— 泛型键值容器（docs/runtime/dict.md）。

#include "dict.h"

#include "bigint.h"
#include "builtin_var_enum.h"
#include "ops.h"
#include "type_sys.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>


// Dict 的 Key / Value 默认类型参数均为 Any（`Dict{}` ≡ `Dict{Any, Any}`）。
static biu_ptr dict_default_any(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    (void)args;
    return biu_builtin_var_at(ctx, BIU_BUILTIN_ANY);
}

static void dict_error(runtime_ctx *ctx)
{
    biu_exception_set_legacy(ctx);
}

// ---- 小工具（与 list.c 同款构造 helpers）----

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

biu_ptr biu_dict_class(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return NULL;
    biu_ptr cls = biu_builtin_var_at(ctx, BIU_BUILTIN_DICT);
    if (cls == NULL || ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return cls;
}

bool biu_dict_is(runtime_ctx *ctx, biu_ptr obj)
{
    if (ctx == NULL || obj == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)obj)->extendType != 0)
        return false;
    biu_ptr cls = biu_dict_class(ctx);
    if (cls == NULL)
        return false;
    return biu_class_of(biu_self_type_of(obj)) == (biu_object *)cls;
}

biu_object *biu_dict_impl_of(runtime_ctx *ctx, biu_ptr dict)
{
    if (!biu_dict_is(ctx, dict))
    {
        dict_error(ctx);
        return NULL;
    }
    biu_ptr impl = biu_slot_ptr(((biu_object *)dict)->body[BIU_DICT_IMPL_SLOT]);
    if (impl == NULL || ((biu_object *)impl)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)impl)->extendType != BIU_HASH_MAP_EXTEND_TYPE)
    {
        dict_error(ctx);
        return NULL;
    }
    return (biu_object *)impl;
}

// 从 Dict{Key,Value} 实例 type_spec 取两个实参。
static bool dict_param_types(runtime_ctx *ctx, biu_ptr dict, biu_ptr *keyType, biu_ptr *valueType)
{
    if (ctx == NULL || dict == NULL || ((biu_object *)dict)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_ptr cls = biu_dict_class(ctx);
    biu_object *inst = (biu_object *)dict;
    if (cls == NULL || inst->type == NULL || ((biu_object *)inst->type)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)inst->type)->extendType != BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        dict_error(ctx);
        return false;
    }
    biu_object *spec = (biu_object *)inst->type;
    biu_ptr raw = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_RAW_FIELD]);
    biu_ptr layersPtr = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    if (raw != cls || layersPtr == NULL || ((biu_object *)layersPtr)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)layersPtr)->size != 1)
    {
        dict_error(ctx);
        return false;
    }
    biu_ptr layerPtr = ((biu_tuple *)layersPtr)->value[0];
    if (layerPtr == NULL || ((biu_object *)layerPtr)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)layerPtr)->size != 2)
    {
        dict_error(ctx);
        return false;
    }
    *keyType = ((biu_tuple *)layerPtr)->value[0];
    *valueType = ((biu_tuple *)layerPtr)->value[1];
    return true;
}

// Hash 协议：返回低 32 位；失败置错。Hash 自身的返回值必须是 builtin.Int。
static bool dict_hash_key(runtime_ctx *ctx, biu_ptr key, uint32_t *out)
{
    if (ctx == NULL || out == NULL || key == NULL)
    {
        dict_error(ctx);
        return false;
    }
    const biu_ptr prior = ctx->exception;
    biu_ptr hash = biu_call_op_at(ctx, BIU_OP_IDX_HASH, key, NULL);
    if (hash == NULL || ctx->exception != prior)
    {
        dict_error(ctx);
        return false;
    }
    const biu_int_impl *impl = biu_int_impl_of(ctx, hash);
    if (impl == NULL)
    {
        dict_error(ctx);
        return false;
    }
    uint32_t h = 0;
    if (impl->size > 0)
        h = (uint32_t)impl->limbs[0];
    *out = h;
    return true;
}

static bool dict_key_hashable(runtime_ctx *ctx, biu_ptr key)
{
    uint32_t h = 0;
    return dict_hash_key(ctx, key, &h);
}

static bool dict_key_type_ok(runtime_ctx *ctx, biu_ptr dict, biu_ptr key)
{
    biu_ptr keyType = NULL, valueType = NULL;
    if (!dict_param_types(ctx, dict, &keyType, &valueType))
        return false;
    (void)valueType;
    if (!biu_obj_is_type(ctx, key, keyType))
    {
        dict_error(ctx);
        return false;
    }
    return true;
}

static bool dict_value_type_ok(runtime_ctx *ctx, biu_ptr dict, biu_ptr value)
{
    biu_ptr keyType = NULL, valueType = NULL;
    if (!dict_param_types(ctx, dict, &keyType, &valueType))
        return false;
    (void)keyType;
    if (!biu_obj_is_type(ctx, value, valueType))
    {
        dict_error(ctx);
        return false;
    }
    return true;
}

// hash_map hashFn：args=(key,)；返回低 32 位（NULL 代表 0）。失败时返回 NULL + error。
static biu_ptr dict_hash_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 1)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_ptr key = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    uint32_t h = 0;
    if (!dict_hash_key(ctx, key, &h))
        return NULL;
    return (biu_ptr)(uintptr_t)h;
}

// 通用相等性：identity → Compare EQ；Compare 不可用/失败 → identity 结果。
static bool dict_equal(runtime_ctx *ctx, biu_ptr a, biu_ptr b, bool *out)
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

// eqFn：args=(stored,search)；非 NULL = 相等。
static biu_ptr dict_eq_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 2)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_ptr a = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    biu_ptr b = biu_slot_ptr(((biu_tuple *)args)->value[1]);
    bool eq = false;
    if (!dict_equal(ctx, a, b, &eq))
        return NULL;
    return eq ? (biu_ptr)(uintptr_t)1 : NULL;
}

// ---- 方法 / 预填充 ----

static bool dict_args(runtime_ctx *ctx, biu_ptr args, size_t arity, biu_ptr *out)
{
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != arity)
    {
        dict_error(ctx);
        return false;
    }
    for (size_t i = 0; i < arity; ++i)
        out[i] = biu_slot_ptr(((biu_tuple *)args)->value[i]);
    return true;
}

static biu_ptr dict_method_self(runtime_ctx *ctx, biu_ptr callee)
{
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL || !biu_dict_is(ctx, self))
    {
        dict_error(ctx);
        return NULL;
    }
    return self;
}

biu_ptr biu_dict_insert(runtime_ctx *ctx, biu_ptr dict, biu_ptr key, biu_ptr value)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL || !dict_key_type_ok(ctx, dict, key) || !dict_key_hashable(ctx, key) ||
        !dict_value_type_ok(ctx, dict, value))
        return NULL;
    const biu_ptr prior = ctx->exception;
    bool exists = biu_hash_map_contains(ctx, impl, key);
    if (ctx->exception != prior)
    {
        dict_error(ctx);
        return NULL;
    }
    if (exists)
    {
        dict_error(ctx); // 重复 key 是错误，不改写
        return NULL;
    }
    if (!biu_hash_map_set(ctx, impl, key, value))
    {
        dict_error(ctx);
        return NULL;
    }
    if (ctx->exception != prior)
        return NULL;
    return NULL;
}

biu_ptr biu_dict_put(runtime_ctx *ctx, biu_ptr dict, biu_ptr key, biu_ptr value)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL || !dict_key_type_ok(ctx, dict, key) || !dict_key_hashable(ctx, key) ||
        !dict_value_type_ok(ctx, dict, value))
        return NULL;
    if (!biu_hash_map_set(ctx, impl, key, value))
    {
        dict_error(ctx);
        return NULL;
    }
    return NULL;
}

biu_ptr biu_dict_remove(runtime_ctx *ctx, biu_ptr dict, biu_ptr key)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL || !dict_key_type_ok(ctx, dict, key) || !dict_key_hashable(ctx, key))
        return NULL;
    const biu_ptr prior = ctx->exception;
    bool exists = biu_hash_map_contains(ctx, impl, key);
    if (ctx->exception != prior)
    {
        dict_error(ctx);
        return NULL;
    }
    if (!exists)
        return NULL; // 缺失 key：None，不置错
    biu_ptr value = biu_hash_map_get(ctx, impl, key);
    if (ctx->exception != prior)
    {
        dict_error(ctx);
        return NULL;
    }
    if (!biu_hash_map_remove(ctx, impl, key))
    {
        dict_error(ctx);
        return NULL;
    }
    if (ctx->exception != prior)
        return NULL;
    return value;
}

biu_ptr biu_dict_size(runtime_ctx *ctx, biu_ptr dict)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL)
        return NULL;
    return biu_int_from_u64(ctx, (uint64_t)biu_hash_map_size(impl));
}

biu_ptr biu_dict_has(runtime_ctx *ctx, biu_ptr dict, biu_ptr key)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL || !dict_key_type_ok(ctx, dict, key) || !dict_key_hashable(ctx, key))
        return NULL;
    const biu_ptr prior = ctx->exception;
    bool exists = biu_hash_map_contains(ctx, impl, key);
    if (ctx->exception != prior)
    {
        dict_error(ctx);
        return NULL;
    }
    return biu_builtin_var_at(ctx, exists ? BIU_BUILTIN_TRUE : BIU_BUILTIN_FALSE);
}

biu_ptr biu_dict_find(runtime_ctx *ctx, biu_ptr dict, biu_ptr value)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL)
        return NULL;
    for (size_t idx = biu_hash_map_first(impl); idx != BIU_HASH_MAP_NPOS;
         idx = biu_hash_map_next(impl, idx))
    {
        biu_ptr stored = biu_hash_map_value_at(impl, idx);
        bool eq = false;
        if (!dict_equal(ctx, stored, value, &eq))
            return NULL;
        if (eq)
            return biu_hash_map_key_at(impl, idx);
    }
    return NULL;
}

// ---- 迭代器 ----

static bool dict_iterator_parts(runtime_ctx *ctx, biu_ptr iterator, biu_ptr *dict, biu_ptr *pos)
{
    if (ctx == NULL || iterator == NULL || ((biu_object *)iterator)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)iterator)->extendType != 0 ||
        ((biu_object *)iterator)->size <= BIU_DICT_ITER_POS_SLOT)
    {
        dict_error(ctx);
        return false;
    }
    *dict = biu_slot_ptr(((biu_object *)iterator)->body[BIU_DICT_ITER_DICT_SLOT]);
    *pos = biu_slot_ptr(((biu_object *)iterator)->body[BIU_DICT_ITER_POS_SLOT]);
    if (biu_dict_impl_of(ctx, *dict) == NULL || *pos == NULL)
        return false;
    return true;
}

static bool dict_pos_value(runtime_ctx *ctx, biu_ptr pos, int64_t *out)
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
        dict_error(ctx); // 迭代位置只可能是小下标
        return false;
    }
    *out = (int64_t)p->limbs[0];
    return true;
}

biu_ptr biu_dict_iter(runtime_ctx *ctx, biu_ptr dict)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL)
        return NULL;
    biu_ptr cls = biu_dict_class(ctx);
    biu_ptr iterCls = cls != NULL ? biu_slot_ptr(((biu_object *)cls)->body[BIU_DICT_ITERATOR_CLASS_SLOT]) : NULL;
    if (iterCls == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_object *iter = createGCObject(ctx->state, true, iterCls, NULL,
                                      BIU_DICT_ITER_INSTANCE_MEMBER_COUNT);
    if (iter == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    size_t first = biu_hash_map_first(impl);
    biu_ptr pos = biu_int_from_i64(ctx, first == BIU_HASH_MAP_NPOS ? -1 : (int64_t)first);
    if (pos == NULL)
    {
        unpinGCItem(iter);
        return NULL;
    }
    object_set_field(iter, BIU_DICT_ITER_DICT_SLOT, dict, FIELD_TAG_COMMON);
    object_set_field(iter, BIU_DICT_ITER_POS_SLOT, pos, FIELD_TAG_COMMON);
    static const int instSlots[2] = {BIU_DICT_ITER_NEXT_SLOT, BIU_DICT_ITER_DONE_SLOT};
    static const int classSlots[2] = {BIU_DICT_ITER_CLASS_NEXT_SLOT, BIU_DICT_ITER_CLASS_DONE_SLOT};
    for (size_t i = 0; i < 2; ++i)
    {
        biu_ptr proto = biu_slot_ptr(((biu_object *)iterCls)->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->type == NULL)
        {
            unpinGCItem(iter);
            dict_error(ctx);
            return NULL;
        }
        biu_object *fn = createGCObject(ctx->state, false, ((biu_object *)proto)->type, NULL,
                                        BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            unpinGCItem(iter);
            dict_error(ctx);
            return NULL;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, (biu_ptr)iter, FIELD_TAG_COMMON);
        object_set_field(iter, instSlots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    unpinGCItem(iter);
    return (biu_ptr)iter;
}

bool biu_dict_iter_done(runtime_ctx *ctx, biu_ptr iterator)
{
    biu_ptr dict = NULL, pos = NULL;
    if (!dict_iterator_parts(ctx, iterator, &dict, &pos))
        return false;
    int64_t p = 0;
    if (!dict_pos_value(ctx, pos, &p))
        return false;
    return p < 0;
}

biu_ptr biu_dict_iter_next(runtime_ctx *ctx, biu_ptr iterator)
{
    biu_ptr dict = NULL, pos = NULL;
    if (!dict_iterator_parts(ctx, iterator, &dict, &pos))
        return NULL;
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    int64_t p = 0;
    if (impl == NULL || !dict_pos_value(ctx, pos, &p) || p < 0)
    {
        dict_error(ctx);
        return NULL;
    }
    size_t idx = (size_t)p;
    biu_ptr key = biu_hash_map_key_at(impl, idx);
    size_t next = biu_hash_map_next(impl, idx);
    biu_ptr nextPos = biu_int_from_i64(ctx, next == BIU_HASH_MAP_NPOS ? -1 : (int64_t)next);
    if (key == NULL || nextPos == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    object_set_field((biu_object *)iterator, BIU_DICT_ITER_POS_SLOT, nextPos, FIELD_TAG_COMMON);
    return key;
}

// ---- Index ref ----

static biu_ptr dict_index_get_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr closure = biu_callee_closure(ctx, callee);
    if (closure == NULL || ((biu_object *)closure)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)closure)->size < BIU_CLOSURE_VAR_BASE + 2)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_ptr dict = biu_slot_ptr(((biu_tuple *)closure)->value[BIU_CLOSURE_VAR_BASE + 0]);
    biu_ptr key = biu_slot_ptr(((biu_tuple *)closure)->value[BIU_CLOSURE_VAR_BASE + 1]);
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL || !dict_key_hashable(ctx, key))
        return NULL;
    return biu_hash_map_get(ctx, impl, key); // 缺失 / value=None 都返回 None
}

static biu_ptr dict_index_set_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    if (args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size != 1)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_ptr value = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    biu_ptr closure = biu_callee_closure(ctx, callee);
    if (closure == NULL || ((biu_object *)closure)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)closure)->size < BIU_CLOSURE_VAR_BASE + 2)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_ptr dict = biu_slot_ptr(((biu_tuple *)closure)->value[BIU_CLOSURE_VAR_BASE + 0]);
    biu_ptr key = biu_slot_ptr(((biu_tuple *)closure)->value[BIU_CLOSURE_VAR_BASE + 1]);
    return biu_dict_put(ctx, dict, key, value);
}

biu_ptr biu_dict_index(runtime_ctx *ctx, biu_ptr dict, biu_ptr key)
{
    biu_object *impl = biu_dict_impl_of(ctx, dict);
    if (impl == NULL || !dict_key_type_ok(ctx, dict, key) || !dict_key_hashable(ctx, key))
        return NULL;
    biu_tuple *closure = biu_closure_create_with_parent(ctx->state, true, 2, NULL);
    if (closure == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    closure->value[BIU_CLOSURE_VAR_BASE + 0] = dict;
    closure->value[BIU_CLOSURE_VAR_BASE + 1] = key;

    biu_ptr getterNameB = (biu_ptr)mk_bytes(ctx->state, "builtin.Dict.__index_get");
    biu_ptr setterNameB = (biu_ptr)mk_bytes(ctx->state, "builtin.Dict.__index_set");
    biu_ptr getterNative = biu_native_new(ctx, (biu_ptr)(uintptr_t)&dict_index_get_native);
    biu_ptr setterNative = biu_native_new(ctx, (biu_ptr)(uintptr_t)&dict_index_set_native);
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

// ---- native 方法包装 ----

static biu_ptr dict_insert_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[2];
    biu_ptr self = dict_method_self(ctx, callee);
    if (self == NULL || !dict_args(ctx, args, 2, v))
        return NULL;
    return biu_dict_insert(ctx, self, v[0], v[1]);
}

static biu_ptr dict_remove_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = dict_method_self(ctx, callee);
    if (self == NULL || !dict_args(ctx, args, 1, v))
        return NULL;
    return biu_dict_remove(ctx, self, v[0]);
}

static biu_ptr dict_size_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    biu_ptr self = dict_method_self(ctx, callee);
    if (self == NULL || !dict_args(ctx, args, 0, v))
        return NULL;
    return biu_dict_size(ctx, self);
}

static biu_ptr dict_has_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = dict_method_self(ctx, callee);
    if (self == NULL || !dict_args(ctx, args, 1, v))
        return NULL;
    return biu_dict_has(ctx, self, v[0]);
}

static biu_ptr dict_find_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[1];
    biu_ptr self = dict_method_self(ctx, callee);
    if (self == NULL || !dict_args(ctx, args, 1, v))
        return NULL;
    return biu_dict_find(ctx, self, v[0]);
}

static biu_ptr dict_iter_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    biu_ptr v[0];
    biu_ptr self = dict_method_self(ctx, callee);
    if (self == NULL || !dict_args(ctx, args, 0, v))
        return NULL;
    return biu_dict_iter(ctx, self);
}

static biu_ptr dict_iter_next_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    return biu_dict_iter_next(ctx, self);
}

static biu_ptr dict_iter_done_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)args;
    biu_ptr self = biu_func_obj_self_source(callee);
    if (self == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    if (biu_dict_iter_done(ctx, self))
        return biu_builtin_var_at(ctx, BIU_BUILTIN_TRUE);
    if (ctx->exception != NULL)
        return NULL;
    return biu_builtin_var_at(ctx, BIU_BUILTIN_FALSE);
}

static biu_ptr dict_index_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    biu_ptr v[2];
    if (!dict_args(ctx, args, 2, v))
        return NULL;
    return biu_dict_index(ctx, v[0], v[1]);
}

// ---- prefill / class ----

static biu_ptr dict_prefill(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size < 3)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_tuple *a = (biu_tuple *)args;
    biu_ptr inst = biu_slot_ptr(a->value[0]);
    biu_ptr cls = biu_slot_ptr(a->value[2]);
    if (inst == NULL || cls == NULL || ((biu_object *)inst)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE ||
        ((biu_object *)inst)->size < BIU_DICT_INSTANCE_MEMBER_COUNT)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_ptr keyType = NULL, valueType = NULL;
    if (!dict_param_types(ctx, inst, &keyType, &valueType))
        return NULL;
    (void)keyType;
    (void)valueType;
    biu_object *impl = biu_hash_map_create(ctx, /*pin=*/false, 0, dict_hash_native, dict_eq_native);
    if (impl == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    object_set_field((biu_object *)inst, BIU_DICT_IMPL_SLOT, (biu_ptr)impl, FIELD_TAG_COMMON);

    static const int instSlots[6] = {BIU_DICT_INSERT_SLOT, BIU_DICT_REMOVE_SLOT,
                                     BIU_DICT_SIZE_METHOD_SLOT, BIU_DICT_HAS_SLOT,
                                     BIU_DICT_FIND_SLOT, BIU_DICT_ITER_SLOT};
    static const int classSlots[6] = {BIU_DICT_CLASS_INSERT_SLOT, BIU_DICT_CLASS_REMOVE_SLOT,
                                      BIU_DICT_CLASS_SIZE_SLOT, BIU_DICT_CLASS_HAS_SLOT,
                                      BIU_DICT_CLASS_FIND_SLOT, BIU_DICT_CLASS_ITER_SLOT};
    for (size_t i = 0; i < 6; ++i)
    {
        biu_ptr proto = biu_slot_ptr(((biu_object *)cls)->body[classSlots[i]]);
        if (proto == NULL || ((biu_object *)proto)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)proto)->type == NULL)
        {
            dict_error(ctx);
            return NULL;
        }
        biu_object *fn = createGCObject(ctx->state, false, ((biu_object *)proto)->type, NULL,
                                        BIU_FUNC_OBJ_SIZE);
        if (fn == NULL)
        {
            dict_error(ctx);
            return NULL;
        }
        object_set_field(fn, BIU_FUNC_OBJ_SELF_FIELD, inst, FIELD_TAG_COMMON);
        object_set_field((biu_object *)inst, instSlots[i], (biu_ptr)fn, FIELD_TAG_COMMON);
    }
    return NULL;
}

static biu_ptr dict_prefill_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    return dict_prefill(ctx, callee, args);
}

biu_object *biu_dict_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                  biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                  biu_object *iteratorType, biu_object *typeVarType)
{
    if (state == NULL || classType == NULL || funcType == NULL || intClass == NULL ||
        anyType == NULL || boolType == NULL || iteratorType == NULL || typeVarType == NULL)
        return NULL;
    biu_object *dictClass = mk_class_obj(state, classType, "builtin.Dict", BIU_DICT_CLASS_CAPACITY);
    biu_object *iterClass = mk_class_obj(state, classType, "builtin.Dict.Iterator",
                                         BIU_DICT_ITER_CLASS_CAPACITY);
    if (dictClass == NULL || iterClass == NULL)
        return NULL;
    dictClass->type = (biu_ptr)classType;
    iterClass->type = (biu_ptr)classType;

    // Key / Value spec_desc（无默认值；Dict{} 因缺默认失败）
    biu_tuple *specDesc = createGCTuple(state, true, 2 * BIU_PARAM_STRIDE);
    if (specDesc == NULL)
        return dictClass;
    specDesc->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mk_bytes(state, "Key");
    specDesc->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = (biu_ptr)anyType;
    biu_native *anyDefault = createGCNative(state, /*pin=*/false, (uintptr_t)dict_default_any);
    specDesc->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = (biu_ptr)anyDefault;
    specDesc->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mk_bytes(state, "Value");
    specDesc->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = (biu_ptr)anyType;
    specDesc->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF] = (biu_ptr)anyDefault;
    object_set_field(dictClass, BIU_CLASS_SPEC_DESC_FIELD, (biu_ptr)specDesc, FIELD_TAG_COMMON);
    unpinGCItem(specDesc);

    static const char *const instNames[] = {"$impl", "insert", "remove", "size", "has", "find", "iter"};
    const biu_ptr instTypes[7] = {(biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                  (biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                  (biu_ptr)iteratorType};
    biu_tuple *dictMI = mk_member_index(state, instNames, instTypes, 7);
    object_set_field(dictClass, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)dictMI, FIELD_TAG_COMMON);
    if (dictMI != NULL)
        unpinGCItem(dictMI);

    static const char *const classNames[] = {"insert", "remove", "size", "has", "find", "iter"};
    const biu_ptr classTypes[6] = {(biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)anyType,
                                   (biu_ptr)anyType, (biu_ptr)anyType, (biu_ptr)iteratorType};
    biu_tuple *dictCMI = mk_member_index(state, classNames, classTypes, 6);
    object_set_field(dictClass, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)dictCMI,
                     FIELD_TAG_COMMON);
    if (dictCMI != NULL)
        unpinGCItem(dictCMI);

    static const char *const iterNames[] = {"dict", "pos", "next", "done"};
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

    static const char *const keyName[] = {"key"};
    static const char *const keyValueNames[] = {"key", "value"};
    static const char *const valueName[] = {"value"};
    const biu_ptr keyAny[] = {(biu_ptr)anyType};
    const biu_ptr keyValueAny[] = {(biu_ptr)anyType, (biu_ptr)anyType};
    biu_object *protos[6];
    protos[0] = mk_func(state, funcType, NULL, "builtin.Dict.insert", dict_insert_native, NULL,
                        keyValueNames, keyValueAny, 2, true);
    protos[1] = mk_func(state, funcType, NULL, "builtin.Dict.remove", dict_remove_native,
                        (biu_ptr)anyType, keyName, keyAny, 1, true);
    protos[2] = mk_func(state, funcType, NULL, "builtin.Dict.size", dict_size_native,
                        (biu_ptr)intClass, NULL, NULL, 0, true);
    protos[3] = mk_func(state, funcType, NULL, "builtin.Dict.has", dict_has_native,
                        (biu_ptr)boolType, keyName, keyAny, 1, true);
    protos[4] = mk_func(state, funcType, NULL, "builtin.Dict.find", dict_find_native,
                        (biu_ptr)anyType, valueName, keyAny, 1, true);
    protos[5] = mk_func(state, funcType, NULL, "builtin.Dict.iter", dict_iter_native,
                        (biu_ptr)iteratorType, NULL, NULL, 0, true);
    for (size_t i = 0; i < 6; ++i)
    {
        object_set_field(dictClass, BIU_CLASS_MEMBERS_BASE + (uint32_t)i, (biu_ptr)protos[i],
                         FIELD_TAG_COMMON);
        if (protos[i] != NULL)
            unpinGCItem(protos[i]);
    }

    biu_object *iterNext = mk_func(state, funcType, NULL, "builtin.Dict.Iterator.next",
                                   dict_iter_next_native, (biu_ptr)anyType, NULL, NULL, 0, true);
    biu_object *iterDone = mk_func(state, funcType, NULL, "builtin.Dict.Iterator.done",
                                   dict_iter_done_native, (biu_ptr)boolType, NULL, NULL, 0, true);
    object_set_field(iterClass, BIU_DICT_ITER_CLASS_NEXT_SLOT, (biu_ptr)iterNext, FIELD_TAG_COMMON);
    object_set_field(iterClass, BIU_DICT_ITER_CLASS_DONE_SLOT, (biu_ptr)iterDone, FIELD_TAG_COMMON);
    if (iterNext != NULL)
        unpinGCItem(iterNext);
    if (iterDone != NULL)
        unpinGCItem(iterDone);

    biu_object *prefill = mk_func(state, funcType, NULL, "builtin.Dict.__prefill",
                                  dict_prefill_native, NULL, NULL, NULL, 0, true);
    object_set_field(dictClass, BIU_CLASS_AST_FIELD, (biu_ptr)prefill, FIELD_TAG_COMMON);
    if (prefill != NULL)
        unpinGCItem(prefill);

    // Index：Key 的约束为 Any（Hashable 运行期校验）。
    biu_object *selfVar = createGCObject(state, true, (biu_ptr)typeVarType, NULL, 1);
    if (selfVar != NULL)
    {
        selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;
        static const char *const indexParamNames[] = {"self", "key"};
        const biu_ptr indexTypes[] = {(biu_ptr)selfVar, (biu_ptr)anyType};
        biu_object *fnIndex = mk_func(state, funcType, dictClass, "builtin.Dict.index",
                                      dict_index_native, (biu_ptr)anyType, indexParamNames,
                                      indexTypes, 2, true);
        biu_tuple *table = createGCTuple(state, true, BIU_OP_COUNT);
        if (table != NULL && fnIndex != NULL)
        {
            for (int i = 0; i < BIU_OP_COUNT; ++i)
                table->value[i] = NULL;
            biu_tuple *list = mk_op_list(state, (biu_ptr)selfVar, (biu_ptr)anyType,
                                         (biu_ptr)fnIndex, true);
            if (list != NULL)
            {
                table->value[BIU_OP_IDX_INDEX] = (biu_ptr)list;
                object_set_field(dictClass, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table,
                                 FIELD_TAG_COMMON);
                unpinGCItem(list);
            }
            unpinGCItem(table);
        }
        if (fnIndex != NULL)
            unpinGCItem(fnIndex);
        unpinGCItem(selfVar);
    }

    object_set_field(dictClass, BIU_DICT_ITERATOR_CLASS_SLOT, (biu_ptr)iterClass, FIELD_TAG_COMMON);
    unpinGCItem(iterClass);
    return dictClass;
}

biu_ptr biu_dict_new(runtime_ctx *ctx, biu_ptr keyType, biu_ptr valueType)
{
    biu_ptr cls = biu_dict_class(ctx);
    if (cls == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    biu_tuple *args = createGCTuple(ctx->state, true, 2);
    if (args == NULL)
    {
        dict_error(ctx);
        return NULL;
    }
    args->value[0] = keyType;
    args->value[1] = valueType;
    biu_ptr spec = biu_type_spec(ctx, cls, (biu_ptr)args);
    unpinGCItem(args);
    if (spec == NULL)
        return NULL;
    pinGCItem(ctx->state, spec);
    biu_ptr result = biu_new(ctx, spec, (biu_ptr)ctx->state->emptyTuple, NULL);
    unpinGCItem(spec);
    return result;
}
