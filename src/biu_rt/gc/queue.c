#include "queue.h"

// 比较两个 QueueCountPtr 值（ptr + counter 均等）
// 结构体字段为 _Atomic(QueueCountPtr)（16 字节原子单元），
// 不直接做成员访问（GCC 会对 _Atomic 结构体成员访问告警），统一经 atomic_load 读整值后按值比较。
static bool compareCountPtr(QueueCountPtr a, QueueCountPtr b)
{
    return a.ptr == b.ptr && a.counter == b.counter;
}

Queue *createQueue(mm_heap_ptr heap)
{
    Queue *q = mm_alloc_aligned(heap, sizeof(Queue), sizeof(QueueCountPtr));
    QueueNode *n = mm_alloc(heap, sizeof(QueueNode));
    QueueCountPtr zero = {
        .ptr = NULL,
        .counter = 0,
    };
    atomic_store(&n->next, zero);
    n->data = NULL;
    QueueCountPtr ptr = {
        .ptr = n,
        .counter = 0,
    };
    atomic_store(&q->head, ptr);
    atomic_store(&q->tail, ptr);
    q->heap = heap;
    return q;
}

bool releaseQueue(Queue **q)
{
    if (q == NULL)
        return true;
    QueueCountPtr head = atomic_load(&(*q)->head);
    QueueCountPtr tail = atomic_load(&(*q)->tail);
    if (head.ptr != tail.ptr)
    {
        return false;
    }
    mm_free((*q)->heap, head.ptr, sizeof(QueueNode));
    mm_free((*q)->heap, *q, sizeof(Queue));
    *q = NULL;
    return true;
}

void EnQueue(Queue *q, void *data)
{
    QueueNode *n = mm_alloc(q->heap, sizeof(QueueNode));
    QueueCountPtr zero = {
        .ptr = NULL,
        .counter = 0,
    };
    atomic_store(&n->next, zero);
    QueueCountPtr tail = atomic_load(&q->tail);
    QueueCountPtr ptr = {
        .ptr = n,
        .counter = tail.counter + 1,
    };
    n->data = data;
    atomic_store(&tail.ptr->next, ptr);
    atomic_store(&q->tail, ptr);
}

void *DeQueue(Queue *q)
{
    // 头节点为哨兵（data == NULL）：跳过哨兵取首个真实节点
    QueueCountPtr head = atomic_load(&q->head);
    QueueNode *first = atomic_load(&head.ptr->next).ptr;
    if (first == NULL)
    {
        return NULL;
    }
    void *ret = first->data;
    QueueCountPtr newHead = {
        .ptr = first,
        .counter = head.counter + 1,
    };
    atomic_store(&q->head, newHead);
    mm_free(q->heap, head.ptr, sizeof(QueueNode));
    return ret;
}

void LockFreeEnQueue(Queue *q, void *data)
{
    QueueNode *n = mm_alloc(q->heap, sizeof(QueueNode));
    n->data = data;
    QueueCountPtr zero = {
        .ptr = NULL,
        .counter = 0,
    };
    atomic_store(&n->next, zero);
    QueueCountPtr tail;
    while (true)
    {
        tail = atomic_load(&q->tail);
        QueueCountPtr next = atomic_load(&tail.ptr->next);
        if (compareCountPtr(tail, atomic_load(&q->tail)))
        {
            if (next.ptr == NULL)
            {
                QueueCountPtr newPtr = {
                    .ptr = n,
                    .counter = next.counter + 1,
                };
                if (atomic_compare_exchange_strong(&tail.ptr->next, &next, newPtr))
                    break;
            }
            else
            {
                QueueCountPtr newPtr = {
                    .ptr = next.ptr,
                    .counter = tail.counter + 1,
                };
                atomic_compare_exchange_strong(&q->tail, &tail, newPtr);
            }
        }
    }
    QueueCountPtr newPtr = {
        .ptr = n,
        .counter = tail.counter + 1,
    };
    atomic_compare_exchange_strong(&q->tail, &tail, newPtr);
}

void *LockFreeDeQueue(Queue *q)
{
    // 标准 Michael–Scott 出队：
    //   head 稳定时——head==tail 且 next==NULL → 空；head==tail 且 next!=NULL → 帮助推进 tail；
    //   head!=tail → 取 next 节点数据，CAS 推进 head 成功后释放旧头节点；
    //   head 不稳定（被并发修改）→ 重试。
    // 所有终止路径（空队 / 成功出队）统一经 result + break 收束，
    // 函数仅有一个返回值出口，保证所有分支都有返回值。
    void *ret = NULL;
    while (true)
    {
        QueueCountPtr head = atomic_load(&q->head);
        QueueCountPtr tail = atomic_load(&q->tail);
        QueueCountPtr next = atomic_load(&head.ptr->next);
        if (!compareCountPtr(head, atomic_load(&q->head)))
        {
            continue; // head 不稳定，重试
        }
        if (head.ptr == tail.ptr)
        {
            if (next.ptr == NULL)
            {
                break; // 队列为空，result 保持 NULL
            }
            // tail 落后于 head：帮助推进 tail
            QueueCountPtr newPtr = {
                .ptr = next.ptr,
                .counter = tail.counter + 1,
            };
            atomic_compare_exchange_strong(&q->tail, &tail, newPtr);
        }
        else
        {
            ret = next.ptr->data;
            QueueCountPtr newPtr = {
                .ptr = next.ptr,
                .counter = head.counter + 1,
            };
            if (atomic_compare_exchange_strong(&q->head, &head, newPtr))
            {
                mm_free(q->heap, head.ptr, sizeof(QueueNode));
                break; // 成功出队
            }
        }
    }
    return ret;
}
