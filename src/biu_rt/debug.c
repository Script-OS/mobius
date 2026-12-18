#include "debug.h"

#include "bigint.h"
#include "ops.h"
#include "str.h"
#include "type_sys.h"

#include <gmp.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// 调试检查只读 ABI 实现（docs/runtime/debug.md）。
//
// 约束：读取/格式化路径不分配 GC 对象、不修改 ctx->exception。为了兼容运行期类型
// 系统的查询函数（部分入口在畸形对象上会置错），需要调用它们时先保存 exception，
// 返回前恢复；所有临时文本缓冲使用普通 C 堆，与 GC 堆无关。

static runtime_ctx *g_debug_ctx = NULL;

// ---- 调试文本缓冲（每类结果一个静态槽，调用方须立即消费）------------------

typedef struct
{
    char *data;
    size_t size;
    size_t capacity;
} DebugBuffer;

static DebugBuffer g_name_buffer;
static DebugBuffer g_type_buffer;
static DebugBuffer g_value_buffer;

// 调试帧栈：frame[BIU_FRAME_NEXT] 的方向是「调用方 → 被调用方」，所以当前帧本身
// 不保存父帧。调试构建在每个帧入口登记、出口弹出，供插件从任意选中帧向外回溯。
// 栈里的帧指针不承担 GC 根职责：活动帧仍由底部 pin 帧沿 next 链可达。
typedef struct
{
    runtime_ctx *ctx;
    biu_ptr frame;
} DebugFrameEntry;

static DebugFrameEntry *g_debug_frames = NULL;
static size_t g_debug_frame_count = 0;
static size_t g_debug_frame_capacity = 0;

static void debug_frame_stack_clear(void)
{
    free(g_debug_frames);
    g_debug_frames = NULL;
    g_debug_frame_count = 0;
    g_debug_frame_capacity = 0;
}

static void debug_frame_stack_push(runtime_ctx *ctx, biu_ptr frame)
{
    if (ctx == NULL || frame == NULL)
        return;
    if (g_debug_frame_count > 0)
    {
        DebugFrameEntry *top = &g_debug_frames[g_debug_frame_count - 1];
        if (top->ctx == ctx && top->frame == frame)
            return;
    }
    if (g_debug_frame_count == g_debug_frame_capacity)
    {
        const size_t capacity = g_debug_frame_capacity == 0 ? 32 : g_debug_frame_capacity * 2;
        DebugFrameEntry *entries = (DebugFrameEntry *)realloc(g_debug_frames,
                                                               capacity * sizeof(DebugFrameEntry));
        if (entries == NULL)
            return;
        g_debug_frames = entries;
        g_debug_frame_capacity = capacity;
    }
    g_debug_frames[g_debug_frame_count].ctx = ctx;
    g_debug_frames[g_debug_frame_count].frame = frame;
    ++g_debug_frame_count;
}

static size_t debug_frame_index_of(biu_ptr frame)
{
    if (frame == NULL)
        return SIZE_MAX;
    for (size_t i = g_debug_frame_count; i > 0; --i)
    {
        const DebugFrameEntry *entry = &g_debug_frames[i - 1];
        if (entry->frame != frame)
            continue;
        if (g_debug_ctx == NULL || entry->ctx == g_debug_ctx)
            return i - 1;
    }
    return SIZE_MAX;
}

static void debug_buffer_clear(DebugBuffer *buffer)
{
    buffer->size = 0;
    if (buffer->data != NULL)
        buffer->data[0] = '\0';
}

static bool debug_buffer_reserve(DebugBuffer *buffer, size_t extra)
{
    if (extra > SIZE_MAX - buffer->size - 1)
        return false;
    const size_t needed = buffer->size + extra + 1;
    if (needed <= buffer->capacity)
        return true;
    size_t capacity = buffer->capacity == 0 ? 64 : buffer->capacity;
    while (capacity < needed)
    {
        if (capacity > SIZE_MAX / 2)
        {
            capacity = needed;
            break;
        }
        capacity *= 2;
    }
    char *data = (char *)realloc(buffer->data, capacity);
    if (data == NULL)
        return false;
    buffer->data = data;
    buffer->capacity = capacity;
    if (buffer->size == 0)
        buffer->data[0] = '\0';
    return true;
}

