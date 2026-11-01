#ifndef BIU_RT_GC_QUEUE_H
#define BIU_RT_GC_QUEUE_H

#include <stdbool.h>
#include <stdint.h>
#include "mm.h"

#ifdef __cplusplus
// C++20 下 libstdc++ 的 <stdatomic.h> 不映射 C 原子类型（仅 C++23 生效），
// 这里统一用 std::atomic<T> / _Atomic(T) 表达原子类型。
#include <atomic>
#define ATOMIC(T) std::atomic<T>
#else
#include <stdatomic.h>
#define ATOMIC(T) _Atomic (T)
#endif

#ifdef __cplusplus
extern "C"
{
#endif

struct QueueNode;

typedef struct
{
    struct QueueNode *ptr;
    uintptr_t counter; // ABA 防护计数（每次推进 +1）；与 ptr 共同构成 16 字节原子单元
} QueueCountPtr;

typedef struct QueueNode
{
    ATOMIC(QueueCountPtr) next;
    void *data;
} QueueNode;

typedef struct
{
    ATOMIC(QueueCountPtr) head;
    ATOMIC(QueueCountPtr) tail;
    mm_heap_ptr heap;
} Queue;

typedef void (*QueueNodeFree)(QueueNode *n);

Queue *createQueue(mm_heap_ptr heap);
bool releaseQueue(Queue **q);

void EnQueue(Queue *q, void *data);
void *DeQueue(Queue *q);

void LockFreeEnQueue(Queue *q, void *data);
void *LockFreeDeQueue(Queue *q);

#ifdef __cplusplus
}
#endif

#undef ATOMIC

#endif // BIU_RT_GC_QUEUE_H
