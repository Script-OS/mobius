#ifndef BIU_RT_TYPE_SYS_H
#define BIU_RT_TYPE_SYS_H

// 类型系统布局常量与辅助函数声明（docs/type_sys.md）。
// 类型系统模型：函数描述对象 / 参数描述对象 / class / type_spec / type_var /
// enum / symbol / interface / type_exp 均为「类型」（biu_object 且 extendType != 0）；
// 函数对象不属于类型系统（见 docs/runtime/layout.md §5.1）。

#include "layout.h"
#include "op_enum.h"          // 运算符编号（biu_op_pos / biu_op_index，与前端共用）
#include "builtin_var_enum.h" // builtin 导出变量下标（biu_builtin_var_index，与前端共用）

// 槽位取值：全 F 无意义值（BIU_PTR_UNFILLED）→ NULL；否则掩码低 2 位（biu_field tag）。
// 必须先判全 F 再掩码：0xFF..FF & ~0b11 = 0xFF..FFFC 既非 NULL 也非哨兵（gc.md §3.4 同一顺序）。
// 实参可为 biu_field（biu_object.body[] 槽位）或 biu_ptr（tuple.value[] 槽位），统一转 biu_field。
#define biu_slot_ptr(raw)                                                       \
    (((biu_field)(raw) == (biu_field)BIU_PTR_UNFILLED)                          \
         ? NULL                                                                  \
         : (biu_ptr)biu_field_get_ptr((biu_field)(raw)))

    // 函数对象的 Self 上下文来源（docs/runtime/layout.md §5.1）：
    //   body[BIU_FUNC_OBJ_SELF_TYPE_FIELD] 非 NULL → 它（类方法 = 所属 class）；
    //   否则 → body[BIU_FUNC_OBJ_SELF_FIELD]（实例方法 = 实例，由 biu_self_type_of 推导）；
    //   非函数对象（非对象 / extendType != 0）或容量不足 → NULL。
    // 纯结构查询：不改 ctx、不分配、不置错。兼容仅含 self 槽的旧/测试函数对象。
static inline biu_ptr biu_func_obj_self_source(biu_ptr fn)
{
    if (fn == NULL || ((biu_object *)fn)->head.type != GC_TYPE_OBJECT)
        return NULL;
    biu_object *o = (biu_object *)fn;
    if (o->extendType != 0)
        return NULL; // 类型对象 / 函数描述对象不是函数对象
    if (o->size > BIU_FUNC_OBJ_SELF_TYPE_FIELD)
    {
        biu_ptr selfType = biu_slot_ptr(o->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]);
        if (selfType != NULL)
            return selfType;
    }
    if (o->size > BIU_FUNC_OBJ_SELF_FIELD)
        return biu_slot_ptr(o->body[BIU_FUNC_OBJ_SELF_FIELD]);
    return NULL;
}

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
    // body[5]=特殊函数对象：成员预填充函数、body[6]=运算符重载表（__op_table，§5.2.1）、
    // body[7]=类成员索引表、body[8+]=代码定义的类成员（内部类型亦为类成员）。
