#include "mm.h"
#include <stdatomic.h>

mm_heap_ptr mm_create_heap(mm_hook hook, void *hook_ctx)
{
    mm_heap_ptr ret = (mm_heap_ptr)mi_malloc(sizeof(mm_heap));
    ret->used = 0;
    ret->hook = hook;
    ret->hook_ctx = hook_ctx;
    ret->impl = mi_heap_new();
    return ret;
}

void mm_release_heap(mm_heap_ptr *heap)
{
    mi_heap_destroy((*heap)->impl);
    mi_free(*heap);
    *heap = NULL;
}

void *mm_default_alloc(size_t size)
{
    return mi_malloc(size);
}

void *mm_default_alloc_aligned(size_t size, size_t alignment)
{
    return mi_malloc_aligned(size, alignment);
}

void *mm_default_realloc(void *ptr, size_t oldsize, size_t newsize)
{
    return mi_realloc(ptr, newsize);
}

void *mm_default_realloc_aligned(void *ptr, size_t oldsize, size_t newsize, size_t alignment)
{
    return mi_realloc_aligned(ptr, newsize, alignment);
}

void mm_default_free(void *ptr, size_t size)
{
    mi_free(ptr);
}

void *mm_alloc(mm_heap_ptr heap, size_t size)
{
    size_t mmsize = atomic_fetch_add(&heap->used, size) + size;
    void *ret = mi_heap_calloc(heap->impl, 1, size);
    if (heap->hook != NULL)
        heap->hook(mmsize, heap->hook_ctx);
    return ret;
}

void *mm_alloc_aligned(mm_heap_ptr heap, size_t size, size_t alignment)
{
    size_t mmsize = atomic_fetch_add(&heap->used, size) + size;
    void *ret = mi_heap_calloc_aligned(heap->impl, 1, size, alignment);
    if (heap->hook != NULL)
        heap->hook(mmsize, heap->hook_ctx);
    return ret;
}

void *mm_realloc(mm_heap_ptr heap, void *ptr, size_t oldsize, size_t newsize)
{
    size_t mmsize = 0;
    if (newsize > oldsize)
    {
        mmsize = atomic_fetch_add(&heap->used, newsize - oldsize) + newsize - oldsize;
    }
    else
    {
        mmsize = atomic_fetch_sub(&heap->used, oldsize - newsize) + newsize - oldsize;
    }
    void *ret = mi_heap_realloc(heap->impl, ptr, newsize);
    if (heap->hook != NULL)
        heap->hook(mmsize, heap->hook_ctx);
    return ret;
}

void *mm_realloc_aligned(mm_heap_ptr heap, void *ptr, size_t oldsize, size_t newsize, size_t alignment)
{
    size_t mmsize = 0;
    if (newsize > oldsize)
    {
        mmsize = atomic_fetch_add(&heap->used, newsize - oldsize) + newsize - oldsize;
    }
    else
    {
        mmsize = atomic_fetch_sub(&heap->used, oldsize - newsize) + newsize - oldsize;
    }
    void *ret = mi_heap_realloc_aligned(heap->impl, ptr, newsize, alignment);
    if (heap->hook != NULL)
        heap->hook(mmsize, heap->hook_ctx);
    return ret;
}

void mm_free(mm_heap_ptr heap, void *ptr, size_t size)
{
    mi_free(ptr);
    size_t mmsize = atomic_fetch_sub(&heap->used, size) - size;
    if (heap->hook != NULL)
        heap->hook(mmsize, heap->hook_ctx);
}
