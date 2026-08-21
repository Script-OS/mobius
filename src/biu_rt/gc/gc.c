#include "gc.h"
#include <string.h>
#include <time.h>

#define GC_MAX_SPAN (2 * 60)

#define PTR_ALIGNMENT sizeof(uintptr_t)

#ifndef PERFECT_HEAP
#define addGCItem(state, item, pin)                         \
    (item)->gcInfo.unpin = !pin;                            \
    (item)->gcInfo.mark = state->currentWhite ^ GC_MARKING; \
    LockFreeEnQueue(state->objectQueue, (item));            \
    LockFreeEnQueue(state->grayQueue, (item))
#else
#define addGCItem(state, item, pin)
#endif

biu_native *createGCNative(GCState *state, bool pin, uintptr_t value)
{
    biu_native *ret = mm_alloc_aligned(state->heap, sizeof(biu_native), PTR_ALIGNMENT);
    ret->head.type = GC_TYPE_NATIVE;
    ret->value = value;
    addGCItem(state, (biu_ptr)ret, pin);
    return ret;
}

biu_bytes *createGCBytes(GCState *state, bool pin, size_t size)
{
    biu_bytes *ret = mm_alloc_aligned(state->heap, sizeof(biu_bytes) + size, PTR_ALIGNMENT);
    ret->head.type = GC_TYPE_BYTES;
    ret->size = size;
    memset(ret->value, 0, size);
    addGCItem(state, (biu_ptr)ret, pin);
    return ret;
}

biu_tuple *createGCTuple(GCState *state, bool pin, size_t size)
{
    biu_tuple *ret = mm_alloc_aligned(state->heap, sizeof(biu_tuple) + size * PTR_ALIGNMENT, PTR_ALIGNMENT);
    ret->head.type = GC_TYPE_TUPLE;
    ret->size = size;
    memset(ret->value, 0, size * PTR_ALIGNMENT);
    addGCItem(state, (biu_ptr)ret, pin);
    return ret;
}

biu_ref *createGCRef(GCState *state, bool pin, biu_ptr getter, biu_ptr setter)
{
    biu_ref *ret = mm_alloc_aligned(state->heap, sizeof(biu_ref), PTR_ALIGNMENT);
    ret->head.type = GC_TYPE_REF;
    ret->getter = getter;
    ret->getter = setter;
    addGCItem(state, (biu_ptr)ret, pin);
    return ret;
}

biu_object *createGCObject(GCState *state, bool pin, biu_ptr type, BIU_FN finalizer, uint32_t size)
{
    biu_object *ret = mm_alloc_aligned(state->heap, sizeof(biu_object) + size * sizeof(biu_field), PTR_ALIGNMENT);
    ret->head.type = GC_TYPE_OBJECT;
    ret->extendType = 0;
    ret->size = size;
    ret->type = type;
    ret->finalizer = finalizer;
    memset(ret->body, 0, size * sizeof(biu_field));
    addGCItem(state, (biu_ptr)ret, pin);
    return ret;
}

biu_object *createInternalObject(GCState *state, bool pin, uint16_t extendType, BIU_FN finalizer, biu_ptr body)
{
    biu_object *ret = mm_alloc_aligned(state->heap, sizeof(biu_object) + sizeof(biu_field), PTR_ALIGNMENT);
    ret->head.type = GC_TYPE_OBJECT;
    ret->extendType = extendType;
    ret->size = 1;
    ret->type = 0;
    ret->finalizer = finalizer;
    ret->body[0] = biu_field_create(body, 0x00);
    addGCItem(state, (biu_ptr)ret, pin);
    return ret;
}

biu_iface *createGCIface(GCState *state, bool pin, biu_bytes *vTable, biu_object *data)
{
    biu_iface *ret = mm_alloc_aligned(state->heap, sizeof(biu_iface), PTR_ALIGNMENT);
    ret->head.type = GC_TYPE_IFACE;
    ret->vTable = vTable;
    ret->data = data;
    addGCItem(state, (biu_ptr)ret, pin);
    return ret;
}

void releaseGCItem(GCState *state, biu_ptr ptr, void *context)
{
    switch (ptr->type)
    {
    case GC_TYPE_NATIVE:
        mm_free(state->heap, ptr, sizeof(biu_native));
        break;
    case GC_TYPE_BYTES:
        mm_free(state->heap, ptr, sizeof(biu_bytes) + ((biu_bytes *)ptr)->size);
        break;
    case GC_TYPE_TUPLE:
        mm_free(state->heap, ptr, sizeof(biu_tuple) + ((biu_tuple *)ptr)->size * PTR_ALIGNMENT);
        break;
    case GC_TYPE_REF:
        mm_free(state->heap, ptr, sizeof(biu_ref));
        break;
    case GC_TYPE_OBJECT:
    {
        biu_object *obj = (biu_object *)ptr;
        if (obj->finalizer != NULL)
        {
            obj->finalizer(NULL, context);
        }
        mm_free(state->heap, ptr, sizeof(biu_object));
    }
    case GC_TYPE_IFACE:
        mm_free(state->heap, ptr, sizeof(biu_iface));
        break;
        break;
    }
}