static bool debug_buffer_append_n(DebugBuffer *buffer, const char *text, size_t length)
{
    if (length == 0)
        return true;
    if (!debug_buffer_reserve(buffer, length))
        return false;
    memcpy(buffer->data + buffer->size, text, length);
    buffer->size += length;
    buffer->data[buffer->size] = '\0';
    return true;
}

static bool debug_buffer_append(DebugBuffer *buffer, const char *text)
{
    return debug_buffer_append_n(buffer, text, strlen(text));
}

static bool debug_buffer_append_char(DebugBuffer *buffer, char c)
{
    return debug_buffer_append_n(buffer, &c, 1);
}

static bool debug_buffer_appendf(DebugBuffer *buffer, const char *format, ...)
{
    char stack[256];
    va_list args;
    va_list copy;
    va_start(args, format);
    va_copy(copy, args);
    const int needed = vsnprintf(stack, sizeof(stack), format, args);
    va_end(args);
    if (needed < 0)
    {
        va_end(copy);
        return false;
    }
    if ((size_t)needed < sizeof(stack))
    {
        va_end(copy);
        return debug_buffer_append_n(buffer, stack, (size_t)needed);
    }
    char *heap = (char *)malloc((size_t)needed + 1);
    if (heap == NULL)
    {
        va_end(copy);
        return false;
    }
    vsnprintf(heap, (size_t)needed + 1, format, copy);
    va_end(copy);
    const bool ok = debug_buffer_append_n(buffer, heap, (size_t)needed);
    free(heap);
    return ok;
}

static const char *debug_buffer_result(DebugBuffer *buffer)
{
    if (buffer->data == NULL)
        return "";
    if (buffer->size == 0)
        buffer->data[0] = '\0';
    return buffer->data;
}

// ---- 结构校验（全部无错返回 NULL）-----------------------------------------