#define BIU_CLASS_NAME_FIELD              0
#define BIU_CLASS_CLOSURE_FIELD           1
#define BIU_CLASS_SPEC_DESC_FIELD         2
#define BIU_CLASS_MEMBER_INDEX_FIELD      3
#define BIU_CLASS_MIXINS_FIELD            4
#define BIU_CLASS_AST_FIELD               5
#define BIU_CLASS_OP_TABLE_FIELD          6
#define BIU_CLASS_CLASS_MEMBER_INDEX_FIELD 7
#define BIU_CLASS_MEMBERS_BASE            8
#define BIU_CLASS_EXTEND_TYPE             2

    // 运算符重载表（docs/type_sys.md §5.2.1）：class body[BIU_CLASS_OP_TABLE_FIELD]，
    // biu_tuple 长度恰 BIU_OP_COUNT（可为 NULL = 该类完全未重载任何运算符）；
    // value[i] 为 NULL（该运算符完全未重载）或 op_impl_list（biu_tuple，
    // 长度 BIU_OP_IMPL_STRIDE 的整数倍，每 BIU_OP_IMPL_STRIDE 个元素一组：
    //   [+BIU_OP_IMPL_LEFT_OFF]  = 左操作数类型，可为 Self（未命名 type_var，§8）；
    //                              **Convert 例外**：左槽是目标类型（声明返回类型），
    //                              不是左操作数（源类型由承载类隐式给出，见 §5.2.3）
    //   [+BIU_OP_IMPL_RIGHT_OFF] = 右操作数类型；单操作数运算符必须为 NULL（builtin.None）
    //   [+BIU_OP_IMPL_FUNC_OFF]  = 实现该运算符的函数对象 / 函数描述对象
    // 每组左、右操作数类型至少有一个是 Self；Convert 的左槽可为具体类型或 Self）。
    // BIU_OP_COUNT（槽位数 = 17）与各运算符的槽位 / 符号表位置见 op_enum.h 的
    // biu_op_index / biu_op_pos（本文件不再重复定义数字）。
#define BIU_OP_IMPL_STRIDE    3
#define BIU_OP_IMPL_LEFT_OFF  0
#define BIU_OP_IMPL_RIGHT_OFF 1
#define BIU_OP_IMPL_FUNC_OFF  2

    // 可重载运算符索引表（docs/grammar/exp.md §5.1）：把 builtin.Operator 枚举中
    // 「可被用户重载」的成员按序映射到连续 0..BIU_OP_COUNT-1 的索引。
    // 表项顺序即索引（biu_op_index）；enumPos = 该运算符在 builtin.Operator 符号表
    // 中的位置（biu_op_pos）；
    // arity = 语言内重载函数的操作数个数（1 = 单操作数，右操作数类型必须为 None；
    // 2 = 双操作数）。六个比较运算符（LT/LE/GT/GE/EQ/NEQ）经 Compare 协议统一实现，
    // 不占索引（biu_op_index_of_* 对它们返回 -1）。
    // Hash（BIU_OP_POS_HASH）为「仅用于运算符重载」的运算符：有索引
    // （BIU_OP_IDX_HASH）与 arity（1），但 commonExp 中没有对应语法、不参与运算优先级
    // 排序——只能经 biu_call_op 显式分派。
    typedef struct
    {
        biu_op_pos enumPos;
        const char *name; // 枚举成员短名（如 "Add"；完整名为 "builtin.Operator.Add"）
        int arity;
    } biu_op_desc;

    extern const biu_op_desc biu_op_index_table[BIU_OP_COUNT];

    // 枚举位置（biu_op_pos）→ 索引；无索引（六个比较运算符）/ 越界 → -1。
    int biu_op_index_of_enum_pos(biu_op_pos enumPos);
    // 运算符名（接受 "Add" 与 "builtin.Operator.Add"）→ 索引；未知 → -1。
    int biu_op_index_of_name(const char *name);
    // 运算符符号量对象（builtin.Operator.<名> 的实例）→ 索引；非符号 / 无索引 → -1。
    int biu_op_index_of_symbol(biu_ptr symbol);
    // 索引 → 枚举成员短名（越界 → NULL）；索引 → 操作数个数（越界 → 0）。
    const char *biu_op_index_name(int index);
    int biu_op_arity_of_index(int index);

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
    // tag=可读写性、ptr=类型约束；方法成员的约束槽仍为返回约束）、
    // body[2]=按成员索引对齐的方法参数签名表（biu_tuple，长度=成员数）：
    // 属性成员槽 NULL；方法成员槽 = 参数描述表（n*BIU_PARAM_STRIDE：
    // 参数名 / 类型约束 / 无默认值标记 NULL）。
