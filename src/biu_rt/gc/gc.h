#ifndef BIU_RT_GC_GC_H
#define BIU_RT_GC_GC_H

#include "runtime.h"
#include <stdbool.h>
#include <stdint.h>
#include <threads.h>
#include "mm.h"
#include "queue.h"

#ifdef __cplusplus
#include <atomic>
#define ATOMIC(T) std::atomic<T>
#else
#include <stdatomic.h>
#define ATOMIC(T) _Atomic (T)
#endif

// #define PERFECT_HEAP

#ifdef __cplusplus
extern "C"
{
#endif

    typedef enum
    {
        GC_TYPE_NATIVE,
        GC_TYPE_BYTES,
        GC_TYPE_TUPLE,
        GC_TYPE_REF,
        GC_TYPE_OBJECT,
        GC_TYPE_IFACE,
    } GCType;

    enum MarkType
    {
        GC_UNMARK_0,
        GC_UNMARK_1,
        GC_MARKED_0,
        GC_MARKED_1,
        GC_MARKING = 0b01,
        GC_MARK = 0b10,
    };

    enum GCStage
    {
        GC_STAGE_BLANK,
        GC_STAGE_PREPARE,
        GC_STAGE_MARK,
        GC_STAGE_SWEEP,
    };

    typedef struct
    {
        mm_heap_ptr heap;
        mm_heap_ptr queueHeap;
#ifndef PERFECT_HEAP
        ATOMIC(Queue*) objectQueue;
#endif
        Queue *grayQueue;
        ATOMIC(uint8_t) stage;
        ATOMIC(uint8_t) currentWhite;

        cnd_t gcCond;
        mtx_t gcCondMtx;
        ATOMIC(size_t) lastSize;
        ATOMIC(size_t) gcSize;

        cnd_t loopCond;
        mtx_t loopCondMtx;

        // 固定的空 biu_tuple（createGCState 时创建并 pin 固定）：
        // 终结器（biu_object.finalizer）的 args 参数——调用协议要求 args 非 NULL（见 call.md）。
        biu_tuple *emptyTuple;

        // HashedCollectionFn *hashedFn;
    } GCState;

    biu_native *createGCNative(GCState *state, bool pin, uintptr_t value);
    biu_bytes *createGCBytes(GCState *state, bool pin, size_t size);
    biu_tuple *createGCTuple(GCState *state, bool pin, size_t size);
    biu_ref *createGCRef(GCState *state, bool pin, biu_ptr getter, biu_ptr setter);
    biu_object *createGCObject(GCState *state, bool pin, biu_ptr type, BIU_FN finalizer, uint32_t size);
    biu_object *createInternalObject(GCState *state, bool pin, uint16_t extendType, BIU_FN finalizer, biu_ptr body);
    biu_iface *createGCIface(GCState *state, bool pin, biu_bytes *vTable, biu_object *data);
    void releaseGCItem(GCState *state, biu_ptr ptr, void *context);

    bool isPtrNone(biu_ptr ptr);

    GCState *createGCState();
    void releaseGCState(GCState *state);

    void pinGCItem(GCState *state, biu_ptr item);

#define unpinGCItem(item) \
    ((biu_ptr)item)->gcInfo.unpin = true

#define object_get_field(obj, field) \
    biu_field_get_ptr(((biu_object *)obj)->body[field])

#define object_set_field(obj, field, item, tag) \
    ((biu_object *)obj)->body[field] = biu_field_create(item, tag)
    // TODO: maybe use dijkstra barrier here

#define object_set_field_unpin(obj, field, item, tag) \
    object_set_field(obj, field, item, tag);          \
    unpinGCItem(item)

    // bool GCObjectSetField(GCState *state, GCObject *base, size_t index, biu_ptr item);
    // bool GCArraySetItem(GCState *state, GCArray *base, size_t index, biu_ptr item);
    // GCArray *GCArrayResize(GCState *state, GCArray *array, size_t size);

    void GCCollect(GCState *state, void *context);
    void GCLoop(GCState *state, void *context);

#ifdef __cplusplus
}
#endif

#undef ATOMIC

#endif // BIU_RT_GC_GC_H
