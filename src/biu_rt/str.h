#ifndef BIU_RT_STRING_H
#define BIU_RT_STRING_H

// builtin.Str —— UTF-8 字符串 class、只读 Unicode 迭代器、方法 / 运算符原语
// （docs/runtime/string.md）。
//
// 实例布局（body[3] 成员索引表，槽序固定）：
//   0 $impl  biu_bytes（规范 UTF-8；空串 size == 0）
//   1 dup    实例方法函数对象
//   2 length 实例方法函数对象
//   3 size   实例方法函数对象
//   4 iter   实例方法函数对象
//
// class 布局：body[5] 预填充、body[6] __op_table（Add/Compare/Hash）、
// body[7] 类成员索引、body[8..13] 六个公开类成员（char/order/dup/length/size/iter）、
// body[14] 隐藏的内部迭代器 class（builtin.Str.Iterator，不导出）。
//
// 内部迭代器实例：body[0]=str（原 Str）、body[1]=pos（Int 字节偏移）、
// body[2]=next、body[3]=done；class 成员索引 next→Any / done→Bool。

#include "call.h"

#include <stdint.h>
#include <stddef.h>

#define BIU_STR_IMPL_SLOT 0
#define BIU_STR_DUP_SLOT 1
#define BIU_STR_LENGTH_SLOT 2
#define BIU_STR_SIZE_SLOT 3
#define BIU_STR_ITER_SLOT 4
#define BIU_STR_INSTANCE_MEMBER_COUNT 5

#define BIU_STR_CLASS_CHAR_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_STR_CLASS_ORDER_SLOT (BIU_CLASS_MEMBERS_BASE + 1)
#define BIU_STR_CLASS_DUP_SLOT (BIU_CLASS_MEMBERS_BASE + 2)
#define BIU_STR_CLASS_LENGTH_SLOT (BIU_CLASS_MEMBERS_BASE + 3)
#define BIU_STR_CLASS_SIZE_SLOT (BIU_CLASS_MEMBERS_BASE + 4)
#define BIU_STR_CLASS_ITER_SLOT (BIU_CLASS_MEMBERS_BASE + 5)
#define BIU_STR_CLASS_MEMBER_COUNT 6
#define BIU_STR_ITERATOR_CLASS_SLOT (BIU_CLASS_MEMBERS_BASE + 6)

#define BIU_STR_ITER_STR_SLOT 0
#define BIU_STR_ITER_POS_SLOT 1
#define BIU_STR_ITER_NEXT_SLOT 2
#define BIU_STR_ITER_DONE_SLOT 3
#define BIU_STR_ITER_INSTANCE_MEMBER_COUNT 4

#define BIU_STR_ITER_CLASS_NEXT_SLOT (BIU_CLASS_MEMBERS_BASE + 0)
#define BIU_STR_ITER_CLASS_DONE_SLOT (BIU_CLASS_MEMBERS_BASE + 1)

#ifdef __cplusplus
extern "C"
{
#endif

    // 构造 builtin.Str class 及内部迭代器 class（builtin init 时调用）。
    // 返回 Str class 对象；失败返回 NULL（builtin init 容忍部分构造）。
    biu_object *biu_str_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                     biu_object *intClass, biu_object *anyType, biu_object *boolType,
                                     biu_object *iteratorType, biu_object *typeVarType);

    // builtin.Str / 内部迭代器的识别与载荷视图。
    biu_ptr biu_str_class(runtime_ctx *ctx);
    bool biu_str_is(runtime_ctx *ctx, biu_ptr obj);
    const biu_bytes *biu_str_impl_of(runtime_ctx *ctx, biu_ptr obj);

    // UTF-8 字节串 → 新 Str（复制；允许内嵌 NUL）；非法 UTF-8 → 置错 + NULL。
    // 返回对象未 pin（调用方须在下次分配前挂接）。
    biu_ptr biu_str_from_utf8(runtime_ctx *ctx, const char *data, size_t len);

    // 方法与运算符底层原语（ctx / 输入非法 → 置错 + NULL）。
    biu_ptr biu_str_char(runtime_ctx *ctx, biu_ptr code);
    biu_ptr biu_str_order(runtime_ctx *ctx, biu_ptr character);
    biu_ptr biu_str_dup(runtime_ctx *ctx, biu_ptr self, biu_ptr count);
    biu_ptr biu_str_length(runtime_ctx *ctx, biu_ptr self);
    biu_ptr biu_str_size(runtime_ctx *ctx, biu_ptr self);
    biu_ptr biu_str_add(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
    biu_ptr biu_str_compare(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
    bool biu_str_hash32(runtime_ctx *ctx, biu_ptr self, uint32_t *out);

    // 只读迭代器：iter 创建独立迭代器；done 判断结束；next 取一个码点的 Str。
    biu_ptr biu_str_iter(runtime_ctx *ctx, biu_ptr self);
    bool biu_str_iter_done(runtime_ctx *ctx, biu_ptr it);
    biu_ptr biu_str_iter_next(runtime_ctx *ctx, biu_ptr it);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_STRING_H
