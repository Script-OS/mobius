#pragma once

// 类型系统布局常量与辅助函数声明（docs/type_sys.md）。
// 类型系统模型：函数描述对象 / 参数描述对象 / class / type_spec / type_var /
// enum / symbol / interface / type_exp 均为「类型」（biu_object 且 extendType != 0）；
// 函数对象不属于类型系统（见 docs/runtime/layout.md §5.1）。

#include "layout.h"

// 槽位取值：全 F 无意义值（BIU_PTR_UNFILLED）→ NULL；否则掩码低 2 位（biu_field tag）。
// 必须先判全 F 再掩码：0xFF..FF & ~0b11 = 0xFF..FFFC 既非 NULL 也非哨兵（gc.md §3.4 同一顺序）。
// 实参可为 biu_field（biu_object.body[] 槽位）或 biu_ptr（tuple.value[] 槽位），统一转 biu_field。
#define biu_slot_ptr(raw)                                                       \
    (((biu_field)(raw) == (biu_field)BIU_PTR_UNFILLED)                          \
         ? NULL                                                                  \
         : (biu_ptr)biu_field_get_ptr((biu_field)(raw)))

#ifdef __cplusplus
extern "C"
{
#endif

    // 函数描述对象（docs/type_sys.md §2）：biu_object，extendType = BIU_FUNC_EXTEND_TYPE，
    // type → builtin.Func；body[0]=biu_bytes 完整类型名、body[1]=定义时 closure、
    // body[2]=类型特化参数描述（biu_tuple 格式同参数描述对象，无特化参数为 NULL）、
    // body[3]=函数指针（biu_native）、body[4]=返回值类型、body[5]=参数描述对象。
#define BIU_FUNC_NAME_FIELD      0
#define BIU_FUNC_CLOSURE_FIELD   1
#define BIU_FUNC_SPEC_DESC_FIELD 2
#define BIU_FUNC_PTR_FIELD       3
#define BIU_FUNC_RET_FIELD       4
#define BIU_FUNC_ARG_DESC_FIELD  5
#define BIU_FUNC_EXTEND_TYPE     1

    // 参数描述对象（docs/type_sys.md §4）：biu_tuple，value 长度 3 的倍数；
    // value[n*BIU_PARAM_STRIDE+BIU_PARAM_NAME_OFF]=biu_bytes 参数名、
    // [+BIU_PARAM_TYPE_OFF]=类型约束（NULL = builtin.None，严格约束仅 NULL 实参通过；
    //   无约束显式写 builtin.Any）、
    // [+BIU_PARAM_DEFAULT_OFF]=默认值工厂 biu_native/BIU_FN（可为 NULL）。
    // 函数描述对象 body[BIU_FUNC_SPEC_DESC_FIELD] 与 class body[BIU_CLASS_SPEC_DESC_FIELD] 同格式。
#define BIU_PARAM_NAME_OFF    0
#define BIU_PARAM_TYPE_OFF    1
#define BIU_PARAM_DEFAULT_OFF 2
#define BIU_PARAM_STRIDE      3

    // 成员索引表（docs/type_sys.md §5.3）：biu_tuple，value 长度 2 的倍数；
    // value[n*BIU_MEMBER_INDEX_STRIDE+BIU_MEMBER_INDEX_NAME_OFF]=biu_bytes 成员名、
    // [+BIU_MEMBER_INDEX_TYPE_OFF]=成员类型约束（部分可为全 F 无意义值）。
#define BIU_MEMBER_INDEX_NAME_OFF 0
#define BIU_MEMBER_INDEX_TYPE_OFF 1
#define BIU_MEMBER_INDEX_STRIDE   2

    // Class（docs/type_sys.md §5.2）：biu_object，extendType = BIU_CLASS_EXTEND_TYPE，
    // type → builtin.Class（builtin.Class 自身也是 class）；body[0]=biu_bytes 完整类型名、
    // body[1]=定义时 closure、body[2]=特化参数描述、body[3]=成员索引表、
    // body[4]=基类列表（biu_tuple，元素为 class 或类型特化的 class）、
    // body[5]=特殊函数对象：成员预填充函数、body[6]=类成员索引表、
    // body[7+]=代码定义的类成员（内部类型亦为类成员）。
#define BIU_CLASS_NAME_FIELD              0
#define BIU_CLASS_CLOSURE_FIELD           1
#define BIU_CLASS_SPEC_DESC_FIELD         2
#define BIU_CLASS_MEMBER_INDEX_FIELD      3
#define BIU_CLASS_MIXINS_FIELD            4
#define BIU_CLASS_AST_FIELD               5
#define BIU_CLASS_CLASS_MEMBER_INDEX_FIELD 6
#define BIU_CLASS_MEMBERS_BASE            7
#define BIU_CLASS_EXTEND_TYPE             2

    // 类型特化对象 type_spec（docs/type_sys.md §7.2）：biu_object，
    // extendType = BIU_TYPE_SPEC_EXTEND_TYPE，type → builtin.TypeSpec；
    // body[0]=biu_tuple of biu_tuple（分层特化实参，最外层 → 最内层）、
    // body[1]=原始类型（class 或函数描述对象）。
#define BIU_TYPE_SPEC_ARGS_FIELD  0
#define BIU_TYPE_SPEC_RAW_FIELD   1
#define BIU_TYPE_SPEC_EXTEND_TYPE 3

    // 类型占位符 type_var（docs/type_sys.md §8）：biu_object，
    // extendType = BIU_TYPE_VAR_EXTEND_TYPE，type → builtin.TypeVar；
    // body[0]=biu_bytes 参数名。
#define BIU_TYPE_VAR_NAME_FIELD  0
#define BIU_TYPE_VAR_EXTEND_TYPE 4

    // 枚举 enum（docs/type_sys.md §10）：biu_object，
    // extendType = BIU_ENUM_EXTEND_TYPE，type → builtin.Enum；
    // body[0]=biu_bytes 完整类型名、body[1]=biu_tuple 按序存符号量对象。
#define BIU_ENUM_NAME_FIELD    0
#define BIU_ENUM_SYMBOLS_FIELD 1
#define BIU_ENUM_EXTEND_TYPE   5

    // 符号量 symbol（docs/type_sys.md §11）：biu_object，
    // extendType = BIU_SYMBOL_EXTEND_TYPE，type → builtin.Symbol；
    // body[0]=biu_bytes 完整类型名、body[1]=所属枚举对象（可 NULL=独立符号量）。
#define BIU_SYMBOL_NAME_FIELD  0
#define BIU_SYMBOL_ENUM_FIELD  1
#define BIU_SYMBOL_EXTEND_TYPE 6

    // 接口 interface（docs/type_sys.md §12）：biu_object，
    // extendType = BIU_INTERFACE_EXTEND_TYPE，type → builtin.Interface；
    // body[0]=biu_bytes 完整类型名、body[1]=接口描述表
    //（biu_tuple，2 倍数：value[n*2]=biu_bytes 成员名、value[n*2+1]=biu_field：
    // tag=可读写性、ptr=类型约束）。
#define BIU_INTERFACE_NAME_FIELD  0
#define BIU_INTERFACE_DESC_FIELD  1
#define BIU_INTERFACE_EXTEND_TYPE 7

    // 类型表达式 type_exp（docs/type_sys.md §13）：biu_object，
    // extendType = BIU_TYPE_EXP_EXTEND_TYPE，type → builtin.TypeExp；
    // body[0]=kind（枚举值，与注册的 unionSym / interSym 符号比对）、
    // body[1+]=组成类型。
#define BIU_TYPE_EXP_KIND_FIELD   0
#define BIU_TYPE_EXP_MEMBERS_BASE 1
#define BIU_TYPE_EXP_EXTEND_TYPE  8

    // 实参是否「类型」：NULL（= builtin.None，底类型，仍视为类型）或 biu_object
    // 且 extendType != 0。（docs/type_sys.md §7.3 实参约束 / §14 特殊类型）
    static inline bool biu_is_type_object(biu_ptr p)
    {
        if (p == NULL)
            return true;
        if (((biu_object *)p)->head.type != GC_TYPE_OBJECT)
            return false;
        return ((biu_object *)p)->extendType != 0;
    }

    // builtin 类型对象锚点（docs/type_sys.md §16.1）：类型检查分派中除 Any / TypeSpec /
    // TypeExp / Interface 外的种类识别已改经 biu_object.extendType（各 BIU_*_EXTEND_TYPE
    // 互异）完成，不再依赖锚点；余下锚点（unionSym / interSym 为 type_exp 的 kind 标记
    // 符号量，any / typeSpec / typeExpType / interfaceType 为种类锚点）随 call_ctx.builtins
    // 传递（类型判定函数带 ctx 参数）。call_ctx.builtins 为零值（未注册）时对应锚点缺失
    // → 类型检查对相应分支保守降级。builtin-module 接入后锚点改经 module 对象访问。
    typedef struct
    {
        biu_ptr any;           // builtin.Any（顶类型）
        biu_ptr typeSpec;      // builtin.TypeSpec
        biu_ptr typeExpType;   // builtin.TypeExp
        biu_ptr interfaceType; // builtin.Interface
        biu_ptr unionSym;      // type_exp union 标记（符号量对象）
        biu_ptr interSym;      // type_exp intersection 标记（符号量对象）
    } biu_type_sys_builtins;

    // 类实例化（docs/type_sys.md §5.6）：签名同 biu_call（call.md §4）；
    // callee = 类或类型特化的类；args / kwargs 透传给 __init__。
    biu_ptr biu_new(call_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);

    // 类型特化（docs/type_sys.md §7.3）：标准 BIU_FN；callee = 类 / 函数描述对象 /
    // 类型特化的类（缺最后一层）/ 类型特化的函数描述对象（缺最后一层）；
    // args = biu_tuple（每实参须为类型且为对应约束的扩展）；返回新建 type_spec。
    biu_ptr biu_type_spec(call_ctx *ctx, biu_ptr callee, biu_ptr args);

    // 占位符消去（docs/type_sys.md §8.2）：env 与 target 均为类型特化对象，层数须一致；
    // 同层按位置替换占位符（env 对应实参仍为占位符 → 报错）；最内层校验占位符名字；
    // 复合实参（type_spec / type_exp / interface）递归消去。返回新建消去结果；
    // 无法完全消去 → 返回 NULL 并置 ctx->error。
    // 注：三参签名（含 ctx）与计划初稿的「biu_fill_type_var(env, target)」不同——
    // 消去过程需要分配新对象（GCState）与错误上报（见 docs/type_sys.md §8.2）。
    biu_ptr biu_fill_type_var(call_ctx *ctx, biu_ptr env, biu_ptr target);

    // vTable 生成（docs/type_sys.md §9.3）：按 toType 成员索引表逐名在 fromType 索引表
    // 定位 → 生成 biu_bytes 数据（头部 fromType/toType + field_index[] + 尾部引用计数槽 0）；
    // 缺失成员 → 返回 NULL。
    biu_bytes *biu_vtable_create(GCState *state, biu_object *fromType, biu_object *toType);

    // 类型检查（docs/type_sys.md §16.1）：obj 是否为 type 的实现；type 是否为 base 的扩展。
    // 自 call.h 迁入（call.h include type_sys.h 保持可见）。
    // ctx 提供 builtin 锚点（ctx->builtins）；ctx == NULL 或锚点未注册 → 保守降级。
    // NULL = builtin.None（底类型）：obj == NULL 恒为任意 type 的实现；
    // type == NULL 为任意 type 的扩展；无约束不用 NULL 表达，显式写 builtin.Any。
    bool biu_obj_is_type(call_ctx *ctx, biu_ptr obj, biu_ptr type);
    bool biu_type_is_type(call_ctx *ctx, biu_ptr type, biu_ptr base);

    // 特化调用参数约束逐参数惰性消解（docs/type_sys.md §16.2 / call.md §4.2）：
    // biu_call 对类型特化的函数描述对象逐参数调用本函数，将参数描述对象的类型约束
    // 中的占位符按 env（type_spec 分层实参）消解为具体类型：
    //   constraint == NULL → 返回 NULL（= builtin.None 约束，不置错）；
    //   env == NULL → 原样返回；type_var → biu_fill_named_var（名字 → 最内层实参）；
    //   复合含占位符 → biu_fill_composite 递归消去；其余 → 原样。
    // 出错返回 NULL 且置 ctx->error（与 biu_fill_type_var 的消去失败约定一致）。
    biu_ptr biu_resolve_param_constraint(call_ctx *ctx, biu_object *env, biu_object *rawDesc, biu_ptr constraint);

#ifdef __cplusplus
}
#endif
