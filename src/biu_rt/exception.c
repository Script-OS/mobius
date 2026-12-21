#include "exception.h"

#include "builtin_var_enum.h"
#include "bigint.h"
#include "gc/gc.h"
#include "layout.h"
#include "ops.h"
#include "str.h"
#include "type_sys.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

// 极早期（builtin.Exception class 尚未创建）以及 OOM 兜底使用的内部标记；
// 它不是 GC 对象，只存放在 ctx->exception，不写入 exceptionRoot。
static gc_head exception_bootstrap_marker = {0};

static bool exception_is_bootstrap(runtime_ctx *ctx)
{
    return ctx != NULL && ctx->exception == (biu_ptr)&exception_bootstrap_marker;
}

static biu_tuple *exception_root(runtime_ctx *ctx)
{
    if (ctx == NULL || ctx->exceptionRoot == NULL ||
        ((biu_object *)ctx->exceptionRoot)->head.type != GC_TYPE_TUPLE)
        return NULL;
    return (biu_tuple *)ctx->exceptionRoot;
}

static biu_ptr exception_template(runtime_ctx *ctx)
{
    biu_tuple *root = exception_root(ctx);
    return root != NULL && root->size > 2 ? root->value[2] : NULL;
}

// 同步 GC 根槽位；bootstrap 标记不是 GC 对象，不写入根。
static void exception_sync_root(runtime_ctx *ctx)
{
    biu_tuple *root = exception_root(ctx);
    if (root == NULL || root->size < 2)
        return;
    root->value[0] = exception_is_bootstrap(ctx) ? NULL : ctx->exception;
    root->value[1] = ctx->exceptionTrace;
}

static biu_bytes *exception_bytes(GCState *state, const char *text)
{
    const size_t len = text != NULL ? strlen(text) : 0;
    biu_bytes *b = (biu_bytes *)createGCObject(state, false, NULL, NULL,
                                               (uint32_t)(sizeof(biu_bytes) + len));
    if (b == NULL)
        return NULL;
    b->head.type = GC_TYPE_BYTES;
    b->size = (int32_t)len;
    if (len != 0)
        memcpy(b->value, text, len);
    return b;
}

static biu_object *exception_class(runtime_ctx *ctx)
{
    biu_ptr cls = biu_builtin_var_at(ctx, BIU_BUILTIN_EXCEPTION);
    if (cls == NULL || ((biu_object *)cls)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)cls)->extendType != BIU_CLASS_EXTEND_TYPE)
        return NULL;
    return (biu_object *)cls;
}

static biu_tuple *exception_member_names(GCState *state)
{
    biu_tuple *names = createGCTuple(state, true, 2 * BIU_MEMBER_INDEX_STRIDE);
    if (names == NULL)
        return NULL;
    names->value[0] = (biu_ptr)exception_bytes(state, "message");
    names->value[1] = NULL; // Str（由调用方填）
    names->value[2] = (biu_ptr)exception_bytes(state, "trace");
    names->value[3] = NULL; // Any
    return names;
}

static biu_ptr exception_prefill_native(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    (void)callee;
    if (ctx == NULL || args == NULL || ((biu_object *)args)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)args)->size < 1)
        return NULL;
    biu_ptr inst = biu_slot_ptr(((biu_tuple *)args)->value[0]);
    if (inst == NULL || ((biu_object *)inst)->head.type != GC_TYPE_OBJECT ||
        ((biu_object *)inst)->size < 2)
        return NULL;
    biu_ptr empty = biu_str_from_utf8(ctx, "", 0);
    object_set_field((biu_object *)inst, 0, empty, FIELD_TAG_COMMON);
    object_set_field((biu_object *)inst, 1, NULL, FIELD_TAG_COMMON);
    return NULL;
}

