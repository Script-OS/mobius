#ifndef BIU_RT_CALL_H
#define BIU_RT_CALL_H

// 类型系统布局与类型检查辅助自 type_sys.h 引入（type_sys.h 内部包含 layout.h）。
// 函数描述对象 / 参数描述对象布局见 docs/type_sys.md §2/§4。
#include "type_sys.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // 函数运行时基础上下文（runtime.h 前置声明，此处完成定义；docs/runtime/call.md）：
    //   state        GC 上下文（biu_call 构造临时对象需要；「包括但不限于」允许追加字段）
    //   callerFrame  调用方虚拟栈帧（帧链接与 args 挂载使用；应保证非 NULL）
    //   builtins     builtin 锚点：biu_ptr 指向 builtin module 对象（默认 NULL = 未注册 →
    //                类型检查保守降级）；由 builtin 模块的 init 入口填充
    //                （biu_module$init$builtin 写 ctx->builtins = mod，见 docs/builtin.md
    //                §4/§5.1）；类型检查经其 closure 变量环境按名解析锚点
    //   exception    当前异常/错误对象（NULL = 无；docs/runtime/exception.md）
    //   vtableCache  全局 vTable 缓存：biu_hash_map（pin=true 保活，见 type_sys.md §9.4）；
    //                biu_runtime_ctx_init 初始化时立即分配（NULL = 未初始化 / 初始化时 state 为
    //                NULL / 分配失败 OOM → biu_vtable_get 降级为不缓存直接创建）；
    //                key = fromType+toType 指针拼接的 biu_bytes，值 = 对应 vTable
    //   moduleCache  模块实例缓存：已 import 的 module 实例（biu_hash_map，pin=true 保活，
    //                结构/契约见 call.md §3.1）：按模块名段分层的树（每层 key = 完整名的一段、
    //                路径拼接 = 完整模块名）；每条目值 = 长度 2 的 biu_tuple——
    //                value[0] = 该路径 module 实例（纯路径容器未导入 → NULL）、
    //                value[1] = 子模块 hash 表（叶子 = 空表，全部条目形状统一）；
    //                key = biu_bytes 段名，hash/eq = biu_hash_map_hash_bytes/eq_bytes；
    //                biu_runtime_ctx_init 初始化时立即分配（NULL = 未初始化 / 初始化时
    //                state 为 NULL / 分配失败 OOM → biu_module_cache_put/get 降级）；
    //                读写 helpers 见 module_cache.h（消费方 = 未来 import/模块加载机制）
    struct runtime_ctx
    {
        GCState *state;
        biu_tuple *callerFrame;
        biu_ptr builtins;
        // builtin.Operator 枚举的**符号表元组**（biu_tuple，22 项按固定枚举顺序）。
        // builtin 模块 init 入口构造枚举后填充（与 builtins 同一模式：init 填充、
        // 未注册时为 NULL）；ops 的 biu_op_symbol_at 据此按编译期常量索引直取符号量，
        // 不做任何名字遍历。不是新的 GC 根——元组经 builtins → module → closure →
        // Operator → body[1] 可达（docs/runtime/call.md §3）。
        biu_ptr operatorSymbols;
        biu_ptr exception;      // 当前异常对象（NULL = 无；docs/runtime/exception.md）
        biu_ptr exceptionTrace; // 最近 raise 的 trace（file / line / col / frameDepth）
        biu_ptr exceptionRoot;  // 内部 GC 根（pin tuple：exception / trace / 通用模板）
        uint32_t entryDepth;    // import 嵌套深度；0 = 程序入口边界
        biu_object *vtableCache;
        biu_object *moduleCache;
        // 程序启动参数（biu run ... -- ...；不含程序名）。本变更只把参数保存在运行期
        // 上下文中，不新增语言级读取 API；argv 指向调用方内存，生命周期至少覆盖入口
        // init 返回。biu_runtime_ctx_init 将两者清零。
        size_t programArgc;
        const char *const *programArgv;
    };

    // 运行时上下文初始化（docs/runtime/call.md §3）：清零全部字段、设置 state；
    // state 非 NULL 时立即分配 vtableCache（pin=true 的 biu_hash_map，hash/eq 固定为
    // biu_hash_map_hash_bytes / biu_hash_map_eq_bytes）。分配失败 → vtableCache 保持 NULL，
    // 缓存为优化而非必需（biu_vtable_get 遇 NULL 降级为不缓存直接创建）。
    void biu_runtime_ctx_init(runtime_ctx *ctx, GCState *state);

    // 简化函数调用时的参数填充（docs/runtime/call.md）：
    //   1) 校验 ctx / callee / args 非 NULL（协议要求）；callee 须为函数对象（biu_object，
    //      type 指向函数描述对象）。函数描述对象按 extendType 分派：
    //      普通函数描述对象（BIU_FUNC_EXTEND_TYPE）→ 直接取用；
    //      类型特化的函数描述对象（BIU_TYPE_SPEC_EXTEND_TYPE）→ 取原始函数描述对象
    //      并携带特化实参（env），参数约束逐参数惰性消解后做类型检查；
    //      泛型函数描述对象（spec_desc 非空、未特化）→ 报错，须先经 biu_type_spec；
    //      其余 extendType → 报错「callee 不是标准函数对象」。
    //   2) 从（原始）函数描述对象取实际函数指针与参数描述；按序填充非命名参数（不允许
    //      越界，可变参数→列表对象暂不支持），再填充命名参数（不允许覆盖已填项，
    //      命名可变参数→字典对象暂不支持），未填项由默认值工厂补齐（缺失则报错）。
    //   3) 每个参数按参数描述做类型检查（biu_obj_is_type，见 docs/type_sys.md §16.1；
    //      约束槽 NULL = builtin.None（严格，仅 NULL 实参通过）；无约束显式用 Any）。
    //   4) 最终参数对象在装配开始（步骤 4）即挂载于 ctx->callerFrame->value[2]
    //      （BIU_FRAME_ARGS），装配与调用期间全程可被 GC 标记；调用结束
    //      （含装配失败）复位为 NULL。
    // 返回被调用函数的结果；出错时返回 NULL 并置 ctx->exception（现阶段仅作非 NULL 标志）。
    // kwargs 为 biu_tuple（成对排列：(biu_bytes 参数名, 值)），NULL 表示无命名参数。
    biu_ptr biu_call(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);

    // 类型检查辅助（docs/type_sys.md §16.1）：实现与声明位于 type_sys.h / type_sys.c。
    //   biu_obj_is_type(ctx, obj, type)：obj（实例或类型对象）是否为 type 的实现。
    //   biu_type_is_type(ctx, type, base)：type 是否为 base 的扩展。
    // 两函数均接收 ctx：builtin 锚点经 ctx->builtins（biu_ptr = builtin module 对象，
    // NULL = 未注册 → 保守降级，仅恒等 + NULL 规则）传递，锚点按名解析见
    // docs/builtin.md §4；NULL = builtin.None（底类型）；无约束不用 NULL 表达，
    // 显式写 builtin.Any。

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_CALL_H