#define BIU_INTERFACE_NAME_FIELD        0
#define BIU_INTERFACE_DESC_FIELD        1
#define BIU_INTERFACE_METHOD_SIGS_FIELD 2
#define BIU_INTERFACE_EXTEND_TYPE       7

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

    // builtin 类型对象锚点（docs/builtin.md §4）：类型检查分派中除 Any / TypeSpec /
    // TypeExp / Interface 外的种类识别已改经 biu_object.extendType（各 BIU_*_EXTEND_TYPE
    // 互异）完成，不再依赖锚点；余下锚点（unionSym / interSym 为 type_exp 的 kind 标记
    // 符号量，any / typeSpec / typeExpType / interfaceType 为种类锚点）经 runtime_ctx.builtins
    // 传递——builtins 为 biu_ptr 指向 builtin module 对象（由 builtin 模块的 init 入口
    // 填充），消费点按其 closure 变量环境中的规范变量名解析（Any / TypeSpec / TypeExp /
    // Interface / Union / Intersection）。builtins 为 NULL（未注册）或变量不存在 →
    // 对应锚点缺失 → 类型检查对相应分支保守降级。

    // builtin 锚点按名解析（docs/builtin.md §4）：经 ctx->builtins（指向 builtin
    // module 对象）的 closure 变量环境（layout.md §4 var_desc [name, value]）查规范
    // 变量名。ctx == NULL / builtins == NULL / 非 module 对象 / 变量不存在 → NULL
    // （锚点未注册 → 消费点保守降级；纯查询，不置错）。
    // 实现 = 「名字表查下标 → 委托 biu_builtin_var_at」，供 C 侧按名使用。
    biu_ptr biu_builtin_var(runtime_ctx *ctx, const char *name);

    // builtin 锚点按**导出下标**直取（docs/builtin.md §3、op_enum.h 同款契约）：
    // ctx->builtins 的 closure[BIU_CLOSURE_VAR_BASE + index] → var_desc.value[1]
    // （biu_slot_ptr 归一化 tag）。生成代码用它实现「builtin 变量默认可见」：
    // 下标是编译期常量（biu_builtin_var_index），运行期 O(1)、无名字比较。
    // ctx / builtins 未注册 / 越界 / 元素非 var_desc → NULL（不置错——builtin 未注册
    // 是容忍态，与按名版一致）。
    biu_ptr biu_builtin_var_at(runtime_ctx *ctx, biu_builtin_var_index index);

    // 类实例化（docs/type_sys.md §5.6）：签名同 biu_call（call.md §4）；
    // callee = 类或类型特化的类；args / kwargs 透传给 __init__。
    biu_ptr biu_new(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);

    // 类对象构造（docs/grammar/class.md §4）：在定义点建一个 class 类型对象。
    //   type → builtin.Class；extendType = BIU_CLASS_EXTEND_TYPE；
    //   body[0] 名（非空 biu_bytes）/ [1] closure / [2] spec_desc（可 NULL）/
    //   [3] 成员索引表（必填，偶数长 tuple）/ [4] 基类列表（tuple 或 NULL）/
    //   [5] 成员预填充函数（函数对象或 NULL）/ [6] op_table（NULL 或经 biu_op_table_check）/
    //   [7] 类成员索引表（偶数长 tuple 或 NULL）。
    // 对象容量 = BIU_CLASS_MEMBERS_BASE + 类成员数；body[8+] 由调用方经 biu_member_def 填。
    biu_ptr biu_class_new(runtime_ctx *ctx, biu_ptr name, biu_ptr closure, biu_ptr spec_desc,
                          biu_ptr member_index, biu_ptr mixins, biu_ptr prefill,
                          biu_ptr op_table, biu_ptr class_member_index);

    // 类型特化（docs/type_sys.md §7.3）：标准 BIU_FN；callee = 类 / 函数描述对象 /
    // 类型特化的类（缺最后一层）/ 类型特化的函数描述对象（缺最后一层）；
    // args = biu_tuple（每实参须为类型且为对应约束的扩展）；返回新建 type_spec。
    biu_ptr biu_type_spec(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);

    // 占位符消去（docs/type_sys.md §8.2）：env 与 target 均为类型特化对象，层数须一致；
    // 同层按位置替换占位符（env 对应实参仍为占位符 → 报错）；最内层校验占位符名字；
    // 复合实参（type_spec / type_exp / interface）递归消去。返回新建消去结果；
    // 无法完全消去 → 返回 NULL 并置 ctx->exception。
    // 注：三参签名（含 ctx）与计划初稿的「biu_fill_type_var(env, target)」不同——
    // 消去过程需要分配新对象（GCState）与错误上报（见 docs/type_sys.md §8.2）。
    biu_ptr biu_fill_type_var(runtime_ctx *ctx, biu_ptr env, biu_ptr target);

    // Self（当前类型，docs/type_sys.md §8）：不带名字的 type_var（body[0] 槽经
    // biu_slot_ptr 后为 NULL 或长度 0 的 biu_bytes）即 Self 占位符——占位符消去时
    // 解析为「当前类型」，而不是按名查参数名表。
    bool biu_is_self_type(biu_ptr type);

    // 求「当前类型」对应的 class（Self 的解析结果，docs/type_sys.md §8.2）：
    //   class → 自身；type_spec → 其原始类型（递归，§7.2）；实例 → 其 type 递归；
    //   其余（NULL / 非 OBJECT / 非类型）→ NULL。纯结构查询，不改 ctx。
    biu_ptr biu_self_type_of(biu_ptr source);

    // 「当前类特化身份」：与 biu_self_type_of 不同，**不把 type_spec 降成 raw class**。
    //   type_spec（raw 为 class）→ 自身；class → 自身；实例 → 其 type（同上递归）；
    //   其余（含函数对象 / 接口 / NULL）→ NULL。类类型参数解析与类方法上下文用它。
    biu_object *biu_class_env_of(biu_ptr source);

    // 派生一个函数对象并改写 Self 上下文槽（类方法访问 / @op 分派用）：
    // proto 必须是函数对象（type = 普通函数描述对象或函数描述对象的 type_spec）；
    // 新对象共享 proto 的 type（描述对象与 closure）、self 槽置 NULL、selfType 槽置
    // 给定类特化对象。pin 语义同 createGCObject。
    biu_ptr biu_func_obj_derive_self_type(runtime_ctx *ctx, biu_ptr proto, biu_ptr selfType, bool pin);

    // 两层参数约束消解（docs/type_sys.md §8 / §16.2）：
    //   * 函数自身特化环境（funcEnv / funcRawDesc）优先；
    //   * 其次外部类特化环境（classEnv / classRawDesc）；
    //   * 命名 type_var 按各自 raw 描述对象的 spec_desc 名字表查位置，从对应 env 最内层
    //     实参取值；Self 解析为 selfSource 的当前类型。
    // 复合 type_spec / type_exp / interface 递归消去；无占位符原样返回。失败 → NULL + 置错。
    biu_ptr biu_resolve_param_constraint_envs(runtime_ctx *ctx, biu_object *funcEnv,
                                              biu_object *funcRawDesc, biu_object *classEnv,
                                              biu_object *classRawDesc, biu_ptr constraint,
                                              biu_ptr selfSource);

    // 运算符重载表查询（docs/type_sys.md §5.2.1）：cls 为 class 对象时返回
    // body[BIU_CLASS_OP_TABLE_FIELD] 中第 index 项（NULL = 该类未重载该运算符）；
    // cls 非 class / 槽位缺失 / index 越界 → NULL。
    biu_ptr biu_op_impl_list(biu_ptr cls, int index);

    // 运算符重载表校验（docs/type_sys.md §5.2.1 格式不变量）：opTable 为 NULL
    // （该类完全未重载任何运算符）→ true；否则须为长度恰 BIU_OP_COUNT 的 biu_tuple，
    // 每项为 NULL 或 op_impl_list——长度 BIU_OP_IMPL_STRIDE 的整数倍、每组的
    // 左/右操作数类型至少一个为 Self（biu_is_self_type）、单操作数运算符右操作数
    // 类型必须为 NULL（builtin.None）、双操作数运算符右操作数类型必须非 NULL、
    // 实现槽须为函数对象或函数描述对象。任一不符 → 置 ctx->exception 并返回 false。
    bool biu_op_table_check(runtime_ctx *ctx, biu_ptr opTable);

    // 运算符实现登记（docs/grammar/class.md §6.3）：把 fn 按其**声明参数约束**登记为
    // class __op_table[index] 的一条 `(左操作数类型, 右操作数类型, 实现)` 三元组。
    //   左 / 右 = 参数描述表（BIU_FUNC_ARG_DESC_FIELD，步长 BIU_PARAM_STRIDE）里对应
    //   参数的约束槽（`Self` 原样保留为无名 type_var）；一元运算符右槽 = NULL
    //   （builtin.None，与 §5.2.1 规则 6 一致）。
    // 校验（任一不符 → 置 ctx->exception、不写入）：ctx / state 缺失；cls 非 class；
    //   index 越界；fn 非函数对象 / 函数描述对象；参数个数 != biu_op_arity_of_index；
    //   前 arity 个参数约束中没有一个 `Self`（biu_is_self_type）。
    // 写入语义：__op_table 懒建（NULL → BIU_OP_COUNT 槽、全 NULL），op_impl_list 懒建 /
    //   追加（保留既有顺序；§5.2.2 从表尾向前匹配 ⇒ **后登记者优先**）。无返回值。
    void biu_op_impl_add(runtime_ctx *ctx, biu_ptr cls, size_t index, biu_ptr fn);

    // 运算符重载分派与求值（docs/type_sys.md §5.2.2）：按运算符枚举符号查
    // __op_table → 逆序匹配 op_impl_list → 以「类方法调用」执行实现并返回结果。
    //   op     builtin.Operator.<名> 符号量（biu_op_index_of_symbol 可识别者）；
    //          六个比较符号（LT/LE/GT/GE/EQ/NEQ）不占索引 → 不可直接分派（置错）
    //   left   左操作数（一元的被操作对象 / 二元的左操作数）；须非 NULL
    //   right  右操作数；一元运算符必须为 NULL
    // 检索顺序（规则 1）：先左操作数的 __op_table，无匹配再反射到右操作数的；
    // 单侧检索要求承载侧的左/右约束为 Self（规则 3），另一侧按类型约束校验（规则 4）。
    // 调用形态（规则 6/7/8）：实现按类方法执行——self 就是承载实现的类本身，不指向
    // 操作数实例，故本函数**不改写任何 self 槽**；全部操作数作位置实参（二元 2 个：
    // 左、右；一元 1 个：左）。参数描述中的 Self 由 biu_call 步骤 3.1 从 callee 的
    // self 槽消解（类方法 → 所属 class）；条目 self 槽为空 → Self 不消解（既有失败路径）。
    // 返回实现结果；失败（含两侧均无匹配）返回 NULL 并置 ctx->exception——不清除既有
    // 错误标志（与 biu_call 一致；入口清零的约定属 ops.*）。
    biu_ptr biu_call_op(runtime_ctx *ctx, biu_ptr op, biu_ptr left, biu_ptr right);

    // 同上，但**按运算符索引**入口（`biu_op_index_table` 的表序，即 `biu_op_index`）：
    // 生成代码用这一形态——索引是编译期常量（builtin.Operator 的顺序固定，见
    // op_enum.h 的顺序表与 type_sys.c 的 biu_op_index_table），因此完全没有符号量
    // 构造与名字查找。opIndex 越界 → 置 ctx->exception。
    // biu_call_op 即「biu_op_index_of_symbol(op) → 委托本函数」的薄包装。
    // **Convert 例外**：它按目标类型分派、没有第二个操作数，`biu_call_op_at` /
    // `biu_call_op` 对 BIU_OP_IDX_CONVERT 一律置错；请用 biu_call_convert。
    biu_ptr biu_call_op_at(runtime_ctx *ctx, biu_op_index opIndex, biu_ptr left, biu_ptr right);
    // 同上但保留实现返回的 ref（List Index 的赋值目标 / ref(...) 内层用）。
    biu_ptr biu_call_op_at_keep_ref(runtime_ctx *ctx, biu_op_index opIndex, biu_ptr left, biu_ptr right);

    // 只查询是否存在可匹配的 __op_table 实现（不调用实现、不装配实参 / callee）：
    // 与 biu_call_op_at 的匹配阶段一致——左侧优先，二元运算符可反射右表；Bool LogicNot
    // 特判不在查询范围内。返回 true = 找到匹配实现；false = 未找到或发生错误。
    // *error（可传 NULL）为真表示查询遇到结构错误或进入时 ctx->exception 已非空；查询
    // 不清理既有错误。索引越界 / Convert / 操作数 arity 不符 / 畸形 __op_table 均置错；
    // ctx == NULL 或 ctx->state == NULL 时返回 false 且不置错。
    bool biu_op_has_impl(runtime_ctx *ctx, biu_op_index opIndex, biu_ptr left, biu_ptr right,
                         bool *error);

    // 类型转换（docs/type_sys.md §5.2.3）：在 obj 所属类的 __op_table[Convert] 中
    // 按**目标类型精确相等**匹配实现，以类方法调用执行（obj 作唯一位置实参），并校验
    // 结果满足 targetType。
    //   obj         被转换对象（非 NULL；其所属类承载 Convert 表）
    //   targetType  具体类型对象（非 NULL、extendType != 0、不是 type_var）
    // 精确相等 = 同一对象或互相扩展（biu_type_is_type 双向）；基类 / 子类关系不匹配。
    // 无匹配 / 目标非法 / 表结构非法 / 结果类型不符 → NULL + ctx->exception。
    // 本函数不清 ctx->exception（与 biu_call_op_at 一致）。
    biu_ptr biu_call_convert(runtime_ctx *ctx, biu_ptr obj, biu_ptr targetType);

    // 类型对象 → 其 class（docs/type_sys.md §2）：输入为 class → 原样返回；
    // 类型特化的 class（type_spec）→ 返回其原始 class（最内层）；其余（含 NULL /
    // 非 OBJECT）→ NULL。消费方：ops（成员表定位需 class 的元组成员索引表）。
    biu_object *biu_class_of(biu_ptr p);

    // vTable 生成（docs/type_sys.md §9.3）：按 toType 成员索引表逐名在 fromType 索引表
    // 定位 → 生成 biu_bytes 数据（头部 fromType/toType + 引用计数槽 0 + field_index[]）；
    // 缺失成员 → 返回 NULL。toType 可以是 class / type_spec，也可以是接口对象
    //（接口成员表 body[1] 的 2 倍长描述表；成员序数即接口成员序数）。
    // ctx 契约：仅需 ctx 非 NULL（state 经 ctx->state 用于分配）。
    biu_bytes *biu_vtable_create(runtime_ctx *ctx, biu_object *fromType, biu_object *toType);

    // vTable 全局缓存查找（docs/type_sys.md §9.4）：key = (uintptr_t)fromType +
    // (uintptr_t)toType 指针拼接的 biu_bytes，经 ctx->vtableCache（biu_hash_map）命中即返回
    // 缓存 vTable；未命中生成并缓存（缓存失败仍返回新 vTable）。无效类型对（缺成员/非类
    // 输入）→ 返回 NULL 且不缓存失败。ctx->vtableCache 为 NULL（未初始化 / 分配失败）→
    // 降级为不缓存直接创建。ctx 契约同 hash_map set/get：ctx 与 ctx->callerFrame 非 NULL
    // （hash/eq 调用挂载 args 用）；callerFrame 缺失 → 不缓存降级，不崩溃。
    biu_bytes *biu_vtable_get(runtime_ctx *ctx, biu_object *fromType, biu_object *toType);

    // vTable 引用计数（docs/type_sys.md §9.2/§9.4）：vTable 引用计数槽 refcount
    // （头部后固定偏移 2*sizeof(uintptr_t)、field_index 之前）uint32_t 编码 =
    // bit 31（cache-managed 标志）+ 低 31 位引用计数（引用该 vTable 的活 biu_iface 数）。
    // 全部访问器 size 守护（非 vTable 数据 → no-op/0）+ bit31 门控（未标记 → no-op/0），
    // 对任意 biu_bytes 均安全（普通 bytes 当 vTable 的用法不受影响）。
    uint32_t biu_vtable_refcount(const biu_bytes *vt);
    void biu_vtable_retain(biu_bytes *vt);      // 仅标记 vTable：+1（饱和）
    void biu_vtable_release(biu_bytes *vt);     // 仅标记 vTable：-1（下限 0）
    void biu_vtable_mark_cached(biu_bytes *vt); // 置 bit31（biu_vtable_get 缓存前调用）

    // 类型检查（docs/type_sys.md §16.1）：obj 是否为 type 的实现；type 是否为 base 的扩展。
    // 自 call.h 迁入（call.h include type_sys.h 保持可见）。
    // ctx 提供 builtin 锚点（ctx->builtins = builtin module 对象，按名解析，见
    // docs/builtin.md §4）；ctx == NULL 或锚点未注册（builtins 为 NULL / 变量不存在）
    // → 保守降级。
    // NULL = builtin.None（底类型）：obj == NULL 恒为任意 type 的实现；
    // type == NULL 为任意 type 的扩展；无约束不用 NULL 表达，显式写 builtin.Any。
    bool biu_obj_is_type(runtime_ctx *ctx, biu_ptr obj, biu_ptr type);
    bool biu_type_is_type(runtime_ctx *ctx, biu_ptr type, biu_ptr base);

    // 透明接口视图（docs/grammar/interface.md / docs/type_sys.md §9）：
    //   biu_value_unwrap：biu_iface → data；其余原样。用于普通值操作在需要实际对象时
    //   按底层数据解释接口约束视图。
    //   biu_apply_type_constraint：对一个存储约束点做“检查后附加/移除视图”——先以底层
    //   数据判定 type（视图与类型参数同样按底层数据解释），通过后：
    //      * type 是接口 → 返回携带该接口的 biu_iface 视图（同一接口视图幂等）；
    //      * 其它类型 → 返回底层数据（去掉接口上下文）。
    //   值为 NULL（builtin.None）时保持 NULL；失败返回 false 并置 ctx->exception。
    biu_ptr biu_value_unwrap(biu_ptr value);
    bool biu_apply_type_constraint(runtime_ctx *ctx, biu_ptr *value, biu_ptr type);

    // 特化调用参数约束逐参数惰性消解（docs/type_sys.md §16.2 / call.md §4.2）：
    // biu_call 对类型特化的函数描述对象逐参数调用本函数，将参数描述对象的类型约束
    // 中的占位符按 env（type_spec 分层实参）消解为具体类型：
    //   constraint == NULL → 返回 NULL（= builtin.None 约束，不置错）；
    //   env == NULL → 原样返回；type_var → biu_fill_named_var（名字 → 最内层实参）；
    //   复合含占位符 → biu_fill_composite 递归消去；其余 → 原样。
    // 出错返回 NULL 且置 ctx->exception（与 biu_fill_type_var 的消去失败约定一致）。
    biu_ptr biu_resolve_param_constraint(runtime_ctx *ctx, biu_object *env, biu_object *rawDesc, biu_ptr constraint);

    // 同上，但额外把 Self（不带名字的 type_var）解析为 selfSource 对应的 class
    // （docs/type_sys.md §8.2）：selfSource 为被调函数对象的 self 槽（函数对象
    // body[BIU_FUNC_OBJ_SELF_FIELD]），经 biu_self_type_of 求当前类型。
    //   selfSource == NULL / 无法求当前类型 → Self 保持原样（等价于无 Self 支持，
    //   由后续 biu_obj_is_type 保守判定；不额外置错）。
    // biu_resolve_param_constraint 是本函数 env 版本（selfSource == NULL）的包装。
    biu_ptr biu_resolve_param_constraint_self(runtime_ctx *ctx, biu_object *env, biu_object *rawDesc,
                                              biu_ptr constraint, biu_ptr selfSource);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_TYPE_SYS_H
