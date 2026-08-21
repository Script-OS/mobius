#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "mm.h"

#ifdef __cplusplus
// libstdc++ 的 <stdatomic.h> 未映射 atomic_uintptr_t；此处用等价类型补全
// （stdatomic.h 对 _Atomic(T) 的映射即 std::atomic<T>）
#include <atomic>
typedef std::atomic<uintptr_t> atomic_uintptr_t;
#else
#include <stdatomic.h>
#endif

#ifdef __cplusplus
extern "C"
{
#endif

struct QueueNode;

typedef struct
{
    struct QueueNode *ptr;
    atomic_uintptr_t counter;
} QueueCountPtr;

typedef struct QueueNode
{
    QueueCountPtr next;
    void *data;
} QueueNode;

typedef struct
{
    QueueCountPtr head;
    QueueCountPtr tail;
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