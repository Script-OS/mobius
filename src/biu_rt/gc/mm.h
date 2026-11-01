#ifndef BIU_RT_GC_MM_H
#define BIU_RT_GC_MM_H

#include <mimalloc.h>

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

    typedef void (*mm_hook)(size_t size, void *ctx);

    typedef struct
    {
        ATOMIC(size_t) used; // 堆用量记账（mm.c 以 atomic_fetch_add/sub 原子更新）
        mm_hook hook;
        void *hook_ctx;
        mi_heap_t *impl;
    } mm_heap;
    typedef mm_heap *mm_heap_ptr;

    mm_heap_ptr mm_create_heap(mm_hook hook, void *hook_ctx);
    void mm_release_heap(mm_heap_ptr *heap);

    void *mm_default_alloc(size_t size);
    void *mm_default_alloc_aligned(size_t size, size_t alignment);
    void *mm_default_realloc(void *ptr, size_t oldsize, size_t newsize);
    void *mm_default_realloc_aligned(void *ptr, size_t oldsize, size_t newsize, size_t alignment);
    void mm_default_free(void *ptr, size_t size);

    void *mm_alloc(mm_heap_ptr heap, size_t size);
    void *mm_alloc_aligned(mm_heap_ptr heap, size_t size, size_t alignment);
    void *mm_realloc(mm_heap_ptr heap, void *ptr, size_t oldsize, size_t newsize);
    void *mm_realloc_aligned(mm_heap_ptr heap, void *ptr, size_t oldsize, size_t newsize, size_t alignment);
    void mm_free(mm_heap_ptr heap, void *ptr, size_t size);

#ifdef __cplusplus
}
#endif

#undef ATOMIC

#endif // BIU_RT_GC_MM_H