static biu_object *exception_func(GCState *state, biu_object *funcType, const char *name,
                              BIU_FN native)
{
    if (state == NULL || funcType == NULL)
        return NULL;
    biu_object *desc = createGCObject(state, true, (biu_ptr)funcType, NULL, 6);
    if (desc == NULL)
        return NULL;
    desc->extendType = BIU_FUNC_EXTEND_TYPE;
    object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)exception_bytes(state, name), FIELD_TAG_COMMON);
    biu_native *fn = createGCNative(state, true, (uintptr_t)native);
    if (fn == NULL)
        return NULL;
    object_set_field(desc, BIU_FUNC_PTR_FIELD, (biu_ptr)fn, FIELD_TAG_COMMON);
    object_set_field(desc, BIU_FUNC_RET_FIELD, NULL, FIELD_TAG_COMMON);
    unpinGCItem(fn);
    biu_object *obj = createGCObject(state, true, (biu_ptr)desc, NULL, BIU_FUNC_OBJ_SIZE);
    if (obj == NULL)
        return NULL;
    unpinGCItem(desc);
    return (biu_ptr)obj;
}

biu_object *biu_exception_create_class(GCState *state, biu_object *classType,
                                       biu_object *funcType, biu_object *strType,
                                       biu_object *anyType)
{
    if (state == NULL || classType == NULL || funcType == NULL || strType == NULL || anyType == NULL)
        return NULL;
    biu_object *cls = createGCObject(state, true, (biu_ptr)classType, NULL, BIU_CLASS_MEMBERS_BASE);
    if (cls == NULL)
        return NULL;
    cls->extendType = BIU_CLASS_EXTEND_TYPE;
    object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)exception_bytes(state, "builtin.Exception"),
                     FIELD_TAG_COMMON);

    biu_tuple *mi = createGCTuple(state, true, 2 * BIU_MEMBER_INDEX_STRIDE);
    if (mi == NULL)
        return cls;
    mi->value[0] = (biu_ptr)exception_bytes(state, "message");
    mi->value[1] = (biu_ptr)strType;
    mi->value[2] = (biu_ptr)exception_bytes(state, "trace");
    mi->value[3] = (biu_ptr)anyType;
    object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)mi, FIELD_TAG_COMMON);
    unpinGCItem(mi);

    biu_tuple *cmi = createGCTuple(state, true, 0);
    if (cmi != NULL)
    {
        object_set_field(cls, BIU_CLASS_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)cmi, FIELD_TAG_COMMON);
        unpinGCItem(cmi);
    }
    biu_object *prefill = (biu_object *)exception_func(state, funcType, "builtin.Exception.__prefill",
                                                       exception_prefill_native);
    if (prefill != NULL)
    {
        object_set_field(cls, BIU_CLASS_AST_FIELD, (biu_ptr)prefill, FIELD_TAG_COMMON);
        unpinGCItem(prefill);
    }
    unpinGCItem(cls);
    return cls;
}

static biu_ptr exception_new(runtime_ctx *ctx, const char *message)
{
    biu_object *cls = exception_class(ctx);
    if (cls == NULL)
        return NULL;
    biu_ptr inst = biu_new(ctx, (biu_ptr)cls, (biu_ptr)ctx->state->emptyTuple, NULL);
    if (inst == NULL)
        return NULL;
    pinGCItem(ctx->state, inst);
    biu_ptr msg = biu_str_from_utf8(ctx, message != NULL ? message : "", message != NULL ? strlen(message) : 0);
    if (((biu_object *)inst)->size > 0)
        object_set_field((biu_object *)inst, 0, msg, FIELD_TAG_COMMON);
    unpinGCItem(inst);
    return inst;
}

