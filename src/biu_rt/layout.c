// 类型布局层（layout）：虚拟栈帧 / closure 对象 / var_desc 对象的布局与辅助函数。
// 全部对象经 GC 分配接口（createGCTuple）创建，不直接触碰 mm 层；
// 布局约定见 docs/runtime/layout.md。

#include "layout.h"

biu_tuple *biu_frame_create(GCState *state, bool pin, size_t size)
{
    if (size < BIU_FRAME_VAR_BASE)
        return NULL;
    return createGCTuple(state, pin, size);
}

void biu_frame_link(biu_tuple *caller, biu_tuple *callee)
{
    caller->value[BIU_FRAME_NEXT] = (biu_ptr)callee;
}

void biu_frame_unlink(biu_tuple *caller)
{
    caller->value[BIU_FRAME_NEXT] = NULL;
}

biu_tuple *biu_closure_create(GCState *state, bool pin, size_t slots)
{
    return biu_closure_create_with_parent(state, pin, slots, NULL);
}

biu_tuple *biu_closure_create_with_parent(GCState *state, bool pin, size_t slots, biu_ptr parent)
{
    if (slots > SIZE_MAX - BIU_CLOSURE_VAR_BASE)
        return NULL; // 容量溢出
    biu_tuple *closure = createGCTuple(state, pin, slots + BIU_CLOSURE_VAR_BASE);
    if (closure == NULL)
        return NULL;
    closure->value[BIU_CLOSURE_PARENT_FIELD] = parent; // 作用域链：指向上层 closure
    return closure;
}

biu_tuple *biu_var_create(GCState *state, bool pin)
{
    // 恒 3 槽（名 / 类型约束 / 值），见 layout.h 的 var_desc 布局约定；
    // createGCTuple 已把槽位清零 → 初始为「无名 / None 约束 / None 值」。
    return createGCTuple(state, pin, BIU_VAR_SIZE);
}
