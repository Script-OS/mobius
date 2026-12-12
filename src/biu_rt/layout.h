#ifndef BIU_RT_LAYOUT_H
#define BIU_RT_LAYOUT_H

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
    // 详见 docs/runtime/layout.md。
#define BIU_FRAME_NEXT     0
#define BIU_FRAME_CLOSURE  1
#define BIU_FRAME_ARGS     2
#define BIU_FRAME_VAR_BASE 3

    // 函数对象布局（docs/runtime/layout.md §5.1）：函数对象 = biu_object，
    //   type 指向函数描述对象；
    //   body[0] = self（实例方法 = 实例；类方法 / 普通函数 = NULL）；
    //   body[1] = Self 上下文来源（类方法 = 所属 class；其余 NULL，从 self 推导）；
    //   对象容量 BIU_FUNC_OBJ_SIZE。两槽由调用方 / 代码生成按本节约定写入
    //   （GC 自动标记），互相独立。
#define BIU_FUNC_OBJ_SELF_FIELD 0
#define BIU_FUNC_OBJ_SELF_TYPE_FIELD 1
#define BIU_FUNC_OBJ_SIZE 2

    // closure 对象布局（docs/runtime/layout.md §4）：作用域链的一节——biu_tuple，
    //   value[0]            上层（父）closure；NULL = 链根（模块作用域 / builtin 全局作用域）
    //   value[1..1+slots)   var_desc 对象，下标即编译期分配的 closure 变量槽
    // 「当前 frame 的 closure」由函数入口按需创建（ops.h §8 biu_frame_open_closure：
    // 编译期判定本函数有变量需要分配到 closure 时才建），其 value[0] 指向 callee 的
    // __closure（上层作用域）。名字只用于编译期解析，运行期只按槽号直取。
#define BIU_CLOSURE_PARENT_FIELD 0
#define BIU_CLOSURE_VAR_BASE     1

    // 创建虚拟栈帧（固定大小，size >= BIU_FRAME_VAR_BASE；小于则返回 NULL）
    biu_tuple *biu_frame_create(GCState *state, bool pin, size_t size);
    // 挂链：caller->value[0] = callee（调用期间由被调用方执行）
    void biu_frame_link(biu_tuple *caller, biu_tuple *callee);
    // 断链：caller->value[0] = NULL（函数结束后由被调用方执行）
    void biu_frame_unlink(biu_tuple *caller);
    // 创建 closure 对象（biu_tuple：[0] = 上层 closure（NULL = 链根）、[1..] = var_desc）。
    // slots = **变量槽个数**，实际分配 slots + BIU_CLOSURE_VAR_BASE 项，其余槽为零值。
    biu_tuple *biu_closure_create(GCState *state, bool pin, size_t slots);
    // 同上，但 value[0] 直接置为 parent（上层作用域的 closure；NULL = 链根）。
    biu_tuple *biu_closure_create_with_parent(GCState *state, bool pin, size_t slots, biu_ptr parent);

    // var_desc 对象布局（docs/runtime/layout.md §4）——**恒为 3 槽**的 biu_tuple，任何
    // 时候都包含「变量名 / 类型约束 / 值存储」三部分（三者的 NULL 语义一律不新增解释）：
    //   value[BIU_VAR_NAME_FIELD]   biu_bytes 变量名。仅诊断 / 内省用，**绝不用于运行期
    //                               查找**——槽号由编译期解析确定（exp.md §9.8）。
    //   value[BIU_VAR_TYPE_FIELD]   类型约束对象。**NULL 就是 builtin.None**（= 「只允许
    //                               None」的约束，交给 biu_obj_is_type 的既有语义，见
    //                               type_sys.h §16.1）；它**不承担「Any」的含义**。「无约
    //                               束 = Any」纯粹是编译期义务：源码省略 `:` 时由生成代码
    //                               显式产出 biu_builtin_var_at(ctx, BIU_BUILTIN_ANY) 填
    //                               入（grammar/var.md §5）；biu_scope_define 与 builtin
    //                               构造器各自显式填 Any，也不重解释 NULL。
    //   value[BIU_VAR_VALUE_FIELD]  值。**NULL 就是 builtin.None**（缺省未初始化即此值）；
    //                               可带 field tag（FIELD_TAG_CONST = const 绑定只读）。
