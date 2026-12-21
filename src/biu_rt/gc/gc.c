#include "gc.h"
#include "call.h"      // 完整 runtime_ctx 定义（releaseGCItem IFACE 分支读 ctx->vtableCache）
#include "hash_map.h"  // biu_hash_map_*（IFACE 分支的缓存条目匹配 / 移除）
#include <stdatomic.h>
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
    ret->setter = setter;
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
    ret->interfaceType = NULL;
    addGCItem(state, (biu_ptr)ret, pin);
    if (vTable != NULL)
        biu_vtable_retain(vTable); // 引用计数（仅 cache-managed vTable +1；普通 bytes no-op）
    return ret;
}

void releaseGCItem(GCState *state, biu_ptr ptr, void *context)
{
    // context 为 GCCollect / GCLoop 传入的运行时上下文（runtime_ctx*）：透传给终结器作为其 ctx（见 call.md §2.2）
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
            // 三参 BIU_FN（见 call.md）：ctx=GCCollect / GCLoop 传入的 context（透传，调用方应提供
            // 非 NULL 的运行时上下文）、callee=被终结对象本身、args=固定空 biu_tuple（协议要求非 NULL）
            obj->finalizer((runtime_ctx *)context, (biu_ptr)obj, (biu_ptr)state->emptyTuple);
        }
        mm_free(state->heap, ptr, sizeof(biu_object) + obj->size * sizeof(biu_field));
        break;
    }
    case GC_TYPE_IFACE:
    {
        biu_iface *iface = (biu_iface *)ptr;
        // vTable 引用计数释放（docs/type_sys.md §9.4）：仅当 vTable 指针与缓存中活条目值
        // 指针等值时触碰该 vTable——sweep 按分配序处理对象队列，死亡的非缓存 vTable 可能
        // 已被本 sweep 先释放（早于引用它的 iface），故绝不解引用 iface->vTable 内容，
        // 只做指针等值比较；命中 = 缓存活条目（map pin=true → 必存活）→ 可安全 release。
        // context 契约：可能有 iface 被回收时 GCCollect/GCLoop 的 context 应为 runtime_ctx*；
        // 非 runtime_ctx / NULL → 跳过引用计数维护（缓存条目驻留为 memo，正确性不受损）。
        if (iface->vTable != NULL)
        {
            runtime_ctx *ctx = (runtime_ctx *)context;
            if (ctx != NULL && ctx->vtableCache != NULL)
            {
                for (size_t i = biu_hash_map_first(ctx->vtableCache); i != BIU_HASH_MAP_NPOS;
                     i = biu_hash_map_next(ctx->vtableCache, i))
                {
                    if (biu_hash_map_value_at(ctx->vtableCache, i) == (biu_ptr)iface->vTable)
                    {
                        biu_vtable_release(iface->vTable);
                        if (biu_vtable_refcount(iface->vTable) == 0)
                        {
                            // 引用归零 → 移除缓存条目：remove 内部经 hash/eq 挂载 args 到
                            // callerFrame->value[BIU_FRAME_ARGS]（save/restore 保护在飞挂载），
                            // 且可能触发重建（分配）——队列模式 sweep 容忍分配（终结器本就
                            // 任意分配；PERFECT_HEAP 默认关，见 gc.h L18）。remove 失败无碍
                            // （条目保留，仍返回正确 vTable）。
                            biu_ptr saved = ctx->callerFrame != NULL
                                                ? ctx->callerFrame->value[BIU_FRAME_ARGS]
                                                : NULL;
                            biu_hash_map_remove(ctx, ctx->vtableCache,
                                                biu_hash_map_key_at(ctx->vtableCache, i));
                            if (ctx->callerFrame != NULL)
                                ctx->callerFrame->value[BIU_FRAME_ARGS] = saved;
                        }
                        break;
                    }
                }
            }
        }
        mm_free(state->heap, ptr, sizeof(biu_iface));
        break;
    }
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
    // GCState 从默认堆分配：GCState 自身不是 GC 对象，且必须先挂好 hook_ctx，
    // 否则首次 GC 堆分配触发 mmGCHook 时解引用 NULL（也符合 PERFECT_HEAP「堆上只有 GC 对象」）。
    GCState *ret = mm_default_alloc(sizeof(GCState));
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
    // 固定空 biu_tuple：终结器 args 参数（调用协议要求 args 非 NULL，见 call.md）。
    // 无引用方，必须 pin 固定，否则两个周期后即被回收。
    ret->emptyTuple = createGCTuple(ret, true, 0);
    return ret;
}

void releaseGCState(GCState *state)
{
    cnd_signal(&state->loopCond);
    // GCLoop 线程的 join 属未来多线程工作：这里用有界等待（1s）替代无条件等待，
    // 避免 GCLoop 未运行/已退出时永久挂起（cnd_signal 不排队）。
    // cnd_timedwait 要求调用前持有对应互斥锁（C11 规范），故先 mtx_lock。
    struct timespec tm;
    timespec_get(&tm, TIME_UTC);
    tm.tv_sec += 1;
    mtx_lock(&state->loopCondMtx);
    cnd_timedwait(&state->loopCond, &state->loopCondMtx, &tm);
    mtx_unlock(&state->loopCondMtx);
    cnd_destroy(&state->loopCond);
    mtx_destroy(&state->loopCondMtx);
    cnd_destroy(&state->gcCond);
    mtx_destroy(&state->gcCondMtx);
    // easy free all, maybe release others
    mm_release_heap(&state->queueHeap);
    mm_release_heap(&state->heap);
    mm_default_free(state, sizeof(GCState));
}

