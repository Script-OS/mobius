#ifndef BIU_RT_SET_H
#define BIU_RT_SET_H

// builtin.Set —— 泛型唯一元素容器（docs/runtime/set.md）。
//
// $impl = 保序 biu_hash_map；Elem 由 class spec_desc 特化。hash map 的 key 与 value
// 均为元素本身（Set 没有独立的 value）；Hashable 是运行期协议（Hash + Compare EQ）。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "call.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define BIU_SET_IMPL_SLOT 0
#define BIU_SET_INSERT_SLOT 1
#define BIU_SET_REMOVE_SLOT 2
#define BIU_SET_SIZE_METHOD_SLOT 3
#define BIU_SET_HAS_SLOT 4
#define BIU_SET_FIND_SLOT 5
#define BIU_SET_ITER_SLOT 6
#define BIU_SET_INSTANCE_MEMBER_COUNT 7

#define BIU_SET_CLASS_INSERT_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_SET_CLASS_REMOVE_SLOT (BIU_CLASS_MEMBERS_BASE + 1)
#define BIU_SET_CLASS_SIZE_SLOT (BIU_CLASS_MEMBERS_BASE + 2)
#define BIU_SET_CLASS_HAS_SLOT (BIU_CLASS_MEMBERS_BASE + 3)
#define BIU_SET_CLASS_FIND_SLOT (BIU_CLASS_MEMBERS_BASE + 4)
#define BIU_SET_CLASS_ITER_SLOT (BIU_CLASS_MEMBERS_BASE + 5)
#define BIU_SET_ITERATOR_CLASS_SLOT (BIU_CLASS_MEMBERS_BASE + 6)
#define BIU_SET_CLASS_CAPACITY (BIU_CLASS_MEMBERS_BASE + 7)

#define BIU_SET_ITER_SET_SLOT 0
#define BIU_SET_ITER_POS_SLOT 1
#define BIU_SET_ITER_NEXT_SLOT 2
#define BIU_SET_ITER_DONE_SLOT 3
#define BIU_SET_ITER_INSTANCE_MEMBER_COUNT 4
#define BIU_SET_ITER_CLASS_NEXT_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_SET_ITER_CLASS_DONE_SLOT (BIU_CLASS_MEMBERS_BASE + 1)
#define BIU_SET_ITER_CLASS_CAPACITY (BIU_CLASS_MEMBERS_BASE + 2)

    biu_ptr biu_set_class(runtime_ctx *ctx);
    bool biu_set_is(runtime_ctx *ctx, biu_ptr obj);
    biu_ptr biu_set_new(runtime_ctx *ctx, biu_ptr elemType);

    // 校验并返回 $impl（hash map）；失败置错并返回 NULL。
    biu_object *biu_set_impl_of(runtime_ctx *ctx, biu_ptr set);

    biu_ptr biu_set_insert(runtime_ctx *ctx, biu_ptr set, biu_ptr elem);
    biu_ptr biu_set_remove(runtime_ctx *ctx, biu_ptr set, biu_ptr elem);
    biu_ptr biu_set_size(runtime_ctx *ctx, biu_ptr set);
    biu_ptr biu_set_has(runtime_ctx *ctx, biu_ptr set, biu_ptr elem);
    biu_ptr biu_set_find(runtime_ctx *ctx, biu_ptr set, biu_ptr value);
    biu_ptr biu_set_iter(runtime_ctx *ctx, biu_ptr set);

    bool biu_set_iter_done(runtime_ctx *ctx, biu_ptr iterator);
    biu_ptr biu_set_iter_next(runtime_ctx *ctx, biu_ptr iterator);

    biu_object *biu_set_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                     biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                     biu_object *iteratorType, biu_object *typeVarType);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_SET_H
