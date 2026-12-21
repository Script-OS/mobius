#ifndef BIU_RT_EXCEPTION_H
#define BIU_RT_EXCEPTION_H

// 运行期异常状态（docs/runtime/exception.md）：
//   ctx->exception      当前异常对象（任意非 None 对象；NULL = 无）
//   ctx->exceptionTrace 最近 raise 的 trace 四元组 (file, line, col, frameDepth)
//   ctx->entryDepth     import 嵌套深度；仅 0 的 init 入口报告未捕获异常
// ctx->exception 的既有「非 NULL = 失败」哨兵语义保持不变；两者在边界互相规范化。

#include "call.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // 在 builtin.Exception class 创建后初始化通用 Exception 模板（builtin.c 调用）。
    void biu_exception_init_runtime(runtime_ctx *ctx, biu_ptr exceptionClass);

    // 旧错误路径统一入口：若尚无异常，设置上下文级通用 Exception（bootstrap 兜底）。
    void biu_exception_set_legacy(runtime_ctx *ctx);

    // 创建 builtin.Exception class（builtin.c 调用）。
    biu_object *biu_exception_create_class(GCState *state, biu_object *classType,
                                           biu_object *funcType, biu_object *strType,
                                           biu_object *anyType);

    // 抛出一个非 None 对象；file 可为 NULL（空 trace）。obj == NULL 为 no-op。
    void biu_exception_raise(runtime_ctx *ctx, biu_ptr obj, const char *file, int64_t line,
                             int64_t column);

    // 是否有待处理异常（含仅 ctx->exception 的 legacy 错误）。
    bool biu_exception_pending(runtime_ctx *ctx);

    // 当前异常对象；legacy error 会被物化为通用 builtin.Exception。
    biu_ptr biu_exception_current(runtime_ctx *ctx);

    // 取走当前异常并清空 exception / trace / error。
    biu_ptr biu_exception_take(runtime_ctx *ctx);

    // finally 专用：保存当前异常及 trace，并清空活动异常状态。无异常返回 NULL；
    // 返回的句柄是 GC 对象，调用方在清空后、任何分配前必须将其挂到 GC 根（生成代码
    // 立即写入帧槽）。bootstrap 标记先物化为可保存的异常对象。
    biu_ptr biu_exception_suspend(runtime_ctx *ctx);

    // finally 收尾：若已有新异常则保留新异常并丢弃 saved；否则恢复 saved 的异常与
    // trace（saved 为 NULL 时为 no-op）。saved 为 suspend 返回的句柄。
    void biu_exception_resume(runtime_ctx *ctx, biu_ptr saved);

    // 清空异常状态。
    void biu_exception_clear(runtime_ctx *ctx);

    // 重新置位 error，供调用方继续传播。
    void biu_exception_rethrow(runtime_ctx *ctx);

    // 程序入口边界：entryDepth == 0 且 pending → stderr 报告、清空；否则保留。
    void biu_exception_entry_boundary(runtime_ctx *ctx);

    // 当前 trace（只读，可能为 NULL）。
    biu_ptr biu_exception_trace(runtime_ctx *ctx);

    // 取异常对象对应的 trace 成员；没有时写 ctx->exceptionTrace。
    void biu_exception_attach_trace(runtime_ctx *ctx, biu_ptr obj, biu_ptr trace);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_EXCEPTION_H
