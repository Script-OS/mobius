#pragma once

#include "gc/gc.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // 虚拟栈帧槽位约定（虚拟栈帧 = biu_tuple，编译期预先规划固定大小，运行时不做动态调整）：
    //   value[0] 下一个栈帧（调用期间有效；入口由被调用方经 ctx->callerFrame 挂链，出口复位 NULL）
    //   value[1] closure 对象
    //   value[2] 用于调用功能的 args 临时对象（不用时保持 NULL）
    //   value[3] 起 具体变量存储（var_desc 对象）
    // 详见 docs/grammar/layout.md。
#define BIU_FRAME_NEXT     0
#define BIU_FRAME_CLOSURE  1
#define BIU_FRAME_ARGS     2
#define BIU_FRAME_VAR_BASE 3

    // 创建虚拟栈帧（固定大小，size >= BIU_FRAME_VAR_BASE；小于则返回 NULL）
    biu_tuple *biu_frame_create(GCState *state, bool pin, size_t size);
    // 挂链：caller->value[0] = callee（调用期间由被调用方执行）
    void biu_frame_link(biu_tuple *caller, biu_tuple *callee);
    // 断链：caller->value[0] = NULL（函数结束后由被调用方执行）
    void biu_frame_unlink(biu_tuple *caller);
    // 创建 closure 对象（biu_tuple，value 每个元素均为 var_desc 对象）
    biu_tuple *biu_closure_create(GCState *state, bool pin, size_t size);
    // 创建 var_desc 对象（biu_tuple；具体定义细节暂时保留）
    biu_tuple *biu_var_create(GCState *state, bool pin, size_t size);

#ifdef __cplusplus
}
#endif