static biu_ptr make_trace(runtime_ctx *ctx, const char *file, int64_t line, int64_t column)
{
    biu_ptr fileObj = file != NULL ? biu_str_from_utf8(ctx, file, strlen(file)) : NULL;
    biu_tuple *trace = createGCTuple(ctx->state, false, 4);
    if (trace == NULL)
        return NULL;
    trace->value[0] = fileObj;
    trace->value[1] = biu_int_from_i64(ctx, line);
    trace->value[2] = biu_int_from_i64(ctx, column);
    // 帧深度：从当前 callerFrame 沿 next 链计数。
    int64_t depth = 0;
    for (biu_ptr f = (biu_ptr)ctx->callerFrame; f != NULL && depth < 100000;
         f = biu_slot_ptr(((biu_tuple *)f)->value[BIU_FRAME_NEXT]))
        ++depth;
    trace->value[3] = biu_int_from_i64(ctx, depth);
    return (biu_ptr)trace;
}

static void set_trace_member(runtime_ctx *ctx, biu_ptr obj, biu_ptr trace)
{
    if (obj == NULL || trace == NULL || ((biu_object *)obj)->head.type != GC_TYPE_OBJECT)
        return;
    biu_ptr cls = biu_builtin_var_at(ctx, BIU_BUILTIN_EXCEPTION);
    if (cls == NULL || !biu_obj_is_type(ctx, obj, cls))
        return;
    biu_ptr miPtr = biu_slot_ptr(((biu_object *)cls)->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    if (miPtr == NULL || ((biu_object *)miPtr)->head.type != GC_TYPE_TUPLE)
        return;
    biu_tuple *mi = (biu_tuple *)miPtr;
    for (size_t i = 0; i + 1 < mi->size; i += BIU_MEMBER_INDEX_STRIDE)
    {
        biu_ptr name = mi->value[i];
        if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
            continue;
        biu_bytes *b = (biu_bytes *)name;
        if (b->size == 5 && memcmp(b->value, "trace", 5) == 0)
        {
            object_set_field((biu_object *)obj, (uint32_t)(i / BIU_MEMBER_INDEX_STRIDE), trace,
                             FIELD_TAG_COMMON);
            return;
        }
    }
}

void biu_exception_raise(runtime_ctx *ctx, biu_ptr obj, const char *file, int64_t line,
                         int64_t column)
{
    if (ctx == NULL || obj == NULL)
        return;
    biu_ptr trace = make_trace(ctx, file, line, column);
    if (ctx->exception != NULL)
        return; // 粘性：已有异常不被后续 raise/错误覆盖
    ctx->exception = obj;
    ctx->exceptionTrace = trace;
    set_trace_member(ctx, obj, trace);
    exception_sync_root(ctx);
}

bool biu_exception_pending(runtime_ctx *ctx)
{
    return ctx != NULL && ctx->exception != NULL;
}

biu_ptr biu_exception_current(runtime_ctx *ctx)
{
    if (!biu_exception_pending(ctx))
        return NULL;
    if (!exception_is_bootstrap(ctx))
        return ctx->exception;
    // 首次需要具体对象时物化通用 Exception；失败则保持 bootstrap 标记。
    biu_ptr templateObj = exception_template(ctx);
    if (templateObj != NULL)
    {
        ctx->exception = templateObj;
        exception_sync_root(ctx);
        return templateObj;
    }
    biu_ptr saved = ctx->exception;
    ctx->exception = (biu_ptr)&exception_bootstrap_marker; // 递归保护
    biu_ptr obj = exception_new(ctx, "runtime error");
    ctx->exception = saved;
    if (obj == NULL)
        return NULL;
    biu_tuple *root = exception_root(ctx);
    if (root != NULL && root->size > 2)
        root->value[2] = obj;
    ctx->exception = obj;
    exception_sync_root(ctx);
    return obj;
}

biu_ptr biu_exception_take(runtime_ctx *ctx)
{
    if (!biu_exception_pending(ctx))
        return NULL;
    biu_ptr ex = biu_exception_current(ctx);
    if (ex == NULL)
    {
        // 物化失败：清空 bootstrap 标记，避免永久挂起。
        biu_exception_clear(ctx);
        return NULL;
    }
    biu_exception_clear(ctx);
    return ex;
}

biu_ptr biu_exception_suspend(runtime_ctx *ctx)
{
    if (ctx == NULL || !biu_exception_pending(ctx))
        return NULL;
    // 先把 bootstrap 标记物化为真实异常对象；make_trace 等信息保存在 ctx 内。
    biu_ptr ex = biu_exception_current(ctx);
    if (ex == NULL)
        return NULL; // 物化失败：保留原状态，交由既有错误路径处理
    biu_tuple *saved = createGCTuple(ctx->state, /*pin=*/false, 2);
    if (saved == NULL)
        return NULL;
    saved->value[0] = ex;
    saved->value[1] = ctx->exceptionTrace;
    // 建立句柄后才清空活动状态；从返回起到调用方把句柄写入 GC 根前不得再分配。
    biu_exception_clear(ctx);
    return (biu_ptr)saved;
}

void biu_exception_resume(runtime_ctx *ctx, biu_ptr savedPtr)
{
    if (ctx == NULL || savedPtr == NULL)
        return;
    if (ctx->exception != NULL)
        return; // finally 内已产生新异常：新异常优先
    if (((biu_object *)savedPtr)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)savedPtr)->size < 2)
    {
        biu_exception_set_legacy(ctx); // 非法句柄：不静默丢失错误
        return;
    }
    biu_ptr saved = ((biu_tuple *)savedPtr)->value[0];
    if (saved == NULL)
        return;
    ctx->exception = saved;
    ctx->exceptionTrace = ((biu_tuple *)savedPtr)->value[1];
    exception_sync_root(ctx);
}

