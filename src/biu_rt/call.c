// 函数调用协议（call）：BIU_FN 标准接口的调用方侧实现（biu_call）与类型检查占位。
// 协议约定见 docs/runtime/call.md；BIU_FN 类型定义见 runtime.h（三参，同时作为 finalizer 类型）。

#include "call.h"
#include <string.h>

// 错误哨兵：仅作非 NULL 标志（绝非 GC 对象，不会被追踪）。
// 现阶段 ctx->error 只表示「是否出错」，未来替换为真实异常对象。
static gc_head biu_call_error_sentinel = {0};

static void biu_call_error(call_ctx *ctx)
{
    ctx->error = (biu_ptr)&biu_call_error_sentinel;
}

// 装配失败统一出口（函数式宏，替代标签跳转）：复位帧挂载（遗弃的 final 交 GC 回收，
// 协议「不用时保持 NULL」，见 layout.md §2.1）→ 置错误标志 → 返回 NULL。
// 仅用于 biu_call 步骤 5-7 的装配失败点（此时挂载已发生，必须复位）；步骤 1-3 早退在挂载前，
// 保持内联形式。do-while(0) 惯用法：可作单语句用于 if 分支，调用点须带分号。
#define BIU_CALL_ASSEMBLY_FAIL(ctx)                       \
    do                                                    \
    {                                                     \
        (ctx)->callerFrame->value[BIU_FRAME_ARGS] = NULL; \
        biu_call_error(ctx);                              \
        return NULL;                                      \
    } while (0)

// 参数描述对象（biu_tuple）：value 长度 3 的倍数
//   value[n*3]   参数名（biu_bytes）
//   value[n*3+1] 参数类型描述（本阶段留空为 NULL）
//   value[n*3+2] biu_native → BIU_FN，产生参数默认值（可为 NULL）
static size_t biu_param_count(biu_tuple *paramDesc)
{
    return paramDesc->size / 3;
}

bool biu_obj_is_type(biu_ptr obj, biu_ptr type)
{
    (void)obj;
    (void)type;
    // 占位：等类型系统相关文档补全后另行实现
    return false;
}

bool biu_type_is_type(biu_ptr type, biu_ptr base)
{
    (void)type;
    (void)base;
    // 占位：等类型系统相关文档补全后另行实现
    return false;
}

