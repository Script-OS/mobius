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

biu_tuple *biu_closure_create(GCState *state, bool pin, size_t size)
{
    return createGCTuple(state, pin, size);
}

biu_tuple *biu_var_create(GCState *state, bool pin, size_t size)
{
    return createGCTuple(state, pin, size);
}
