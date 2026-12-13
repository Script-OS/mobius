#ifndef BIU_RT_LIST_H
#define BIU_RT_LIST_H

// builtin.List —— 泛型可变顺序容器（docs/runtime/list.md）。
//
// $impl 是元素 biu_tuple（容量 = tuple.size），$size 是独立 Int；List{Elem}
// 通过 class spec_desc 特化。Index 返回 biu_ref，读取路径解 ref、赋值路径保持 ref。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "call.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define BIU_LIST_IMPL_SLOT 0
#define BIU_LIST_SIZE_SLOT 1
#define BIU_LIST_PUSH_SLOT 2
#define BIU_LIST_POP_SLOT 3
#define BIU_LIST_INSERT_SLOT 4
#define BIU_LIST_REMOVE_SLOT 5
#define BIU_LIST_SPLICE_SLOT 6
#define BIU_LIST_FIND_SLOT 7
#define BIU_LIST_SIZE_METHOD_SLOT 8
#define BIU_LIST_ITER_SLOT 9
#define BIU_LIST_INSTANCE_MEMBER_COUNT 10

#define BIU_LIST_CLASS_PUSH_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_LIST_CLASS_POP_SLOT (BIU_CLASS_MEMBERS_BASE + 1)
#define BIU_LIST_CLASS_INSERT_SLOT (BIU_CLASS_MEMBERS_BASE + 2)
#define BIU_LIST_CLASS_REMOVE_SLOT (BIU_CLASS_MEMBERS_BASE + 3)
#define BIU_LIST_CLASS_SPLICE_SLOT (BIU_CLASS_MEMBERS_BASE + 4)
#define BIU_LIST_CLASS_FIND_SLOT (BIU_CLASS_MEMBERS_BASE + 5)
#define BIU_LIST_CLASS_SIZE_SLOT (BIU_CLASS_MEMBERS_BASE + 6)
#define BIU_LIST_CLASS_ITER_SLOT (BIU_CLASS_MEMBERS_BASE + 7)
#define BIU_LIST_ITERATOR_CLASS_SLOT (BIU_CLASS_MEMBERS_BASE + 8)
#define BIU_LIST_CLASS_CAPACITY (BIU_CLASS_MEMBERS_BASE + 9)

#define BIU_LIST_ITER_LIST_SLOT 0
#define BIU_LIST_ITER_POS_SLOT 1
#define BIU_LIST_ITER_NEXT_SLOT 2
#define BIU_LIST_ITER_DONE_SLOT 3
#define BIU_LIST_ITER_INSTANCE_MEMBER_COUNT 4
#define BIU_LIST_ITER_CLASS_NEXT_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_LIST_ITER_CLASS_DONE_SLOT (BIU_CLASS_MEMBERS_BASE + 1)
#define BIU_LIST_ITER_CLASS_CAPACITY (BIU_CLASS_MEMBERS_BASE + 2)

#define BIU_LIST_INITIAL_CAPACITY 4

    biu_ptr biu_list_class(runtime_ctx *ctx);
    bool biu_list_is(runtime_ctx *ctx, biu_ptr obj);
    biu_ptr biu_list_new(runtime_ctx *ctx, biu_ptr elemType);

    // 校验并返回元素 tuple / size；失败置错并返回 NULL。
    const biu_tuple *biu_list_impl_of(runtime_ctx *ctx, biu_ptr list);
    bool biu_list_size_of(runtime_ctx *ctx, biu_ptr list, size_t *out);

    // 方法入口（均返回新对象 / NULL=None；失败置错）。
    biu_ptr biu_list_push(runtime_ctx *ctx, biu_ptr list, biu_ptr value);
    biu_ptr biu_list_pop(runtime_ctx *ctx, biu_ptr list);
    biu_ptr biu_list_insert(runtime_ctx *ctx, biu_ptr list, biu_ptr index, biu_ptr value);
    biu_ptr biu_list_remove(runtime_ctx *ctx, biu_ptr list, biu_ptr index);
    biu_ptr biu_list_splice(runtime_ctx *ctx, biu_ptr list, biu_ptr index, biu_ptr n, biu_ptr elements);
    biu_ptr biu_list_find(runtime_ctx *ctx, biu_ptr list, biu_ptr value);
    biu_ptr biu_list_size(runtime_ctx *ctx, biu_ptr list);
    biu_ptr biu_list_iter(runtime_ctx *ctx, biu_ptr list);
    biu_ptr biu_list_index(runtime_ctx *ctx, biu_ptr list, biu_ptr index);

    bool biu_list_iter_done(runtime_ctx *ctx, biu_ptr iterator);
    biu_ptr biu_list_iter_next(runtime_ctx *ctx, biu_ptr iterator);

    biu_object *biu_list_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                      biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                      biu_object *iteratorType, biu_object *typeVarType);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_LIST_H