void gc_gray(GCState *state, biu_ptr ptr)
{
    // 纯赋灰原语：非 NULL、非黑色对象一律赋灰入队。不感知「未填」哨兵语义——
    // 哨兵仅可能出现在 tuple 槽位，由 gc_mark_step 的 GC_TYPE_TUPLE 分支在调用前
    // 显式排除（与各分支对 NULL 的 isPtrNone 调用点过滤同构，见 gc.md §3.4）。
    if (ptr != NULL &&
        (ptr->gcInfo.mark ^ state->currentWhite) != GC_MARK)
    {
        // 非黑色对象一律显式赋灰并入队：白/灰/旧黑 → 灰（cw ^ GC_MARKING）。
        // 黑色（本周期已标记，mark == cw ^ GC_MARK）跳过，避免重复遍历。
        // 由此建立不变量：灰队列内元素必为灰色。
        ptr->gcInfo.mark = state->currentWhite ^ GC_MARKING;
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
                    // 槽位可为 biu_field（低 2 位 tag，见 docs/type_sys.md §12 接口描述表），
                    // 每个槽位按固定顺序处理（gc.md §3.4）：
                    //   ① 哨兵判断基于【原始未掩码值】：全 F 哨兵（BIU_PTR_UNFILLED，
                    //      biu_call 装配期写入 final 槽位，见 call.md §4.1 步骤 4）掩码后
                    //      变形为 0xFF..FFFC——既非 NULL 也非哨兵，先掩码会误入 gc_gray，
                    //      对垃圾指针解引用即 UB。故须先用原始值排除。
                    //   ② 墓碑判断基于【原始未掩码值的 tag】：hash_map 的 keys tuple 用
                    //      tag=2 标记墓碑（BIU_TUPLE_TAG_TOMBSTONE，高 32 位为跳过数量，
                    //      见 docs/runtime/hash_map.md）。墓碑不是指针，掩码后其高 32 位
                    //      会变形为垃圾指针误入 gc_gray，故须在掩码前按 tag 排除。
                    //   ③ 掩码低 2 位得到实际指针（清除 tag）。
                    //   ④ NULL 判断基于【掩码后值】：tag 非 0 的 NULL 指针
                    //      （如 tag=1 ptr=0 → 原始值 0b01）≠ 0，裸值判断会漏判；
                    //      掩码后为 0 才能正确识别。
                    //   ⑤ 通过后 gc_gray。
                    if (cased->value[i] == BIU_PTR_UNFILLED)
                        continue;
                    if (biu_field_get_tag(cased->value[i]) == BIU_TUPLE_TAG_TOMBSTONE)
                        continue;
                    biu_ptr p = (biu_ptr)biu_field_get_ptr(cased->value[i]);
                    if (isPtrNone(p))
                        continue;
                    gc_gray(state, p);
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
                // 统一遍历：extendType 与 GC 标记无关（0 或非 0 一律遍历
                // type + body[0..size)）——module 对象（extendType != 0、
                // body[0]=biu_bytes 名、body[1]=closure 变量环境，见 layout.md §6）
                // 的标记方式与普通对象一致（gc.md §3.4）。
                biu_object *cased = (biu_object *)it;
                if (!isPtrNone(cased->type))
                    gc_gray(state, cased->type);
                for (int i = 0; i < cased->size; i++)
                {
                    biu_ptr item = (biu_ptr)biu_field_get_ptr(cased->body[i]);
                    if (!isPtrNone(item))
                        gc_gray(state, item);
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
                if (!isPtrNone((biu_ptr)cased->interfaceType))
                    gc_gray(state, (biu_ptr)cased->interfaceType);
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
    // head/tail/next 为 _Atomic(QueueCountPtr)：统一经 atomic_load 读整值，不做成员访问
    Queue *oq = atomic_load(&state->objectQueue);
    QueueNode *it = atomic_load(&oq->head).ptr;
    it = atomic_load(&it->next).ptr;
    while (it != NULL)
    {
        biu_ptr data = it->data;
        it = atomic_load(&it->next).ptr; // 先推进，保证 data == NULL 时 continue 不造成死循环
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
        // 存活判定：本周期被标记为黑（mark == cw ^ GC_MARK）；其余（白/灰/旧黑）且未 pin 则回收
        if ((it->gcInfo.mark ^ state->currentWhite) != GC_MARK && it->gcInfo.unpin)
        {
            releaseGCItem(state, it, context);
        }
        else
        {
            LockFreeEnQueue(newObjects, it);
        }
        it = LockFreeDeQueue(oldObjects);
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
    // 存活判定同 gc_sweep_step：本周期被标记为黑才存活
    if ((data->gcInfo.mark ^ state->currentWhite) != GC_MARK && data->gcInfo.unpin)
        releaseGCItem(state, data, ctx->context);
    return true;
}

void gc_sweep_step(GCState *state, void *context)
{
    atomic_store(&state->stage, GC_STAGE_SWEEP);
    GCHeapScanCtx ctx = {state, context};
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
        tm.tv_sec += 1; // 1s 轮询窗口：cnd_signal 不排队，tm=now 会瞬时超时导致停止信号丢失
        mtx_lock(&state->loopCondMtx);
        int loopRet = cnd_timedwait(&state->loopCond, &state->loopCondMtx, &tm);
        mtx_unlock(&state->loopCondMtx);
        if (loopRet == thrd_success)
        {
            cnd_signal(&state->loopCond);
            return;
        }
        timespec_get(&tm, TIME_UTC); // 重新取时间：上一轮 cnd_timedwait 已消费 tm，不能在其基础上累加
        tm.tv_sec += GC_MAX_SPAN;
        mtx_lock(&state->gcCondMtx);
        int waitRet = cnd_timedwait(&state->gcCond, &state->gcCondMtx, &tm);
        mtx_unlock(&state->gcCondMtx);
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