static biu_tuple *debug_frame_tuple(biu_ptr frame)
{
    if (frame == NULL || ((biu_object *)frame)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *tuple = (biu_tuple *)frame;
    if (tuple->size < (size_t)BIU_FRAME_VAR_BASE)
        return NULL;
    return tuple;
}

static biu_ptr *debug_frame_slot(biu_ptr frame, size_t slot)
{
    biu_tuple *tuple = debug_frame_tuple(frame);
    if (tuple == NULL)
        return NULL;
    if (slot > SIZE_MAX - (size_t)BIU_FRAME_VAR_BASE)
        return NULL;
    const size_t index = (size_t)BIU_FRAME_VAR_BASE + slot;
    if (index >= tuple->size)
        return NULL;
    return &tuple->value[index];
}

static biu_tuple *debug_closure_tuple(biu_ptr closure)
{
    if (closure == NULL || ((biu_object *)closure)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *tuple = (biu_tuple *)closure;
    if (tuple->size < (size_t)BIU_CLOSURE_VAR_BASE)
        return NULL;
    return tuple;
}

static biu_tuple *debug_var_desc_of(biu_ptr raw)
{
    biu_ptr normalized = biu_slot_ptr(raw);
    if (normalized == NULL || ((biu_object *)normalized)->head.type != GC_TYPE_TUPLE)
        return NULL;
    biu_tuple *tuple = (biu_tuple *)normalized;
    if (tuple->size != BIU_VAR_SIZE)
        return NULL;
    return tuple;
}

// ---- 当前上下文与帧/closure 读取 -------------------------------------------

void biu_debug_set_current_ctx(runtime_ctx *ctx)
{
    if (ctx != g_debug_ctx)
        debug_frame_stack_clear();
    g_debug_ctx = ctx;
}

biu_ptr biu_debug_current_frame(void)
{
    if (g_debug_ctx == NULL)
        return NULL;
    return (biu_ptr)g_debug_ctx->callerFrame;
}

biu_ptr biu_debug_parent_frame(biu_ptr frame)
{
    const size_t index = debug_frame_index_of(frame);
    if (index == SIZE_MAX || index == 0)
        return NULL;
    return g_debug_frames[index - 1].frame;
}

biu_ptr biu_debug_frame_closure(biu_ptr frame)
{
    biu_tuple *tuple = debug_frame_tuple(frame);
    if (tuple == NULL)
        return NULL;
    return biu_slot_ptr(tuple->value[BIU_FRAME_CLOSURE]);
}

biu_ptr biu_debug_frame_definition_closure(biu_ptr frame, size_t debugSlot)
{
    biu_ptr *cell = debug_frame_slot(frame, debugSlot);
    if (cell == NULL || g_debug_ctx == NULL)
        return NULL;
    biu_ptr callee = biu_slot_ptr(*cell);
    if (callee == NULL)
        return NULL;
    // 不缓存 closure 快照：module init 的 callee 是 module 对象，其 body[1]
    // 会随每个模块级 let/const/import 追加而被替换；函数/类/描述对象的 closure
    // 则稳定不变。每次从 callee 解析都能得到当前有效的定义点 closure。
    // biu_callee_closure 在非法 callee 上会置错；调试查询必须恢复调用前异常。
    const biu_ptr savedException = g_debug_ctx->exception;
    biu_ptr closure = biu_callee_closure(g_debug_ctx, callee);
    g_debug_ctx->exception = savedException;
    return closure;
}

void biu_debug_frame_enter(runtime_ctx *ctx, biu_ptr frame, biu_ptr callee, size_t debugSlot)
{
    if (ctx == NULL || debug_frame_tuple(frame) == NULL)
        return;
    debug_frame_stack_push(ctx, frame);
    biu_ptr *cell = debug_frame_slot(frame, debugSlot);
    if (cell == NULL)
        return;
    // 保存 callee 而不是当时解析出的 closure：模块初始化帧的模块 closure 会在
    // 后续模块级变量定义/import 时被替换。只保存 GC 对象指针，frame tuple 会
    // 自动标记它；非法 callee 不写入 GC 槽，避免污染后续 GC。
    *cell = (callee != NULL && ((biu_object *)callee)->head.type == GC_TYPE_OBJECT)
                ? callee
                : NULL;
}

void biu_debug_frame_leave(runtime_ctx *ctx)
{
    if (ctx == NULL || g_debug_frame_count == 0)
        return;
    const DebugFrameEntry *top = &g_debug_frames[g_debug_frame_count - 1];
    if (top->ctx != ctx || top->frame != (biu_ptr)ctx->callerFrame)
        return;
    --g_debug_frame_count;
}

biu_ptr biu_debug_closure_parent(biu_ptr closure)
{
    biu_tuple *tuple = debug_closure_tuple(closure);
    if (tuple == NULL)
        return NULL;
    return biu_slot_ptr(tuple->value[BIU_CLOSURE_PARENT_FIELD]);
}

size_t biu_debug_closure_var_count(biu_ptr closure)
{
    biu_tuple *tuple = debug_closure_tuple(closure);
    if (tuple == NULL)
        return 0;
    return tuple->size - (size_t)BIU_CLOSURE_VAR_BASE;
}

biu_ptr biu_debug_closure_var_desc(biu_ptr closure, size_t index)
{
    biu_tuple *tuple = debug_closure_tuple(closure);
    if (tuple == NULL)
        return NULL;
    if (index > SIZE_MAX - (size_t)BIU_CLOSURE_VAR_BASE)
        return NULL;
    const size_t slot = (size_t)BIU_CLOSURE_VAR_BASE + index;
    if (slot >= tuple->size)
        return NULL;
    biu_tuple *desc = debug_var_desc_of(tuple->value[slot]);
    return desc == NULL ? NULL : (biu_ptr)desc;
}

biu_ptr biu_debug_frame_var_desc(biu_ptr frame, size_t slot)
{
    biu_ptr *cell = debug_frame_slot(frame, slot);
    if (cell == NULL)
        return NULL;
    biu_tuple *desc = debug_var_desc_of(*cell);
    return desc == NULL ? NULL : (biu_ptr)desc;
}

// ---- var_desc 名称 / 类型 / 值格式化 ---------------------------------------

static void debug_append_bytes_or(DebugBuffer *buffer, biu_ptr raw, const char *fallback)
{
    biu_ptr value = biu_slot_ptr(raw);
    if (value != NULL && ((biu_object *)value)->head.type == GC_TYPE_BYTES)
    {
        const biu_bytes *bytes = (const biu_bytes *)value;
        if (bytes->size > 0)
        {
            debug_buffer_append_n(buffer, (const char *)bytes->value, bytes->size);
            return;
        }
    }
    debug_buffer_append(buffer, fallback);
}

static void debug_append_type_name(DebugBuffer *buffer, biu_ptr rawType)
{
    biu_ptr type = biu_slot_ptr(rawType);
    if (type == NULL)
    {
        debug_buffer_append(buffer, "None");
        return;
    }
    if (((biu_object *)type)->head.type != GC_TYPE_OBJECT)
    {
        debug_buffer_append(buffer, "?");
        return;
    }
    const biu_object *object = (const biu_object *)type;
    switch (object->extendType)
    {
    case BIU_CLASS_EXTEND_TYPE:
    case BIU_FUNC_EXTEND_TYPE:
    case BIU_ENUM_EXTEND_TYPE:
    case BIU_SYMBOL_EXTEND_TYPE:
    case BIU_INTERFACE_EXTEND_TYPE:
        debug_append_bytes_or(buffer,
                              object->size > 0 ? (biu_ptr)object->body[0] : (biu_ptr)NULL, "?");
        break;
    case BIU_TYPE_VAR_EXTEND_TYPE:
        if (object->size > 0)
        {
            biu_ptr name = biu_slot_ptr(object->body[BIU_TYPE_VAR_NAME_FIELD]);
            if (name != NULL && ((biu_object *)name)->head.type == GC_TYPE_BYTES &&
                ((biu_bytes *)name)->size > 0)
            {
                const biu_bytes *bytes = (const biu_bytes *)name;
                debug_buffer_append_n(buffer, (const char *)bytes->value, bytes->size);
                break;
            }
        }
        debug_buffer_append(buffer, "Self");
        break;
    case BIU_TYPE_SPEC_EXTEND_TYPE:
        if (object->size > BIU_TYPE_SPEC_RAW_FIELD)
        {
            const biu_ptr raw = biu_slot_ptr(object->body[BIU_TYPE_SPEC_RAW_FIELD]);
            if (raw != NULL && ((biu_object *)raw)->head.type == GC_TYPE_OBJECT)
            {
                debug_append_type_name(buffer, raw);
                break;
            }
        }
        debug_buffer_append(buffer, "TypeSpec");
        break;
    case BIU_TYPE_EXP_EXTEND_TYPE:
        debug_buffer_append(buffer, "TypeExp");
        break;
    default:
        debug_buffer_append(buffer, "?");
        break;
    }
    if (buffer->size == 0)
        debug_buffer_append(buffer, "?");
}

const char *biu_debug_var_name(biu_ptr var_desc)
{
    biu_tuple *desc = debug_var_desc_of(var_desc);
    debug_buffer_clear(&g_name_buffer);
    if (desc == NULL)
        return debug_buffer_result(&g_name_buffer);
    debug_append_bytes_or(&g_name_buffer,
                          desc->size > BIU_VAR_NAME_FIELD ? desc->value[BIU_VAR_NAME_FIELD] : NULL, "");
    return debug_buffer_result(&g_name_buffer);
}

const char *biu_debug_var_type(biu_ptr var_desc)
{
    biu_tuple *desc = debug_var_desc_of(var_desc);
    debug_buffer_clear(&g_type_buffer);
    if (desc == NULL)
    {
        debug_buffer_append(&g_type_buffer, "?");
        return debug_buffer_result(&g_type_buffer);
    }
    debug_append_type_name(&g_type_buffer,
                           desc->size > BIU_VAR_TYPE_FIELD ? desc->value[BIU_VAR_TYPE_FIELD] : NULL);
    return debug_buffer_result(&g_type_buffer);
}

static bool debug_format_int_value(const biu_int_impl *impl, DebugBuffer *buffer)
{
    mpz_t number;
    mpz_init(number);
    if (impl->size != 0)
    {
        const size_t magnitude = impl->size < 0 ? (size_t)(-(int64_t)impl->size) : (size_t)impl->size;
        mpz_import(number, magnitude, -1, sizeof(mp_limb_t), 0, 0, impl->limbs);
        if (impl->size < 0)
            mpz_neg(number, number);
    }
    char *text = mpz_get_str(NULL, 10, number);
    bool ok = false;
    if (text != NULL)
    {
        ok = debug_buffer_append(buffer, text);
        free(text);
    }
    mpz_clear(number);
    return ok;
}

static bool debug_format_str_value(const biu_bytes *impl, DebugBuffer *buffer)
{
    bool ok = debug_buffer_append_char(buffer, '"');
    for (size_t i = 0; ok && i < impl->size; ++i)
    {
        const unsigned char c = impl->value[i];
        switch (c)
        {
        case '"':
            ok = debug_buffer_append(buffer, "\\\"");
            break;
        case '\\':
            ok = debug_buffer_append(buffer, "\\\\");
            break;
        case '\n':
            ok = debug_buffer_append(buffer, "\\n");
            break;
        case '\r':
            ok = debug_buffer_append(buffer, "\\r");
            break;
        case '\t':
            ok = debug_buffer_append(buffer, "\\t");
            break;
        default:
            if (c < 0x20 || c == 0x7f)
                ok = debug_buffer_appendf(buffer, "\\x%02x", (unsigned)c);
            else
                ok = debug_buffer_append_char(buffer, (char)c);
            break;
        }
    }
    ok = ok && debug_buffer_append_char(buffer, '"');
    return ok;
}

static void debug_append_value_type(DebugBuffer *buffer, biu_ptr value)
{
    if (value == NULL)
    {
        debug_buffer_append(buffer, "None");
        return;
    }
    if (((biu_object *)value)->head.type != GC_TYPE_OBJECT)
    {
        switch (((biu_object *)value)->head.type)
        {
        case GC_TYPE_BYTES:
            debug_buffer_append(buffer, "bytes");
            break;
        case GC_TYPE_TUPLE:
            debug_buffer_append(buffer, "tuple");
            break;
        case GC_TYPE_NATIVE:
            debug_buffer_append(buffer, "native");
            break;
        case GC_TYPE_REF:
            debug_buffer_append(buffer, "ref");
            break;
        case GC_TYPE_IFACE:
            debug_buffer_append(buffer, "iface");
            break;
        default:
            debug_buffer_append(buffer, "object");
            break;
        }
        return;
    }
    const biu_object *object = (const biu_object *)value;
    if (object->extendType == 0)
    {
        if (object->type != NULL)
            debug_append_type_name(buffer, (biu_ptr)object->type);
        else
            debug_buffer_append(buffer, "object");
    }
    else
    {
        debug_append_type_name(buffer, value);
    }
}

static bool debug_format_value(runtime_ctx *ctx, biu_ptr value, DebugBuffer *buffer)
{
    if (value == NULL)
        return debug_buffer_append(buffer, "None");

    const biu_ptr savedException = ctx == NULL ? NULL : ctx->exception;
    bool formatted = false;

    if (ctx != NULL && biu_int_is(ctx, value))
    {
        const biu_int_impl *impl = biu_int_impl_of(ctx, value);
        if (impl != NULL)
            formatted = debug_format_int_value(impl, buffer);
    }
    if (!formatted && ctx != NULL && biu_str_is(ctx, value))
    {
        const biu_bytes *impl = biu_str_impl_of(ctx, value);
        if (impl != NULL)
            formatted = debug_format_str_value(impl, buffer);
    }
    if (ctx != NULL)
        ctx->exception = savedException;

    if (!formatted)
    {
        debug_buffer_clear(buffer);
        debug_buffer_append_char(buffer, '<');
        debug_append_value_type(buffer, value);
        debug_buffer_appendf(buffer, " @ %p>", (void *)value);
    }
    return true;
}

const char *biu_debug_var_value(biu_ptr var_desc)
{
    biu_tuple *desc = debug_var_desc_of(var_desc);
    debug_buffer_clear(&g_value_buffer);
    if (desc == NULL)
    {
        debug_buffer_append(&g_value_buffer, "<invalid var_desc>");
        return debug_buffer_result(&g_value_buffer);
    }
    const biu_ptr value = biu_slot_ptr(desc->value[BIU_VAR_VALUE_FIELD]);
    debug_format_value(g_debug_ctx, value, &g_value_buffer);
    return debug_buffer_result(&g_value_buffer);
}

biu_ptr biu_debug_var_value_ptr(biu_ptr var_desc)
{
    biu_tuple *desc = debug_var_desc_of(var_desc);
    if (desc == NULL)
        return NULL;
    return biu_slot_ptr(desc->value[BIU_VAR_VALUE_FIELD]);
}

// ---- class 实例数据成员读取 ------------------------------------------------
//
// 数据成员来自 class 的**合并实例成员索引表**（class body[3]），实例对应 body[k]。
// 方法项（def）的约束恒为 NULL；字段通常有非空约束，唯一合法的空约束字段是显式
// `let x: None`（值恒为 NULL）。因此可只读地判定：
//   * 约束非 NULL → 字段；
//   * 约束 NULL、值非 NULL → 方法/非字段（含装饰后返回非 None 的方法）；
//   * 约束 NULL、值 NULL、名字非 "__init__" → None 字段；
//   * 约束 NULL、名字 "__init__" → 实例方法 / 未定义的隐式占位，排除。
// 内建 class（名字以 "builtin." 开头）实例不提供成员视图；它们由运行时直接实现，
// 宿主/用户看到的应是语言对象，而不是其内部槽位。

typedef struct
{
    biu_object *instance;
    biu_tuple *members;
    size_t count;
} DebugMemberContext;

static bool debug_class_is_builtin(const biu_object *cls)
{
    if (cls == NULL || cls->size <= BIU_CLASS_NAME_FIELD)
        return false;
    biu_ptr namePtr = biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]);
    if (namePtr == NULL || ((biu_object *)namePtr)->head.type != GC_TYPE_BYTES)
        return false;
    const biu_bytes *name = (const biu_bytes *)namePtr;
    static const char prefix[] = "builtin.";
    const size_t prefixLen = sizeof(prefix) - 1;
    return name->size >= prefixLen && memcmp(name->value, prefix, prefixLen) == 0;
}

