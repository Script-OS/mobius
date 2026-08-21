// 单元测试：biu_rt 无锁队列（src/biu_rt/gc/queue.h + queue.c）
//
// 测试基准（oracle）：
//   docs/grammar/gc.md §8（队列：哨兵节点、Michael–Scott 无锁出入队、16 字节 CAS、counter 防 ABA）
//
// 约定：
//   - 每个用例经 QueueFixture 独立建堆（mm_create_heap）+ 独立队列，互不污染；
//     析构先 releaseQueue（空队列才释放）再 mm_release_heap。
//   - 负载数据一律使用伪指针值（intptr_t 强转 void*），队列不解释、不解引用负载。
//   - 结构字段（head/tail/next/data/counter）由 queue.h 公开，可直接断言不变量。
//   - 线程边界：队列按 docs/grammar/gc.md §1/§9 仅限**单 GCState 单线程**使用——
//     LockFree* 出入队内部的节点分配走 q->heap（mimalloc 每线程堆，2.0.5 头注释明确
//     「只能由创建它的线程分配」），跨线程共享同一队列即未定义行为。
//     因此本文件不设跨线程竞争用例；并发由「每线程独立 GCState」模型扩展（§9）。
//
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）；链接 biu_rt（共享库，C ABI）。

#include <catch2/catch_all.hpp>

#include <atomic>
#include <cstdint>

#include "../src/biu_rt/gc/queue.h"

namespace
{
    // 独立堆 + 队列的 RAII 夹具：析构释放（空队列）后销毁堆
    struct QueueFixture
    {
        mm_heap_ptr heap;
        Queue *q;

        QueueFixture() : heap(mm_create_heap(nullptr, nullptr)), q(createQueue(heap)) {}

        ~QueueFixture()
        {
            if (q != nullptr)
            {
                releaseQueue(&q); // 测试后队列应已排空；非空时 releaseQueue 返回 false，由 mi_heap_destroy 兜底
            }
            mm_release_heap(&heap);
        }
    };

    // 伪指针负载（intptr_t → void*），与真实指针区分便于断言
    inline void *payload(intptr_t v)
    {
        return reinterpret_cast<void *>(v);
    }

    inline intptr_t valueOf(void *p)
    {
        return reinterpret_cast<intptr_t>(p);
    }

    // 单线程下读取队列原子字段：head/tail/next 均为 16 字节原子单元
    // （std::atomic<QueueCountPtr> 无 operator->，成员访问经 load() 解出底层值）
    inline QueueCountPtr headOf(Queue *q) { return q->head.load(); }
    inline QueueCountPtr tailOf(Queue *q) { return q->tail.load(); }
    inline QueueCountPtr nextOf(QueueNode *n) { return n->next.load(); }
} // namespace

// ---------------------------------------------------------------------------
// 空队列：DeQueue / LockFreeDeQueue 均返回 NULL；哨兵不变量成立
// ---------------------------------------------------------------------------
TEST_CASE("Queue.EmptyReturnsNull", "[queue]")
{
    QueueFixture f;

    CHECK(DeQueue(f.q) == nullptr);
    CHECK(LockFreeDeQueue(f.q) == nullptr);

    // 哨兵不变量：head == tail（指向 data==NULL 的哨兵节点），counter 均为 0
    CHECK(headOf(f.q).ptr == tailOf(f.q).ptr);
    CHECK(headOf(f.q).ptr->data == nullptr);
    CHECK(nextOf(headOf(f.q).ptr).ptr == nullptr);
    CHECK(headOf(f.q).counter == 0);
    CHECK(tailOf(f.q).counter == 0);
}

// ---------------------------------------------------------------------------
// EnQueue / DeQueue：FIFO 顺序；排空后回到空
// ---------------------------------------------------------------------------
TEST_CASE("Queue.EnqueueDequeueFifo", "[queue]")
{
    QueueFixture f;

    void *a = payload(0x1001);
    void *b = payload(0x1002);
    void *c = payload(0x1003);
    EnQueue(f.q, a);
    EnQueue(f.q, b);
    EnQueue(f.q, c);

    CHECK(DeQueue(f.q) == a);
    CHECK(DeQueue(f.q) == b);
    CHECK(DeQueue(f.q) == c);
    CHECK(DeQueue(f.q) == nullptr);
}

