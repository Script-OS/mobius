#pragma once

#include <stdatomic.h>
#include "mm.h"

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