#define BIU_VAR_NAME_FIELD  0
#define BIU_VAR_TYPE_FIELD  1
#define BIU_VAR_VALUE_FIELD 2
#define BIU_VAR_SIZE        3
    // 创建 var_desc 对象：恒分配 BIU_VAR_SIZE 项（槽位全零 = 无名 / None 约束 / None 值）。
    // 无 size 参数——「任何时候都是 3 部分」由签名保证，调用方无法造出 2 槽或 4 槽的版本。
    biu_tuple *biu_var_create(GCState *state, bool pin);

    // module 对象布局与编译产物入口（docs/runtime/layout.md §6）：
    //   运行时 module 对象 = biu_object：extendType = BIU_MODULE_EXTEND_TYPE（非 0，
    //     GC 标记与普通对象一致——全部对象统一遍历 type + body[0..size)，见 gc.md §3.4）；
    //     type = builtin.Module 类型对象；body[0] = biu_bytes（含包名在内的完整 module 名）；
    //     body[1] = closure 对象（模块实际变量环境）。
#define BIU_MODULE_NAME_FIELD  0
#define BIU_MODULE_VARS_FIELD  1
#define BIU_MODULE_EXTEND_TYPE 1

    // 编译产物入口符号（标准 BIU_FN，call.md §2）：
    //   BIU_MODULE_INIT_FN(name)  → 源标识符 biu_module_init_fn_##name，
    //     以 asm(BIU_MODULE_INIT_SYMBOL(name)) 将导出符号强制命名为 biu_module$init$name
    //   BIU_MODULE_MACRO_FN(name) → 源标识符 biu_module_macro_fn_##name，
    //     以 asm(BIU_MODULE_MACRO_SYMBOL(name)) 将导出符号强制命名为 biu_module$macro$name
    // name 须为 C 标识符形态段名（## 拼接需要，如 builtin / foo_bar；C 预处理不做字符串处理）。
    // codegen 侧符号名约定见 docs/runtime/layout.md §6.2：模块名逐段 mangle（ASCII 段原样
    // 保留点号、非 ASCII 段整体 base64（b64$ 前缀））；C 侧手写模块如需与点号/非 ASCII 符号
    // 一致，须自行书写 asm 字符串标签（如 asm("biu_module$init$foo.bar")）。
    // asm 标签须置于**前置声明**的完整声明符/参数表之后；
    // 定义不可携带（GCC 禁止 asm 规格出现在函数定义上），经前置声明完成符号绑定。
    // $ 仅出现在 asm 符号串中（与 biu_runtime$create_module 同机制，见 gc.md §6.4），
    // 不再依赖 GNU 标识符扩展；C++ 翻译单元须 extern "C"。
    // builtin 内置模块的两个入口（biu_module$init$builtin / biu_module$macro$builtin）
    // 已由运行时实现于 src/biu_rt/builtin.c（标准模块接口参考实现，见 docs/builtin.md §5）；
    // init 入口同时构造 builtin 内容对象（元类型实体 / Bool 与 Operator 枚举，见 docs/builtin.md §3）
    // 并填充模块变量环境（body[1] closure：16 个 var_desc，见 docs/runtime/layout.md §3/§4）。
#define BIU_MODULE_INIT_SYMBOL(name)  "biu_module$init$" #name
#define BIU_MODULE_INIT_FN(name)      biu_module_init_fn_##name
#define BIU_MODULE_MACRO_SYMBOL(name) "biu_module$macro$" #name
#define BIU_MODULE_MACRO_FN(name)     biu_module_macro_fn_##name

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_LAYOUT_H
