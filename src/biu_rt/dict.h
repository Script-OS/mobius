#ifndef BIU_RT_DICT_H
#define BIU_RT_DICT_H

// builtin.Dict —— 泛型键值容器（docs/runtime/dict.md）。
//
// $impl = 保序 biu_hash_map；Key / Value 由 class spec_desc 特化。Index 返回 biu_ref，
// getter 缺 key 返回 None，setter upsert。Key 的 Hashable 是运行期协议（Hash 运算符）。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "call.h"
#include "hash_map.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define BIU_DICT_IMPL_SLOT 0
#define BIU_DICT_INSERT_SLOT 1
#define BIU_DICT_REMOVE_SLOT 2
#define BIU_DICT_SIZE_METHOD_SLOT 3
#define BIU_DICT_HAS_SLOT 4
#define BIU_DICT_FIND_SLOT 5
#define BIU_DICT_ITER_SLOT 6
#define BIU_DICT_INSTANCE_MEMBER_COUNT 7

#define BIU_DICT_CLASS_INSERT_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_DICT_CLASS_REMOVE_SLOT (BIU_CLASS_MEMBERS_BASE + 1)
#define BIU_DICT_CLASS_SIZE_SLOT (BIU_CLASS_MEMBERS_BASE + 2)
#define BIU_DICT_CLASS_HAS_SLOT (BIU_CLASS_MEMBERS_BASE + 3)
#define BIU_DICT_CLASS_FIND_SLOT (BIU_CLASS_MEMBERS_BASE + 4)
#define BIU_DICT_CLASS_ITER_SLOT (BIU_CLASS_MEMBERS_BASE + 5)
#define BIU_DICT_ITERATOR_CLASS_SLOT (BIU_CLASS_MEMBERS_BASE + 6)
#define BIU_DICT_CLASS_CAPACITY (BIU_CLASS_MEMBERS_BASE + 7)

#define BIU_DICT_ITER_DICT_SLOT 0
#define BIU_DICT_ITER_POS_SLOT 1
#define BIU_DICT_ITER_NEXT_SLOT 2
#define BIU_DICT_ITER_DONE_SLOT 3
#define BIU_DICT_ITER_INSTANCE_MEMBER_COUNT 4
#define BIU_DICT_ITER_CLASS_NEXT_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_DICT_ITER_CLASS_DONE_SLOT (BIU_CLASS_MEMBERS_BASE + 1)
#define BIU_DICT_ITER_CLASS_CAPACITY (BIU_CLASS_MEMBERS_BASE + 2)

    biu_ptr biu_dict_class(runtime_ctx *ctx);
    bool biu_dict_is(runtime_ctx *ctx, biu_ptr obj);
    biu_ptr biu_dict_new(runtime_ctx *ctx, biu_ptr keyType, biu_ptr valueType);

    // 校验并返回 $impl（hash map）；失败置错并返回 NULL。
    biu_object *biu_dict_impl_of(runtime_ctx *ctx, biu_ptr dict);

    biu_ptr biu_dict_insert(runtime_ctx *ctx, biu_ptr dict, biu_ptr key, biu_ptr value);
    // Index setter / 字面量使用的 upsert（重复 key 覆盖，保持首次位置）。
    biu_ptr biu_dict_put(runtime_ctx *ctx, biu_ptr dict, biu_ptr key, biu_ptr value);
    biu_ptr biu_dict_remove(runtime_ctx *ctx, biu_ptr dict, biu_ptr key);
    biu_ptr biu_dict_size(runtime_ctx *ctx, biu_ptr dict);
    biu_ptr biu_dict_has(runtime_ctx *ctx, biu_ptr dict, biu_ptr key);
    biu_ptr biu_dict_find(runtime_ctx *ctx, biu_ptr dict, biu_ptr value);
    biu_ptr biu_dict_iter(runtime_ctx *ctx, biu_ptr dict);
    biu_ptr biu_dict_index(runtime_ctx *ctx, biu_ptr dict, biu_ptr key);

    bool biu_dict_iter_done(runtime_ctx *ctx, biu_ptr iterator);
    biu_ptr biu_dict_iter_next(runtime_ctx *ctx, biu_ptr iterator);

    biu_object *biu_dict_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                      biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                      biu_object *iteratorType, biu_object *typeVarType);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_DICT_H
