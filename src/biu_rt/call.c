// 函数调用协议（call）：BIU_FN 标准接口的调用方侧实现（biu_call）。
// 协议约定见 docs/runtime/call.md；BIU_FN 类型定义见 runtime.h（三参，同时作为 finalizer 类型）。
// 类型检查（biu_obj_is_type / biu_type_is_type）已迁至 type_sys.c（docs/type_sys.md §16.1）。

#include "call.h"
#include "hash_map.h"
#include "ops.h" // biu_ref_resolve（默认解 ref，ops.h §10 / docs/grammar/ref.md §6）
#include "exception.h"
#include <string.h>

// 运行时上下文初始化（docs/runtime/call.md §3）：清零全部字段并设置 state；
// state 非 NULL 时立即分配全局 vTable 缓存（pin=true 的 biu_hash_map，key =
// fromType+toType 指针拼接的 biu_bytes，值 = vTable，见 docs/type_sys.md §9.4）
// 与模块实例缓存 moduleCache（pin=true 的 biu_hash_map，结构与契约见 call.md §3.1）。
// 缓存是优化而非必需：分配失败（OOM）→ 相应字段保持 NULL，消费方降级
//（biu_vtable_get 降级为不缓存直接创建；biu_module_cache_put/get 返回失败/未命中，
// 调用方行为不变）。
void biu_runtime_ctx_init(runtime_ctx *ctx, GCState *state)
{
    if (ctx == NULL)
        return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->state = state;
    if (state != NULL)
    {
        // 异常/trace/通用模板的 GC 根（pin tuple；异常挂起期间不依赖栈上局部）。
        ctx->exceptionRoot = (biu_ptr)createGCTuple(state, /*pin=*/true, 3);
        ctx->vtableCache = (biu_object *)biu_hash_map_create(
            ctx, /*pin=*/true, 0, biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
        ctx->moduleCache = (biu_object *)biu_hash_map_create(
            ctx, /*pin=*/true, 0, biu_hash_map_hash_bytes, biu_hash_map_eq_bytes);
    }
}

static void biu_call_error(runtime_ctx *ctx)
{
    biu_exception_set_legacy(ctx);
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

// 参数描述对象（biu_tuple）：value 长度 BIU_PARAM_STRIDE 的倍数
//   value[n*BIU_PARAM_STRIDE+BIU_PARAM_NAME_OFF]    参数名（biu_bytes）
//   value[n*BIU_PARAM_STRIDE+BIU_PARAM_TYPE_OFF]    类型约束（NULL = builtin.None 严格，
//                                                   仅 NULL 实参通过；无约束用 Any）
//   value[n*BIU_PARAM_STRIDE+BIU_PARAM_DEFAULT_OFF] biu_native → BIU_FN，产生参数默认值（可为 NULL）
static size_t biu_param_count(biu_tuple *paramDesc)
{
    return paramDesc->size / BIU_PARAM_STRIDE;
}

// 参数约束统一处理：按当前特化环境 / Self 上下文消解约束，再检查并在接口约束
// 位置附加视图、非接口位置移除视图。paramDesc 缺失视为无约束（仅移除视图）。
static bool biu_apply_param_constraint(runtime_ctx *ctx, biu_object *env, biu_object *rawDesc,
                                       biu_object *classEnv, biu_object *classRawDesc,
                                       biu_tuple *paramDesc, biu_ptr selfSource, size_t index,
                                       biu_ptr *argValue)
{
    if (paramDesc == NULL)
    {
        *argValue = biu_value_unwrap(*argValue);
        return true;
    }
    biu_ptr typeDesc = biu_slot_ptr(paramDesc->value[index * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF]);
    typeDesc = biu_resolve_param_constraint_envs(ctx, env, rawDesc, classEnv, classRawDesc,
                                                 typeDesc, selfSource);
    if (typeDesc == NULL && ctx->exception != NULL)
        return false;
    return biu_apply_type_constraint(ctx, argValue, typeDesc);
}

// 调用协议的实现体（**不解 ref**）。公开入口 biu_call / biu_call_keep_ref 见文件末尾——
// 两者只在「返回值是否解 ref」上不同（ops.h §10「默认解 ref」纪律）。
static biu_ptr biu_call_impl(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs)
{
    // ---- 1. 校验（协议要求 ctx / callee / args 非 NULL；防御性检查） ----
    if (ctx == NULL || callee == NULL || args == NULL || ctx->state == NULL || ctx->callerFrame == NULL)
    {
        if (ctx != NULL)
            biu_call_error(ctx);
        return NULL;
    }
    callee = biu_value_unwrap(callee);
    if (callee == NULL)
    {
        biu_call_error(ctx); // 接口视图的底层数据缺失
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
    // 类型种类经 extendType 识别（与 builtin 锚点无关，见 docs/type_sys.md §16.1）：
    //   BIU_FUNC_EXTEND_TYPE      普通函数描述对象；spec_desc 非空 = 泛型未特化 → 报错
    //   BIU_TYPE_SPEC_EXTEND_TYPE 类型特化的函数描述对象 → 取原始函数描述对象（rawDesc）
    //                             + 携带特化实参（env，约束惰性消解用）
    //   其余 → callee 不是标准函数对象
    biu_object *rawDesc = NULL; // 参数描述 / 函数指针的读取源（普通描述对象 = 自身）
    biu_object *env = NULL;     // 类型特化的函数描述对象；非特化调用为 NULL
    if (desc->extendType == BIU_FUNC_EXTEND_TYPE)
    {
        if (desc->size > BIU_FUNC_SPEC_DESC_FIELD &&
            biu_slot_ptr(desc->body[BIU_FUNC_SPEC_DESC_FIELD]) != NULL)
        {
            biu_call_error(ctx); // 泛型函数描述对象未特化，须先经 biu_type_spec
            return NULL;
        }
        rawDesc = desc;
    }
    else if (desc->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        if (desc->size <= BIU_TYPE_SPEC_RAW_FIELD)
        {
            biu_call_error(ctx); // 类型特化的函数描述对象缺原始描述槽
            return NULL;
        }
        biu_ptr rawPtr = biu_slot_ptr(desc->body[BIU_TYPE_SPEC_RAW_FIELD]);
        if (rawPtr == NULL || ((biu_object *)rawPtr)->head.type != GC_TYPE_OBJECT ||
            ((biu_object *)rawPtr)->extendType != BIU_FUNC_EXTEND_TYPE)
        {
            biu_call_error(ctx); // 类型特化的函数描述对象的原始类型不是函数描述对象
            return NULL;
        }
        biu_object *raw = (biu_object *)rawPtr;
        // 原始函数描述对象须为泛型（spec_desc 非空）：特化调用的参数约束经 env 消解
        if (raw->size > BIU_FUNC_SPEC_DESC_FIELD &&
            biu_slot_ptr(raw->body[BIU_FUNC_SPEC_DESC_FIELD]) != NULL)
        {
            rawDesc = raw;
            env = desc;
        }
        else
        {
            biu_call_error(ctx); // 原始函数描述对象无特化参数 → 非法特化
            return NULL;
        }
    }
    else
    {
        biu_call_error(ctx); // callee 不是标准函数对象
        return NULL;
    }

    // ---- 3. 取参数描述与函数指针（读取源 = rawDesc，见步骤 2 分派） ----
    biu_tuple *paramDesc = (biu_tuple *)object_get_field(rawDesc, BIU_FUNC_ARG_DESC_FIELD);
    size_t N = 0;
    if (paramDesc != NULL)
    {
        if (paramDesc->head.type != GC_TYPE_TUPLE || (paramDesc->size % BIU_PARAM_STRIDE) != 0)
        {
            biu_call_error(ctx);
            return NULL;
        }
        N = biu_param_count(paramDesc);
    }
    biu_ptr nativePtr = (biu_ptr)object_get_field(rawDesc, BIU_FUNC_PTR_FIELD);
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

    // ---- 3.1 当前类型（Self）：函数对象 Self 上下文槽优先，否则 self 槽 ----
    // 参数约束中的 Self（不带名字的 type_var，type_sys.md §8.2）按当前类型解析；
    // 类方法 body[1] = 所属 class（self 仍 NULL）、实例方法从 body[0] 的实例推导。
    // 两槽均空 → selfSource = NULL（约束原样，既有失败路径）。
    biu_ptr selfSource = biu_func_obj_self_source((biu_ptr)fnObj);
    // 所属类的特化环境（保留 type_spec，不降成 raw class）：实例 → 其 type；类方法 →
    // self_type 槽。raw class（未特化）只提供类名表但不提供实参，由解析器按需报错。
    biu_object *classEnv = NULL;
    biu_object *classRaw = NULL;
    biu_object *classType = biu_class_env_of(selfSource);
    if (classType != NULL && classType->extendType == BIU_TYPE_SPEC_EXTEND_TYPE)
    {
        classEnv = classType;
        classRaw = biu_class_of((biu_ptr)classType);
    }
    else if (classType != NULL && classType->extendType == BIU_CLASS_EXTEND_TYPE)
    {
        classRaw = classType;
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
        if (!biu_apply_param_constraint(ctx, env, rawDesc, classEnv, classRaw, paramDesc,
                                        selfSource, i, &final->value[i]))
            BIU_CALL_ASSEMBLY_FAIL(ctx); // 约束消解 / 类型检查失败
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
                biu_ptr pnamePtr = paramDesc->value[idx * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF];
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
            if (!biu_apply_param_constraint(ctx, env, rawDesc, classEnv, classRaw, paramDesc,
                                            selfSource, j, &final->value[j]))
                BIU_CALL_ASSEMBLY_FAIL(ctx); // 约束消解 / 类型检查失败
        }
    }

    // ---- 7. 默认值（未填槽位由默认值工厂补齐；无工厂 → 缺少必需参数） ----
    for (size_t j = 0; j < N; j++)
    {
        if (final->value[j] != BIU_PTR_UNFILLED)
            continue; // 已填（含显式 NULL：NULL ≠ 哨兵）
        biu_ptr factoryPtr = paramDesc->value[j * BIU_PARAM_STRIDE + BIU_PARAM_DEFAULT_OFF];
        if (factoryPtr == NULL || factoryPtr->type != GC_TYPE_NATIVE)
            BIU_CALL_ASSEMBLY_FAIL(ctx); // 缺少必需参数
        BIU_FN factory = (BIU_FN)((biu_native *)factoryPtr)->value;
        if (factory == NULL)
            BIU_CALL_ASSEMBLY_FAIL(ctx);
        // 默认值工厂以 (ctx, **callee**, emptyTuple) 调用：args 传空元组（协议要求 args 非 NULL，
        // 与终结器同一约定）；callee 传**被调函数对象本身**，使工厂能经 biu_callee_closure
        // 拿到定义处 closure —— `def f(b = <外层局部>)` 的默认值因此也能捕获外层变量
        // （docs/grammar/def.md §4：默认值 thunk 与函数体同为嵌套函数边界）。
        // 工厂返回 NULL 视为默认值即 NULL（写入即非哨兵，仍区分「未填」与「显式 NULL」）。
        final->value[j] = factory(ctx, callee, (biu_ptr)ctx->state->emptyTuple); // 写入即已填
        if (ctx->exception != NULL)
            BIU_CALL_ASSEMBLY_FAIL(ctx); // 默认值表达式失败：不再调用目标
        if (!biu_apply_param_constraint(ctx, env, rawDesc, classEnv, classRaw, paramDesc,
                                        selfSource, j, &final->value[j]))
            BIU_CALL_ASSEMBLY_FAIL(ctx); // 默认值不满足参数约束
    }

    // ---- 8. 调用（args 自步骤 4 起已挂载） ----
    biu_ptr result = fn(ctx, callee, (biu_ptr)final);

    // ---- 9. 返回值约束校验（docs/runtime/call.md §4 第 9 步） ----
    // 与步骤 5/6 的**参数**约束完全同源：先按特化实参（env）与当前类型（selfSource）消解
    // 约束中的占位符，再用同一个谓词 biu_obj_is_type 判定。返回约束因此对普通调用
    // （env == NULL，约束原样）与泛型特化调用（env 非空，`-> T` 解析为实参类型）
    // 走同一条路径 —— 没有任何特例：显式值、裸 return 的 None、函数体自然结束的 None
    // 一视同仁（None 能否通过完全由 biu_obj_is_type 的既有规则决定）。
    //
    // 只置不清：函数体内已置错（fn 失败）时不校验，避免掩盖上游错误。校验与消解
    // 期间可能分配 → 先把 result 挂到既有 GC 根槽（步骤 4 起该槽承载 final，用完复位）。
    if (ctx->exception == NULL)
    {
        ctx->callerFrame->value[BIU_FRAME_ARGS] = result;
        biu_ptr retDesc = (rawDesc->size > BIU_FUNC_RET_FIELD)
                              ? biu_slot_ptr(rawDesc->body[BIU_FUNC_RET_FIELD])
                              : NULL;
        retDesc = biu_resolve_param_constraint_envs(ctx, env, rawDesc, classEnv, classRaw,
                                                    retDesc, selfSource);
        if (retDesc == NULL && ctx->exception != NULL)
            result = NULL; // 约束消解失败（与参数路径同款判定）
        else if (!biu_apply_type_constraint(ctx, &result, retDesc))
        {
            if (ctx->exception == NULL)
                biu_call_error(ctx); // 返回值不满足声明的返回类型约束
            result = NULL;
        }
    }

    ctx->callerFrame->value[BIU_FRAME_ARGS] = NULL; // 不用时复位
    return result;
}

// 常规调用入口：返回值若是 ref → **默认解 ref**（ops.h §10 / ref.md §6）。
// ctx->exception 已置（调用失败）时原样返回，不掩盖下游错误。
biu_ptr biu_call(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs)
{
    biu_ptr result = biu_call_impl(ctx, callee, args, kwargs);
    if (ctx == NULL || ctx->exception != NULL)
        return result;
    return biu_ref_resolve(ctx, result);
}

// 「保持 ref」调用入口：返回裸结果（refExp 单参数形式用，ref.md §2）。
biu_ptr biu_call_keep_ref(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs)
{
    return biu_call_impl(ctx, callee, args, kwargs);
}
