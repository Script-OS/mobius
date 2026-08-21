#include "queue.h"

bool compareCountPtr(QueueCountPtr *a, QueueCountPtr *b)
{
    return a->ptr == b->ptr && a->counter == b->counter;
}

Queue *createQueue(mm_heap_ptr heap)
{
    Queue *q = mm_alloc_aligned(heap, sizeof(Queue), sizeof(QueueCountPtr));
    QueueNode *n = mm_alloc(heap, sizeof(QueueNode));
    n->next.ptr = NULL;
    n->next.counter = 0;
    n->data = NULL;
    QueueCountPtr ptr = {
        .ptr = n,
        .counter = 0,
    };
    q->head = ptr;
    q->tail = ptr;
    q->heap = heap;
    return q;
}

bool releaseQueue(Queue **q)
{
    if (q == NULL)
        return true;
    if ((*q)->head.ptr != (*q)->tail.ptr)
    {
        return false;
    }
    mm_free((*q)->heap, (*q)->head.ptr, sizeof(QueueNode));
    mm_free((*q)->heap, *q, sizeof(Queue));
    *q = NULL;
    return true;
}

void EnQueue(Queue *q, void *data)
{
    QueueNode *n = mm_alloc(q->heap, sizeof(QueueNode));
    n->next.ptr = NULL;
    n->next.counter = 0;
    QueueCountPtr ptr = {
        .ptr = n,
        .counter = q->tail.counter + 1,
    };
    n->data = data;
    q->tail.ptr->next = ptr;
    q->tail = ptr;
}

void *DeQueue(Queue *q)
{
    // 头节点为哨兵（data == NULL）：跳过哨兵取首个真实节点
    QueueCountPtr head = q->head;
    QueueNode *first = head.ptr->next.ptr;
    if (first == NULL)
    {
        return NULL;
    }
    void *ret = first->data;
    q->head.ptr = first;
    q->head.counter = head.counter + 1;
    mm_free(q->heap, head.ptr, sizeof(QueueNode));
    return ret;
}

void LockFreeEnQueue(Queue *q, void *data)
{
    QueueCountPtr tail;
    QueueNode *n = mm_alloc(q->heap, sizeof(QueueNode));
    n->data = data;
    n->next.ptr = NULL;
    n->next.counter = 0;
    while (true)
    {
        tail = q->tail;
        QueueCountPtr next = tail.ptr->next;
        if (compareCountPtr(&tail, &q->tail))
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
        QueueCountPtr head = q->head;
        QueueCountPtr tail = q->tail;
        QueueCountPtr next = head.ptr->next;
        if (!compareCountPtr(&head, &q->head))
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