void biu_exception_clear(runtime_ctx *ctx)
{
    if (ctx == NULL)
        return;
    ctx->exception = NULL;
    ctx->exceptionTrace = NULL;
    exception_sync_root(ctx);
}

void biu_exception_rethrow(runtime_ctx *ctx)
{
    // 单字段模型下异常已持久存在；保留 API 供生成代码调用。
    (void)ctx;
}

void biu_exception_set_legacy(runtime_ctx *ctx)
{
    if (ctx == NULL || ctx->exception != NULL)
        return; // 粘性：已有异常优先
    biu_ptr templateObj = exception_template(ctx);
    if (templateObj == NULL)
    {
        // 尝试用 builtin.Exception 物化模板；递归期间用 bootstrap 防重入。
        ctx->exception = (biu_ptr)&exception_bootstrap_marker;
        biu_ptr obj = exception_new(ctx, "runtime error");
        ctx->exception = NULL;
        if (obj != NULL)
        {
            biu_tuple *root = exception_root(ctx);
            if (root != NULL && root->size > 2)
                root->value[2] = obj;
            templateObj = obj;
        }
    }
    ctx->exception = templateObj != NULL ? templateObj : (biu_ptr)&exception_bootstrap_marker;
    ctx->exceptionTrace = NULL;
    exception_sync_root(ctx);
}

void biu_exception_init_runtime(runtime_ctx *ctx, biu_ptr exceptionClass)
{
    if (ctx == NULL || exceptionClass == NULL)
        return;
    biu_ptr obj = biu_new(ctx, exceptionClass, (biu_ptr)ctx->state->emptyTuple, NULL);
    if (obj == NULL)
        return;
    biu_ptr msg = biu_str_from_utf8(ctx, "runtime error", 13);
    if (((biu_object *)obj)->size > 0)
        object_set_field((biu_object *)obj, 0, msg, FIELD_TAG_COMMON);
    biu_tuple *root = exception_root(ctx);
    if (root != NULL && root->size > 2)
        root->value[2] = obj;
}

biu_ptr biu_exception_trace(runtime_ctx *ctx)
{
    return ctx != NULL ? ctx->exceptionTrace : NULL;
}

void biu_exception_attach_trace(runtime_ctx *ctx, biu_ptr obj, biu_ptr trace)
{
    if (ctx == NULL || obj == NULL || trace == NULL)
        return;
    ctx->exceptionTrace = trace;
    set_trace_member(ctx, obj, trace);
    exception_sync_root(ctx);
}