static bool debug_member_context_init(biu_ptr value, DebugMemberContext *out)
{
    if (value == NULL || ((biu_object *)value)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *instance = (biu_object *)value;
    // 普通实例（不是 class / 函数/枚举/接口/类型特化等内部对象）
    if (instance->extendType != 0)
        return false;
    if (instance->type == NULL ||
        ((biu_object *)instance->type)->head.type != GC_TYPE_OBJECT)
        return false;
    biu_object *cls = biu_class_of((biu_ptr)instance->type);
    if (cls == NULL || debug_class_is_builtin(cls))
        return false;
    if (cls->size <= BIU_CLASS_MEMBER_INDEX_FIELD)
        return false;
    biu_ptr memberPtr = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
    if (memberPtr == NULL || ((biu_object *)memberPtr)->head.type != GC_TYPE_TUPLE)
        return false;
    biu_tuple *members = (biu_tuple *)memberPtr;
    if (members->size % BIU_MEMBER_INDEX_STRIDE != 0)
        return false;
    const size_t count = members->size / BIU_MEMBER_INDEX_STRIDE;
    if (count > instance->size)
        return false; // 索引表与实例容量不一致的畸形对象
    out->instance = instance;
    out->members = members;
    out->count = count;
    return true;
}

static bool debug_member_is_data(const DebugMemberContext *ctx, size_t rawIndex,
                                 biu_ptr *nameOut, biu_ptr *constraintOut, biu_ptr *valueOut)
{
    if (rawIndex >= ctx->count)
        return false;
    biu_ptr rawName = ctx->members->value[rawIndex * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF];
    biu_ptr name = biu_slot_ptr(rawName);
    if (name == NULL || ((biu_object *)name)->head.type != GC_TYPE_BYTES)
        return false;
    biu_ptr constraint = biu_slot_ptr(ctx->members->value[rawIndex * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF]);
    biu_ptr value = biu_slot_ptr(ctx->instance->body[rawIndex]);

    bool isData = false;
    if (constraint != NULL)
    {
        isData = true;
    }
    else
    {
        const biu_bytes *nameBytes = (const biu_bytes *)name;
        static const char implicitInit[] = "__init__";
        const size_t implicitInitLen = sizeof(implicitInit) - 1;
        const bool isInit = nameBytes->size == implicitInitLen &&
                            memcmp(nameBytes->value, implicitInit, implicitInitLen) == 0;
        if (!isInit && value == NULL)
            isData = true;
    }
    if (!isData)
        return false;
    if (nameOut != NULL)
        *nameOut = name;
    if (constraintOut != NULL)
        *constraintOut = constraint;
    if (valueOut != NULL)
        *valueOut = value;
    return true;
}

static bool debug_find_data_member(const DebugMemberContext *ctx, size_t dataIndex,
                                   biu_ptr *nameOut, biu_ptr *constraintOut, biu_ptr *valueOut)
{
    size_t seen = 0;
    for (size_t rawIndex = 0; rawIndex < ctx->count; ++rawIndex)
    {
        biu_ptr name = NULL;
        biu_ptr constraint = NULL;
        biu_ptr value = NULL;
        if (!debug_member_is_data(ctx, rawIndex, &name, &constraint, &value))
            continue;
        if (seen == dataIndex)
        {
            if (nameOut != NULL)
                *nameOut = name;
            if (constraintOut != NULL)
                *constraintOut = constraint;
            if (valueOut != NULL)
                *valueOut = value;
            return true;
        }
        ++seen;
    }
    return false;
}

int biu_debug_member_supported(biu_ptr value)
{
    DebugMemberContext ctx;
    return debug_member_context_init(value, &ctx) ? 1 : 0;
}

size_t biu_debug_member_count(biu_ptr value)
{
    DebugMemberContext ctx;
    if (!debug_member_context_init(value, &ctx))
        return 0;
    size_t count = 0;
    for (size_t rawIndex = 0; rawIndex < ctx.count; ++rawIndex)
        if (debug_member_is_data(&ctx, rawIndex, NULL, NULL, NULL))
            ++count;
    return count;
}

const char *biu_debug_member_name(biu_ptr value, size_t index)
{
    DebugMemberContext ctx;
    biu_ptr name = NULL;
    debug_buffer_clear(&g_name_buffer);
    if (!debug_member_context_init(value, &ctx) ||
        !debug_find_data_member(&ctx, index, &name, NULL, NULL))
        return debug_buffer_result(&g_name_buffer);
    debug_append_bytes_or(&g_name_buffer, name, "");
    return debug_buffer_result(&g_name_buffer);
}

const char *biu_debug_member_type(biu_ptr value, size_t index)
{
    DebugMemberContext ctx;
    biu_ptr constraint = NULL;
    debug_buffer_clear(&g_type_buffer);
    if (!debug_member_context_init(value, &ctx) ||
        !debug_find_data_member(&ctx, index, NULL, &constraint, NULL))
    {
        debug_buffer_append(&g_type_buffer, "?");
        return debug_buffer_result(&g_type_buffer);
    }
    debug_append_type_name(&g_type_buffer, constraint);
    return debug_buffer_result(&g_type_buffer);
}

const char *biu_debug_member_value(biu_ptr value, size_t index)
{
    DebugMemberContext ctx;
    biu_ptr memberValue = NULL;
    debug_buffer_clear(&g_value_buffer);
    if (!debug_member_context_init(value, &ctx) ||
        !debug_find_data_member(&ctx, index, NULL, NULL, &memberValue))
    {
        debug_buffer_append(&g_value_buffer, "<invalid member>");
        return debug_buffer_result(&g_value_buffer);
    }
    debug_format_value(g_debug_ctx, memberValue, &g_value_buffer);
    return debug_buffer_result(&g_value_buffer);
}

biu_ptr biu_debug_member_value_ptr(biu_ptr value, size_t index)
{
    DebugMemberContext ctx;
    biu_ptr memberValue = NULL;
    if (!debug_member_context_init(value, &ctx) ||
        !debug_find_data_member(&ctx, index, NULL, NULL, &memberValue))
        return NULL;
    return memberValue; // debug_find_data_member 已返回 biu_slot_ptr 归一化值
}
