#pragma once

#include "layout.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // 函数调用基础上下文（runtime.h 前置声明，此处完成定义；docs/runtime/call.md）：
    //   state        GC 上下文（biu_call 构造临时对象需要；「包括但不限于」允许追加字段）
    //   callerFrame  调用方虚拟栈帧（帧链接与 args 挂载使用；应保证非 NULL）
    //   builtinFunc  builtin.Func 等常用内建对象的 biu_ptr（暂独立存储；
    //                module 对象结构见 layout.md §6，builtin-module 接入留待后续）
    //   error        错误标志：非 NULL = 出错（现阶段为静态哨兵，未来替换为异常对象）
    struct call_ctx
    {
        GCState *state;
        biu_tuple *callerFrame;
        biu_ptr builtinFunc;
        biu_ptr error;
    };

    // 简化函数调用时的参数填充（docs/runtime/call.md）：
    //   1) 校验 ctx / callee / args 非 NULL（协议要求）；callee 须为函数对象（biu_object，
    //      type 指向函数描述对象；类型特化函数对象暂不支持）。
    //   2) 从函数描述对象取实际函数指针与参数描述；按序填充非命名参数（不允许越界，
    //      可变参数→列表对象暂不支持），再填充命名参数（不允许覆盖已填项，
    //      命名可变参数→字典对象暂不支持），未填项由默认值工厂补齐（缺失则报错）。
    //   3) 每个参数按参数描述做类型检查（biu_obj_is_type；类型描述留空时跳过）。
    //   4) 最终参数对象在装配开始（步骤 4）即挂载于 ctx->callerFrame->value[2]
    //      （BIU_FRAME_ARGS），装配与调用期间全程可被 GC 标记；调用结束
    //      （含装配失败）复位为 NULL。
    // 返回被调用函数的结果；出错时返回 NULL 并置 ctx->error（现阶段仅作非 NULL 标志）。
    // kwargs 为 biu_tuple（成对排列：(biu_bytes 参数名, 值)），NULL 表示无命名参数。
    biu_ptr biu_call(call_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);

    // 类型检查辅助（占位）：obj 是否为 type 的实现。暂留空恒 false，等类型系统相关文档补全后另行实现。
    bool biu_obj_is_type(biu_ptr obj, biu_ptr type);
    // 类型检查辅助（占位）：type 是否为 base 的扩展。暂留空恒 false，等类型系统相关文档补全后另行实现。
    bool biu_type_is_type(biu_ptr type, biu_ptr base);

#ifdef __cplusplus
}
#endif
