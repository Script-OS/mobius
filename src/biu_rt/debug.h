#ifndef BIU_RT_DEBUG_H
#define BIU_RT_DEBUG_H

// 调试检查只读 ABI（docs/runtime/debug.md，阶段 2）。
//
// 与正常执行路径的分工：
//   * 调试构建的代码生成为每个带帧函数追加一个隐藏的 debug 槽，并在
//     `biu_frame_enter` 之后调用 `biu_debug_frame_enter` 把 callee 写入该槽；
//     读取定义点 closure 时再由运行期从 callee 实时解析。
//   * 运行期启动/结束通过 `biu_debug_set_current_ctx` 登记当前 runtime_ctx；LLDB
//     插件通过本头文件声明的只读读取口查看当前帧、父帧、closure 链和 var_desc。
//
// 本头文件中的读取函数（除显式登记用的 set/enter 外）都是纯查询：不修改帧、closure、
// var_desc 或 ctx->exception，不分配 GC 对象。返回的字符串由运行期静态缓冲持有，
// 调用方应在下一次读取同类字符串前立刻消费。

#include "call.h"

#ifdef __cplusplus
extern "C"
{
#endif

    // 当前 runtime_ctx 登记（运行期启动与测试使用）。NULL 表示没有活动上下文。
    // 调用不分配、不置错。
    void biu_debug_set_current_ctx(runtime_ctx *ctx);

    // 调试帧槽登记：在 `biu_frame_enter` 之后调用，把 callee（函数/类/模块等 GC 对象）
    // 写入 frame 的 debugSlot（帧变量区槽偏移，不含 BIU_FRAME_VAR_BASE），并把该帧
    // 压入调试帧栈，供从任意选中帧向外回溯。保存 callee 而非 closure 快照：module init
    // 的模块 closure 会在后续模块变量/import 追加时被替换，读取时必须重新取当前 closure。
    // 读取路径不分配 GC 对象、不置错；非法 frame/slot 或无有效 callee 时槽保持 NULL。
    void biu_debug_frame_enter(runtime_ctx *ctx, biu_ptr frame, biu_ptr callee, size_t debugSlot);

    // 帧出口登记：由 `biu_frame_leave` 在切换 ctx->callerFrame 前调用，弹出当前调试帧。
    // 非调试构建没有登记帧（栈为空/不匹配）→ 无操作。
    void biu_debug_frame_leave(runtime_ctx *ctx);

    // 当前帧（ctx->callerFrame）与父帧链。父帧从调试帧栈查找（运行期帧链只有
    // 调用方→被调用方方向，不能从当前帧直接反向）。没有活动上下文/非法帧 → NULL。
    biu_ptr biu_debug_current_frame(void);
    biu_ptr biu_debug_parent_frame(biu_ptr frame);

    // 帧自己的 closure（frame[BIU_FRAME_CLOSURE]，NULL = 本函数没有自己 closure）与
    // 定义点 closure（debug 槽保存的 callee 经 biu_callee_closure 实时解析；module init
    // 的模块 closure 可随模块变量追加更新）。非法帧/槽/callee → NULL。
    biu_ptr biu_debug_frame_closure(biu_ptr frame);
    biu_ptr biu_debug_frame_definition_closure(biu_ptr frame, size_t debugSlot);

    // closure 父链 / 变量槽数与槽内 var_desc。非法 closure/下标 → NULL；父链根为 NULL。
    biu_ptr biu_debug_closure_parent(biu_ptr closure);
    size_t biu_debug_closure_var_count(biu_ptr closure);
    biu_ptr biu_debug_closure_var_desc(biu_ptr closure, size_t index);

    // 帧变量槽（帧变量区槽偏移，不含 BIU_FRAME_VAR_BASE）内的 var_desc。
    // 槽未填充 / 不是 var_desc → NULL，不置错。
    biu_ptr biu_debug_frame_var_desc(biu_ptr frame, size_t slot);

    // var_desc 的只读格式化结果：
    //   name  —— 变量名（biu_bytes 内容）
    //   type  —— 类型约束对象名（NULL = "None"，可解析的 class/enum/interface/
    //            type_var/func_desc/type_spec 输出名字，其余安全 fallback）
    //   value —— 值（None / builtin.Int 十进制 / builtin.Str 引号转义文本；其余类型
    //            输出 `<类型名 @ 地址>` fallback）
    // 返回静态缓冲中的 NUL 结尾字符串；非法 var_desc 返回空串或安全占位文本。
    const char *biu_debug_var_name(biu_ptr var_desc);
    const char *biu_debug_var_type(biu_ptr var_desc);
    const char *biu_debug_var_value(biu_ptr var_desc);

    // var_desc 的第 3 槽（值）归一化后的原始指针；None → NULL，非法 var_desc → NULL。
    // 纯查询，不分配 GC、不置错。
    biu_ptr biu_debug_var_value_ptr(biu_ptr var_desc);

    // class 实例数据成员只读查看（docs/runtime/debug.md）：
    //   只接受用户 class 实例（普通 object、extendType == 0、type 可解析到 class，
    //   class 名不以 "builtin." 开头）；内建 class 实例、class 对象、module、None、
    //   函数对象、接口/元组等返回 0/空。
    //   数据成员为 class 合并成员索引表中的字段：字段有类型约束，或为约束为 None 的
    //   空槽；实例方法、隐式空 __init__ 不在其中。
    //   supported → 1/0；count → 数据成员数（unsupported 返回 0）；
    //   name/type/value → 第 index 个数据成员的文本，非法/unsupported 返回空或安全占位；
    //   value_ptr → 第 index 个数据成员归一化后的原始值指针（None → NULL，非法/
    //   unsupported/越界 → NULL）。
    // 所有接口不分配 GC、不改变 ctx->exception；文本缓冲与 var_* 同类独立。
    int biu_debug_member_supported(biu_ptr value);
    size_t biu_debug_member_count(biu_ptr value);
    const char *biu_debug_member_name(biu_ptr value, size_t index);
    const char *biu_debug_member_type(biu_ptr value, size_t index);
    const char *biu_debug_member_value(biu_ptr value, size_t index);
    biu_ptr biu_debug_member_value_ptr(biu_ptr value, size_t index);

    // 通用值子值只读读取（docs/runtime/debug.md）：
    //   user class 数据成员仍经 member_* 路径；另支持内建 List/Dict/Set/Str、
    //   List/Dict/Set/Str 迭代器、函数对象、closure、class 对象和 type_spec。
    //   has_children 是低成本的“是否有子值”判断；child_count 返回实际子值数；
    //   child_* 第 index 项对真实值返回名称/类型/值/归一化值指针，对合成展示子值
    //   （字符串字符、类型显示等）child_value_ptr 返回 NULL。
    //   顺序由各值种类固定：List/Set 按索引或插入序，Dict entry 为
    //   `[i].key` / `[i].value`，Str 字符为 `[i]`，迭代器为 `container`/`position`，
    //   函数为 `closure`/`self`，closure 为捕获 binding + `<parent>`，class 为
    //   `mixin[i]`，type_spec 为 `raw` + `typeArg[layer][i]`。
    //   非法/越界/unsupported 返回空名、`?` 类型或 `<invalid child>`，不置错。
    //   所有接口不分配 GC、不改变 ctx->exception；文本缓冲与 member_* 同类独立。
    int biu_debug_value_has_children(biu_ptr value);
    size_t biu_debug_value_child_count(biu_ptr value);
    const char *biu_debug_value_child_name(biu_ptr value, size_t index);
    const char *biu_debug_value_child_type(biu_ptr value, size_t index);
    const char *biu_debug_value_child_value(biu_ptr value, size_t index);
    biu_ptr biu_debug_value_child_value_ptr(biu_ptr value, size_t index);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_DEBUG_H