static const char *exception_display_name(runtime_ctx *ctx, biu_ptr obj)
{
    if (obj == NULL)
        return "None";
    if (obj != NULL && ((biu_object *)obj)->head.type == GC_TYPE_OBJECT)
    {
        biu_ptr cls = biu_class_of(biu_self_type_of(obj));
        if (cls != NULL && ((biu_object *)cls)->head.type == GC_TYPE_OBJECT)
        {
            biu_ptr name = biu_slot_ptr(((biu_object *)cls)->body[BIU_CLASS_NAME_FIELD]);
            if (name != NULL && ((biu_object *)name)->head.type == GC_TYPE_BYTES)
                return (const char *)((biu_bytes *)name)->value;
        }
    }
    return "<object>";
}

static void print_trace(runtime_ctx *ctx)
{
    biu_ptr trace = ctx->exceptionTrace;
    if (trace == NULL || ((biu_object *)trace)->head.type != GC_TYPE_TUPLE ||
        ((biu_tuple *)trace)->size < 4)
        return;
    biu_tuple *t = (biu_tuple *)trace;
    biu_ptr file = t->value[0];
    const biu_int_impl *line = biu_int_impl_of(ctx, t->value[1]);
    const biu_int_impl *col = biu_int_impl_of(ctx, t->value[2]);
    const biu_int_impl *depth = biu_int_impl_of(ctx, t->value[3]);
    int64_t l = line != NULL && line->size > 0 ? (int64_t)line->limbs[0] : 0;
    int64_t c = col != NULL && col->size > 0 ? (int64_t)col->limbs[0] : 0;
    int64_t d = depth != NULL && depth->size > 0 ? (int64_t)depth->limbs[0] : 0;
    const char *f = file != NULL && ((biu_object *)file)->head.type == GC_TYPE_BYTES
                        ? (const char *)((biu_bytes *)file)->value
                        : "";
    fprintf(stderr, "  at %s:%lld:%lld (frame depth %lld)\n", f, (long long)l, (long long)c,
            (long long)d);
}

void biu_exception_entry_boundary(runtime_ctx *ctx)
{
    if (ctx == NULL || ctx->entryDepth != 0 || !biu_exception_pending(ctx))
        return;
    biu_ptr ex = biu_exception_current(ctx);
    if (ex == NULL)
    {
        fprintf(stderr, "uncaught bootstrap error\n");
        biu_exception_clear(ctx);
        return;
    }
    const char *name = exception_display_name(ctx, ex);
    const char *message = "";
    if (ex != NULL && ((biu_object *)ex)->head.type == GC_TYPE_OBJECT)
    {
        biu_ptr miPtr = ((biu_object *)ex)->type;
        if (miPtr != NULL && ((biu_object *)miPtr)->head.type == GC_TYPE_OBJECT)
        {
            biu_ptr idx = biu_slot_ptr(((biu_object *)miPtr)->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
            if (idx != NULL && ((biu_object *)idx)->head.type == GC_TYPE_TUPLE &&
                ((biu_tuple *)idx)->size >= 2)
            {
                biu_ptr v = biu_slot_ptr(((biu_object *)ex)->body[0]);
                if (v != NULL && ((biu_object *)v)->head.type == GC_TYPE_OBJECT)
                {
                    // message 是 builtin.Str；打印其 UTF-8 载荷。
                    biu_ptr impl = biu_slot_ptr(((biu_object *)v)->body[0]);
                    if (impl != NULL && ((biu_object *)impl)->head.type == GC_TYPE_BYTES)
                        message = (const char *)((biu_bytes *)impl)->value;
                }
            }
        }
    }
    fprintf(stderr, "uncaught %s: %s\n", name, message);
    print_trace(ctx);
    biu_exception_clear(ctx);
}