biu_ptr biu_call(call_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs)
{
    // ---- 1. 校验（协议要求 ctx / callee / args 非 NULL；防御性检查） ----
    if (ctx == NULL || callee == NULL || args == NULL || ctx->state == NULL || ctx->callerFrame == NULL)
    {
        if (ctx != NULL)
            biu_call_error(ctx);
        return NULL;
    }
    if (args->type != GC_TYPE_TUPLE)
    {
        biu_call_error(ctx);
        return NULL;
    }
    if (ctx->callerFrame->size < BIU_FRAME_VAR_BASE) // value[2]（BIU_FRAME_ARGS）需要帧至少 3 槽
    {
        biu_call_error(ctx);
        return NULL;
    }
    biu_tuple *posArgs = (biu_tuple *)args;
    if (kwargs != NULL)
    {
        if (kwargs->type != GC_TYPE_TUPLE)
        {
            biu_call_error(ctx);
            return NULL;
        }
        if (((biu_tuple *)kwargs)->size % 2 != 0) // 命名参数须成对
        {
            biu_call_error(ctx);
            return NULL;
        }
    }
    biu_tuple *kw = (biu_tuple *)kwargs;

    // ---- 2. 函数对象 → 函数描述对象（callee->type） ----
    if (callee->type != GC_TYPE_OBJECT)
    {
        biu_call_error(ctx);
        return NULL;
    }
    biu_object *fnObj = (biu_object *)callee;
    biu_object *desc = (biu_object *)fnObj->type;
    if (desc == NULL || desc->head.type != GC_TYPE_OBJECT)
    {
        biu_call_error(ctx); // callee 不是函数对象（type 未指向函数描述对象）
        return NULL;
    }
    // 类型特化函数对象（同样是 biu_object，通过 type 字段区分）暂不支持；
    // builtinFunc 未设置（NULL）时跳过该校验。
    if (ctx->builtinFunc != NULL && desc->type != ctx->builtinFunc)
    {
        biu_call_error(ctx);
        return NULL;
    }

    // ---- 3. 取参数描述与函数指针 ----
    biu_tuple *paramDesc = (biu_tuple *)biu_field_get_ptr(desc->body[2]);
    size_t N = 0;
    if (paramDesc != NULL)
    {
        if (paramDesc->head.type != GC_TYPE_TUPLE || (paramDesc->size % 3) != 0)
        {
            biu_call_error(ctx);
            return NULL;
        }
        N = biu_param_count(paramDesc);
    }
    biu_ptr nativePtr = (biu_ptr)biu_field_get_ptr(desc->body[0]);
    if (nativePtr == NULL || nativePtr->type != GC_TYPE_NATIVE)
    {
        biu_call_error(ctx); // 函数指针缺失
        return NULL;
    }
    BIU_FN fn = (BIU_FN)((biu_native *)nativePtr)->value;
    if (fn == NULL)
    {
        biu_call_error(ctx);
        return NULL;
    }

    // ---- 4. 构造最终参数对象 final（N 槽） ----
    // 无命名参数且位置参数恰为 N 个 → 直接复用 args（免分配，全部槽位将在步骤 5
    // 填满，无需哨兵初始化）；否则新建临时 tuple 并以全 F 哨兵标记「未填」
    biu_tuple *final = NULL;
    if (kw == NULL && posArgs->size == N)
    {
        final = posArgs;
    }
    else
    {
        final = createGCTuple(ctx->state, false, N);
        // 哨兵 BIU_PTR_UNFILLED 区分「显式传 NULL」与「未填」（默认值阶段需要）：
        // 与真实 GC 指针不可能冲突（mm 堆 8 字节对齐）；GC 标记遍历 tuple 槽位时
        // 显式跳过该值（gc_mark_step 的 GC_TYPE_TUPLE 分支）。
        for (size_t j = 0; j < N; j++)
            final->value[j] = BIU_PTR_UNFILLED;
    }

    // 立即挂载：自装配开始 final 就经帧可达——默认值工厂可能触发 GC，
    // 不依赖「新对象入灰队列 + 旧黑延迟一周期回收」的临时保护；调用结束后复位。
    ctx->callerFrame->value[BIU_FRAME_ARGS] = (biu_ptr)final;

    // ---- 5. 位置填充（按序，不允许越界；可变参数→列表对象暂不支持） ----
    for (size_t i = 0; i < posArgs->size; i++)
    {
        if (i >= N)
            BIU_CALL_ASSEMBLY_FAIL(ctx); // 越界
        final->value[i] = posArgs->value[i]; // 写入即已填（值 ≠ 哨兵）
        if (paramDesc != NULL)
        {
            biu_ptr typeDesc = paramDesc->value[i * 3 + 1];
            if (typeDesc != NULL && !biu_obj_is_type(final->value[i], typeDesc))
                BIU_CALL_ASSEMBLY_FAIL(ctx); // 类型不匹配
        }
    }

    // ---- 6. 命名填充（成对 (参数名, 值)；不允许覆盖已填项；命名可变参数→字典对象暂不支持） ----
    if (kw != NULL)
    {
        for (size_t k = 0; k < kw->size; k += 2)
        {
            biu_bytes *nameBytes = (biu_bytes *)kw->value[k];
            if (nameBytes == NULL || nameBytes->head.type != GC_TYPE_BYTES)
                BIU_CALL_ASSEMBLY_FAIL(ctx);
            size_t j = (size_t)-1;
            for (size_t idx = 0; idx < N; idx++)
            {
                biu_ptr pnamePtr = paramDesc->value[idx * 3];
                biu_bytes *pname = (biu_bytes *)pnamePtr;
                if (pname != NULL && pname->head.type == GC_TYPE_BYTES &&
                    pname->size == nameBytes->size &&
                    memcmp(pname->value, nameBytes->value, nameBytes->size) == 0)
                {
                    j = idx;
                    break;
                }
            }
            if (j == (size_t)-1)
                BIU_CALL_ASSEMBLY_FAIL(ctx); // 未知名
            if (final->value[j] != BIU_PTR_UNFILLED)
                BIU_CALL_ASSEMBLY_FAIL(ctx); // 不允许覆盖已填充的项（已写入非哨兵值）
            final->value[j] = kw->value[k + 1]; // 写入即已填
            biu_ptr typeDesc = paramDesc->value[j * 3 + 1];
            if (typeDesc != NULL && !biu_obj_is_type(final->value[j], typeDesc))
                BIU_CALL_ASSEMBLY_FAIL(ctx);
        }
    }

    // ---- 7. 默认值（未填槽位由默认值工厂补齐；无工厂 → 缺少必需参数） ----
    for (size_t j = 0; j < N; j++)
    {
        if (final->value[j] != BIU_PTR_UNFILLED)
            continue; // 已填（含显式 NULL：NULL ≠ 哨兵）
        biu_ptr factoryPtr = paramDesc->value[j * 3 + 2];
        if (factoryPtr == NULL || factoryPtr->type != GC_TYPE_NATIVE)
            BIU_CALL_ASSEMBLY_FAIL(ctx); // 缺少必需参数
        BIU_FN factory = (BIU_FN)((biu_native *)factoryPtr)->value;
        if (factory == NULL)
            BIU_CALL_ASSEMBLY_FAIL(ctx);
        // 默认值工厂以 (ctx, NULL, emptyTuple) 调用：协议要求 args 非 NULL（空元组与终结器同一约定）。
        // 工厂返回 NULL 视为默认值即 NULL（写入即非哨兵，仍区分「未填」与「显式 NULL」）。
        final->value[j] = factory(ctx, NULL, (biu_ptr)ctx->state->emptyTuple); // 写入即已填
    }

    // ---- 8. 调用（args 自步骤 4 起已挂载）并复位 ----
    biu_ptr result = fn(ctx, callee, (biu_ptr)final);
    ctx->callerFrame->value[BIU_FRAME_ARGS] = NULL; // 不用时复位
    return result;
}