// ---------------------------------------------------------------------------
// LockFreeEnQueue / LockFreeDeQueue：FIFO 顺序；排空后回到空
// ---------------------------------------------------------------------------
TEST_CASE("Queue.LockFreeFifo", "[queue]")
{
    QueueFixture f;

    void *a = payload(0x2001);
    void *b = payload(0x2002);
    void *c = payload(0x2003);
    LockFreeEnQueue(f.q, a);
    LockFreeEnQueue(f.q, b);
    LockFreeEnQueue(f.q, c);

    CHECK(LockFreeDeQueue(f.q) == a);
    CHECK(LockFreeDeQueue(f.q) == b);
    CHECK(LockFreeDeQueue(f.q) == c);
    CHECK(LockFreeDeQueue(f.q) == nullptr);
}

// ---------------------------------------------------------------------------
// 混合访问：普通版与无锁版在同一队列上交替使用，行为一致
// ---------------------------------------------------------------------------
TEST_CASE("Queue.MixedAccess", "[queue]")
{
    QueueFixture f;

    void *a = payload(0x3001);
    void *b = payload(0x3002);
    void *c = payload(0x3003);

    LockFreeEnQueue(f.q, a);
    CHECK(DeQueue(f.q) == a); // 无锁入 + 普通出
    EnQueue(f.q, b);
    CHECK(LockFreeDeQueue(f.q) == b); // 普通入 + 无锁出
    EnQueue(f.q, c);
    LockFreeEnQueue(f.q, c);
    CHECK(DeQueue(f.q) == c);
    CHECK(LockFreeDeQueue(f.q) == c);
    CHECK(DeQueue(f.q) == nullptr);
}

// ---------------------------------------------------------------------------
// 哨兵不变量：全部出队后 head==tail 重新指向哨兵；head counter 逐次递增
// ---------------------------------------------------------------------------
TEST_CASE("Queue.SentinelRestoredAfterDrain", "[queue]")
{
    QueueFixture f;

    void *a = payload(0x4001);
    void *b = payload(0x4002);
    LockFreeEnQueue(f.q, a);
    LockFreeEnQueue(f.q, b);

    CHECK(LockFreeDeQueue(f.q) == a);
    CHECK(LockFreeDeQueue(f.q) == b);

    // 排空后哨兵恢复：head == tail（指向哨兵节点），next 为空；
    // 两次成功出队各推进 head counter 一次（data 字段在旧头节点上已无意义，
    // 出队判空看的是 next.ptr == NULL，故此处不断言 data）
    CHECK(headOf(f.q).ptr == tailOf(f.q).ptr);
    CHECK(nextOf(headOf(f.q).ptr).ptr == nullptr);
    CHECK(headOf(f.q).counter == 2);
    CHECK(tailOf(f.q).counter == 2);
    CHECK(DeQueue(f.q) == nullptr);
    CHECK(LockFreeDeQueue(f.q) == nullptr);

    // 队列可复用：再次入队/出队正常
    EnQueue(f.q, a);
    CHECK(DeQueue(f.q) == a);
}

// ---------------------------------------------------------------------------
// releaseQueue 契约：非空返回 false 且不释放；排空后返回 true 且 *q 置 NULL
// ---------------------------------------------------------------------------
TEST_CASE("Queue.ReleaseQueueContract", "[queue]")
{
    QueueFixture f;

    void *a = payload(0x5001);
    EnQueue(f.q, a);

    Queue *qp = f.q;
    CHECK_FALSE(releaseQueue(&qp)); // 非空：拒绝释放
    CHECK(qp == f.q);               // 指针未被改写

    CHECK(DeQueue(f.q) == a);
    CHECK(releaseQueue(&qp)); // 空：释放成功
    CHECK(qp == nullptr);

    f.q = nullptr; // 已释放，避免析构重复 releaseQueue
}

// ---------------------------------------------------------------------------
// 顺序压力：1000 个元素无锁入队，FIFO 精确出队
// ---------------------------------------------------------------------------
TEST_CASE("Queue.SequentialStress", "[queue]")
{
    QueueFixture f;

    constexpr int kTotal = 1000;
    for (int i = 0; i < kTotal; ++i)
    {
        LockFreeEnQueue(f.q, payload(i));
    }
    for (int i = 0; i < kTotal; ++i)
    {
        CHECK(valueOf(LockFreeDeQueue(f.q)) == i);
    }
    CHECK(LockFreeDeQueue(f.q) == nullptr);
}
