#ifndef BIU_RT_FLT_H
#define BIU_RT_FLT_H

// builtin.Float —— 64 位 IEEE 754 binary64 浮点类型（docs/runtime/float.md）。
//
// 文件名为 flt.h / flt.c（不是 float.h）：runtime 的 include 路径包含 src/biu_rt，
// 使用 float.h 会遮蔽 C 标准头。$impl 是恰好 sizeof(double) 字节的 biu_bytes，
// 按宿主字节序保存 binary64；不承诺跨架构序列化。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "call.h" // runtime_ctx / GCState / biu_object / biu_bytes / biu_ptr

#ifdef __cplusplus
extern "C"
{
#endif

    // $impl 在 builtin.Float 实例 body 中的槽位（成员索引表恰 1 项，序 0）。
#define BIU_FLOAT_IMPL_SLOT 0
#define BIU_FLOAT_INSTANCE_MEMBER_COUNT 1

    // builtin.Float class（经 ctx->builtins 的 closure 按名解析 "Float"）。
    biu_ptr biu_float_class(runtime_ctx *ctx);

    // obj 是否为 builtin.Float 实例（普通对象、extendType == 0）。纯查询，不置错。
    bool biu_float_is(runtime_ctx *ctx, biu_ptr obj);

    // 校验并返回 obj 的 $impl；缺失 / 非 bytes / 长度不是 sizeof(double) → 置错并返回 NULL。
    const biu_bytes *biu_float_impl_of(runtime_ctx *ctx, biu_ptr obj);

    // 由 double 构造 Float；NaN / Inf 合法。失败（OOM / 未注册）→ 置错并返回 NULL。
    biu_ptr biu_float_from_double(runtime_ctx *ctx, double value);

    // 读取 Float 的 double；失败 → 置错并返回 false。
    bool biu_float_to_double(runtime_ctx *ctx, biu_ptr obj, double *out);

    // 算术（均为新 Float；输入不变）。
    biu_ptr biu_float_neg(runtime_ctx *ctx, biu_ptr value);
    biu_ptr biu_float_add(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
    biu_ptr biu_float_sub(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
    biu_ptr biu_float_mul(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
    biu_ptr biu_float_div(runtime_ctx *ctx, biu_ptr left, biu_ptr right);

    // Compare：-1 / 0 / 1 的新 Int；任一 NaN → 置错并返回 NULL。
    biu_ptr biu_float_compare(runtime_ctx *ctx, biu_ptr left, biu_ptr right);

    // 显式转换：
    //   Float→Int：向零截断；NaN / ±Inf / 畸形载荷 → 置错。
    //   Int→Float：round-to-nearest、ties-to-even；超出 double 范围 → 置错。
    biu_ptr biu_float_to_int(runtime_ctx *ctx, biu_ptr value);
    biu_ptr biu_float_from_int(runtime_ctx *ctx, biu_ptr value);

    // builtin.Float class 构造（builtin init 调用）：class / 成员索引 / 零值 prefill /
    // __op_table（Neg/Add/Sub/Mul/Div/Compare/Convert）。
    biu_object *biu_float_create_class(GCState *state, biu_object *classType, biu_object *funcType,
                                       biu_object *intClass, biu_object *anyType,
                                       biu_object *typeVarType);

    // 在已装配的 builtin.Int.__op_table 上写入 Convert 条目（目标 floatClass）。
    // 必须在 biu_int_install_ops 之后调用；失败保持 Int 表原样。
    void biu_int_install_convert(GCState *state, biu_object *intClass, biu_object *floatClass,
                                 biu_object *funcMetatype, biu_object *typeVarMetatype);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_FLT_H
