#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
#define FUNC_PREFIX extern "C"
#define THREAD_LOCAL thread_local
#define NULL_VALUE nullptr
#else
#define FUNC_PREFIX
#define THREAD_LOCAL _Thread_local
#define NULL_VALUE NULL
#endif

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct
    {
        struct
        {
            uint8_t mark : 2; // MarkType
            bool unpin : 1;
        } gcInfo;
        uint8_t type;
    } gc_head;

    typedef gc_head *biu_ptr;

    typedef struct
    {
        gc_head head;
        uintptr_t value;
    } biu_native;

    typedef struct
    {
        gc_head head;
        size_t size;
        uint8_t value[];
    } biu_bytes;

    typedef struct
    {
        gc_head head;
        size_t size;
        biu_ptr value[];
    } biu_tuple;

    typedef biu_ptr (*BIU_FN)(biu_ptr args, void *context);

    typedef uintptr_t biu_field;
#define BIU_FIELD_TAG_MASK ((uintptr_t)0b11)
#define BIU_FILED_PTR_MASK ~BIU_FIELD_TAG_MASK
#define biu_field_get_tag(value) ((uintptr_t)(value) & BIU_FIELD_TAG_MASK)
#define biu_field_get_ptr(value) ((uintptr_t)(value) & BIU_FILED_PTR_MASK)
#define biu_field_create(ptr, tag) (biu_field_get_ptr(ptr) | biu_field_get_tag(tag))
    typedef enum
    {
        FIELD_TAG_COMMON,
        FIELD_TAG_CONST,
        FIELD_TAG_REF,
    } biu_field_tag;

    typedef struct
    {
        gc_head head;
        biu_ptr getter;
        biu_ptr setter;
    } biu_ref;

    typedef struct
    {
        gc_head head;
        uint16_t extendType;
        uint32_t size;
        biu_ptr type;
        BIU_FN finalizer;
        biu_field body[];
    } biu_object;

    typedef struct
    {
        gc_head head;
        biu_bytes *vTable;
        biu_object *data;
    } biu_iface;

    biu_ptr biu_runtime_create_module(uint32_t size, void *context) asm("biu_runtime$create_module");

#ifdef __cplusplus
}
#endif
