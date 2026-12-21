#ifndef BIU_RT_RUNTIME_H
#define BIU_RT_RUNTIME_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
#define FUNC_PREFIX extern "C"
#define THREAD_LOCAL thread_local
#define NULL_VALUE nullptr
#else
#define FUNC_PREFIX
#define THREAD_LOCAL _Thread_local
#define NULL_VALUE NULL
#endif

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct
    {
        struct
        {
            uint8_t mark : 2; // MarkType
            bool unpin : 1;
        } gcInfo;
        uint8_t type;
    } gc_head;

    typedef gc_head *biu_ptr;

    // 「未填」哨兵指针（全 F）：biu_call 装配期写入 final tuple 槽位标记「未填」
    // （docs/runtime/call.md §4.1 步骤 4）。与真实 GC 指针不可能冲突——mm 堆分配
    // 按 8 字节对齐，0xFF..FF 不可能是合法堆指针；GC 标记遍历 tuple 槽位时须显式
    // 跳过该值（gc_mark_step 的 GC_TYPE_TUPLE 分支，见 docs/runtime/gc.md §3.4）。
#define BIU_PTR_UNFILLED ((biu_ptr)UINTPTR_MAX)

    // tuple 槽位保留 tag=2 标记 hash_map 墓碑（与 body 槽位的 FIELD_TAG_* 是两套独立约定，
    // 见 docs/runtime/hash_map.md）：tag=2 在 tuple 槽位当前零使用（既有取值 tag 0 裸指针 /
    // tag 1 FIELD_TAG_CONST 带标记指针 / tag 3 全 F 哨兵），按该 tag 排除对既有代码零行为
    // 影响；墓碑槽位不是指针，GC 标记遍历 tuple 槽位时须在掩码前按该 tag 排除
    // （gc_mark_step 的 GC_TYPE_TUPLE 分支步骤②，见 docs/runtime/gc.md §3.4）。
#define BIU_TUPLE_TAG_TOMBSTONE 2u

    typedef struct
    {
        gc_head head;
        uintptr_t value;
    } biu_native;

    typedef struct
    {
        gc_head head;
        size_t size;
        uint8_t value[];
    } biu_bytes;

    typedef struct
    {
        gc_head head;
        size_t size;
        biu_ptr value[];
    } biu_tuple;

    // 函数运行时基础上下文（前置声明）：完整定义见 call.h（函数调用协议，docs/runtime/call.md）
    typedef struct runtime_ctx runtime_ctx;

    // 标准函数接口（函数调用协议，docs/runtime/call.md）：
    //   ctx    函数运行时基础上下文，用于传递各类需全局传递的信息（调用时非 NULL）
    //   callee 实际被调用的对象（调用时非 NULL）
    //   args   按顺序填充的全部实际调用参数（biu_tuple，调用时非 NULL）
    // 该类型同时作为 biu_object.finalizer 的类型：GC 回收对象时以
    // (context, obj, emptyTuple) 调用（ctx 为 GCCollect / GCLoop 传入的 context
    // 参数透传——调用方应传入非 NULL 的运行时上下文；callee 为被终结的对象本身，
    // args 为 GCState 持有的固定空 biu_tuple）。
    typedef biu_ptr (*BIU_FN)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);

    // 可执行文件启动（docs/compile.md §7）：初始化无编译环境的 runtime / builtin，
    // 调用入口 module init；正常返回 0，入口初始化或未捕获异常返回非 0。实现见 startup.c。
    int biu_runtime_run_module(BIU_FN entry, const char *module_name);

    // 带程序启动参数的运行期启动（biu run 使用）：参数不含程序名，只保存到 runtime_ctx
    // 供后续语言能力使用；argc 必须非负，argc > 0 时 argv 必须非 NULL。实现见 startup.c。
    int biu_runtime_run_module_with_args(BIU_FN entry, const char *module_name,
                                         int argc, const char *const *argv);

    typedef uintptr_t biu_field;
#define BIU_FIELD_TAG_MASK ((uintptr_t)0b11)
#define BIU_FILED_PTR_MASK ~BIU_FIELD_TAG_MASK
#define biu_field_get_tag(value) ((uintptr_t)(value) & BIU_FIELD_TAG_MASK)
#define biu_field_get_ptr(value) ((uintptr_t)(value) & BIU_FILED_PTR_MASK)
#define biu_field_create(ptr, tag) (biu_field_get_ptr(ptr) | biu_field_get_tag(tag))
    typedef enum
    {
        FIELD_TAG_COMMON,
        FIELD_TAG_CONST,
        FIELD_TAG_REF, // 2：ref 语义引用（body 槽位；数值同 BIU_TUPLE_TAG_TOMBSTONE，两套独立约定，见上）
    } biu_field_tag;

    typedef struct
    {
        gc_head head;
        biu_ptr getter;
        biu_ptr setter;
    } biu_ref;

    typedef struct
    {
        gc_head head;
        uint16_t extendType;
        uint32_t size;
        biu_ptr type;
        BIU_FN finalizer; // 终结器（三参 BIU_FN，见 call.md）；回收前调用，可为 NULL
        biu_field body[];
    } biu_object;

    typedef struct
    {
        gc_head head;
        biu_bytes *vTable; // 类型替代的字段映射表（docs/type_sys.md §9）：biu_bytes 数据，
                           // 结构 {uintptr_t fromType, toType; uint32_t refcount; uint32_t field_index[]}；
                           // 头部两个类型为「身份值」（相等性比较用，非 GC 引用，GC 不遍历本字段）；
                           // refcount 槽（头部后固定偏移）编码：bit 31 = cache-managed 标志
                           // （仅 biu_vtable_get 缓存条目置位），低 31 位 = 引用计数（引用本
                           // vTable 的活 biu_iface 数，经 biu_vtable_retain/release 维护，
                           // 见 type_sys.md §9.4）
        biu_object *data;  // 实际实例对象（被替代的原类型实例）
        biu_object *interfaceType; // 语言层接口约束视图所属的接口类型对象；手工/旧视图可为 NULL。
                                   // 非 NULL 时 GC 会遍历它，`biu_set`/`biu_set_fast` 用它查询接口成员
                                   // 的 let/const 标记（接口约束上下文）。vTable 头部 toType 仍是
                                   // 原始身份值，不作为 GC 引用。
    } biu_iface;

    biu_ptr biu_runtime_create_module(uint32_t size, void *context) asm("biu_runtime$create_module");

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_RUNTIME_H