bool isPtrNone(biu_ptr ptr)
{
    return ptr == NULL;
}

void mmGCHook(size_t size, void *ctx)
{
    size_t lastSize = atomic_load(&((GCState *)ctx)->lastSize);
    if (size >= lastSize * 2)
    {
        atomic_store(&((GCState *)ctx)->gcSize, size);
        cnd_signal(&((GCState *)ctx)->gcCond);
    }
}

GCState *createGCState()
{
    mm_heap_ptr heap = mm_create_heap(mmGCHook, NULL);
    mm_heap_ptr queueHeap = mm_create_heap(NULL, NULL);
    GCState *ret = mm_alloc_aligned(heap, sizeof(GCState), PTR_ALIGNMENT);
    heap->hook_ctx = ret;
    ret->heap = heap;
    ret->queueHeap = queueHeap;
#ifndef PERFECT_HEAP
    ret->objectQueue = createQueue(queueHeap);
#endif
    ret->grayQueue = createQueue(queueHeap);
    ret->stage = GC_STAGE_BLANK;
    ret->currentWhite = GC_UNMARK_0;
    ret->lastSize = 0;
    cnd_init(&ret->gcCond);
    mtx_init(&ret->gcCondMtx, mtx_plain);
    cnd_init(&ret->loopCond);
    mtx_init(&ret->loopCondMtx, mtx_plain);
    return ret;
}

void releaseGCState(GCState *state)
{
    cnd_signal(&state->loopCond);
    cnd_wait(&state->loopCond, &state->loopCondMtx);
    cnd_destroy(&state->loopCond);
    mtx_destroy(&state->loopCondMtx);
    cnd_destroy(&state->gcCond);
    mtx_destroy(&state->gcCondMtx);
    // easy free all, maybe release others
    mm_release_heap(&state->queueHeap);
    mm_release_heap(&state->heap);
}

void gc_gray(GCState *state, biu_ptr ptr)
{
    if (ptr != NULL && (ptr->gcInfo.mark ^ state->currentWhite) != GC_MARK)
    {
        ptr->gcInfo.mark ^= GC_MARKING;
        LockFreeEnQueue(state->grayQueue, ptr);
    }
}

void pinGCItem(GCState *state, biu_ptr item)
{
    item->gcInfo.unpin = false;
    gc_gray(state, item);
}

void gc_mark_step(GCState *state)
{
    atomic_store(&state->stage, GC_STAGE_MARK);
    biu_ptr it = LockFreeDeQueue(state->grayQueue);
    while (it != NULL)
    {
        if ((it->gcInfo.mark ^ state->currentWhite) != GC_MARK)
        {
            it->gcInfo.mark = state->currentWhite ^ GC_MARK;
            switch (it->type)
            {
            case GC_TYPE_TUPLE:
            {
                biu_tuple *cased = (biu_tuple *)it;
                for (int i = 0; i < cased->size; i++)
                {
                    if (!isPtrNone(cased->value[i]))
                        gc_gray(state, cased->value[i]);
                }
                break;
            }
            case GC_TYPE_REF:
            {
                biu_ref *cased = (biu_ref *)it;
                if (!isPtrNone(cased->getter))
                    gc_gray(state, cased->getter);
                if (!isPtrNone(cased->setter))
                    gc_gray(state, cased->setter);
                break;
            }
            case GC_TYPE_OBJECT:
            {
                biu_object *cased = (biu_object *)it;
                if (cased->extendType == 0)
                {
                    if (!isPtrNone(cased->type))
                        gc_gray(state, cased->type);
                    for (int i = 0; i < cased->size; i++)
                    {
                        biu_ptr item = (biu_ptr)biu_field_get_ptr(cased->body[i]);
                        if (!isPtrNone(item))
                            gc_gray(state, item);
                    }
                }
                break;
            }
            case GC_TYPE_IFACE:
            {
                biu_iface *cased = (biu_iface *)it;
                if (!isPtrNone((biu_ptr)cased->vTable))
                    gc_gray(state, (biu_ptr)cased->vTable);
                if (!isPtrNone((biu_ptr)cased->data))
                    gc_gray(state, (biu_ptr)cased->data);
                break;
            }
            case GC_TYPE_NATIVE:
            case GC_TYPE_BYTES:
                break;
            }
        }
        it = LockFreeDeQueue(state->grayQueue);
    }
}

#ifndef PERFECT_HEAP
void gc_prepare_step(GCState *state)
{
    // search lock objects to preparing gray-queue
    atomic_store(&state->stage, GC_STAGE_PREPARE);
    QueueNode *it = state->objectQueue->head.ptr;
    it = it->next.ptr;
    while (it != NULL)
    {
        biu_ptr data = it->data;
        if (data == NULL)
            continue;
        if (!data->gcInfo.unpin)
        {
            data->gcInfo.mark = state->currentWhite ^ GC_MARKING;
            LockFreeEnQueue(state->grayQueue, data);
        }
    }
}

void gc_sweep_step(GCState *state, void *context)
{
    atomic_store(&state->stage, GC_STAGE_SWEEP);
    Queue *oldObjects = state->objectQueue;
    Queue *newObjects = createQueue(state->queueHeap);
    while (!atomic_compare_exchange_weak(&state->objectQueue, &oldObjects, newObjects))
    {
        oldObjects = state->objectQueue;
    }
    biu_ptr it = LockFreeDeQueue(oldObjects);
    while (it != NULL)
    {
        if (it->gcInfo.mark == state->currentWhite && it->gcInfo.unpin)
        {
            releaseGCItem(state, it, context);
        }
        else
        {
            LockFreeEnQueue(newObjects, it);
        }
    }
    releaseQueue(&oldObjects);
}
#else
typedef struct
{
    GCState *state;
    void *context;
} GCHeapScanCtx;

bool gc_prepare_scan(const mi_heap_t *heap, const mi_heap_area_t *area, void *block, size_t block_size, void *arg)
{
    if (block == NULL)
        return true;
    GCHeapScanCtx *ctx = (GCHeapScanCtx *)arg;
    GCState *state = ctx->state;
    biu_ptr data = (biu_ptr)block;
    if (!data->gcInfo.unpin)
    {
        data->gcInfo.mark = state->currentWhite ^ GC_MARKING;
        LockFreeEnQueue(state->grayQueue, data);
    }
    return true;
}

void gc_prepare_step(GCState *state)
{
    // search lock objects to preparing gray-queue
    atomic_store(&state->stage, GC_STAGE_PREPARE);
    GCHeapScanCtx ctx = {state, NULL};
    mi_heap_visit_blocks(state->heap->impl, true, &gc_prepare_scan, &ctx);
}

bool gc_sweep_scan(const mi_heap_t *heap, const mi_heap_area_t *area, void *block, size_t block_size, void *arg)
{
    if (block == NULL)
        return true;
    GCHeapScanCtx *ctx = (GCHeapScanCtx *)arg;
    GCState *state = ctx->state;
    biu_ptr data = (biu_ptr)block;
    if (data->gcInfo.mark == state->currentWhite && data->gcInfo.unpin)
        releaseGCItem(state, data, ctx->context);
    return true;
}

void gc_sweep_step(GCState *state, void *context)
{
    atomic_store(&state->stage, GC_STAGE_SWEEP);
    GCHeapScanCtx ctx = {state, NULL};
    mi_heap_visit_blocks(state->heap->impl, true, &gc_sweep_scan, &ctx);
}
#endif

void GCCollect(GCState *state, void *context)
{
    uint8_t oldWhite = state->currentWhite;
    uint8_t newWhite = oldWhite ^ GC_MARKING;
    while (!atomic_compare_exchange_weak(&state->currentWhite, &oldWhite, newWhite))
    {
        oldWhite = state->currentWhite;
        newWhite = oldWhite ^ GC_MARKING;
    }
    gc_prepare_step(state);
    gc_mark_step(state);
    gc_sweep_step(state, context);
    atomic_store(&state->stage, GC_STAGE_BLANK);
}

void GCLoop(GCState *state, void *context)
{
    struct timespec tm;
    while (true)
    {
        timespec_get(&tm, TIME_UTC);
        if (cnd_timedwait(&state->loopCond, &state->loopCondMtx, &tm) == thrd_success)
        {
            cnd_signal(&state->loopCond);
            return;
        }
        tm.tv_sec += GC_MAX_SPAN;
        int waitRet = cnd_timedwait(&state->gcCond, &state->gcCondMtx, &tm);
        if (waitRet != thrd_timedout)
        {
            if (state->gcSize < state->lastSize * 2)
            {
                continue;
            }
            atomic_store(&state->lastSize, state->gcSize);
        }
        GCCollect(state, context);
    }
}
