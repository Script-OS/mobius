#ifndef BIU_RT_OP_ENUM_H
#define BIU_RT_OP_ENUM_H

// 运算符编号契约（docs/grammar/exp.md §5.1 / §9.4、docs/type_sys.md §5.2.1）。
//
// `builtin.Operator` 的**成员顺序是固定约定**，由此派生两套编号，二者都直接出现在
// 接口上（`biu_op_symbol_at(ctx, biu_op_pos)` / `biu_call_op_at(ctx, biu_op_index, …)`），
// 也出现在生成代码里作为 i64 立即量。任何调用点都不应再写裸数字——本文件是这两套编号的
// **唯一定义**，运行时（C）与前端代码生成（C++）共用同一份。
//
// 本文件刻意**零依赖**（不 include 任何头、不含函数 / 宏 / extern 数据）：前端的
// `src/biuc/mlir_exp.hpp` 只想要「编号」，不该被拉进 GC / GMP 之类的运行时头。
//
//   位置（biu_op_pos）   = 成员在 builtin.Operator 符号表元组里的下标（0..22）
//   索引（biu_op_index） = class __op_table 的槽位（0..16，只有可重载者占槽位）
//
//       位置  符号        索引
//       ----  ----------  ----
//       0     Index       0
//       1     Neg         1
//       2     LogicNot    2
//       3     BitNot      3
//       4     Mul         4
//       5     Div         5
//       6     Mod         6
//       7     Add         7
//       8     Sub         8
//       9     ShiftLeft   9
//       10    ShiftRight  10
//       11    BitAnd      11
//       12    BitXor      12
//       13    BitOr       13
//       14    LT          —（经 Compare 协议统一实现，不占槽位）
//       15    LE          —
//       16    GT          —
//       17    GE          —
//       18    EQ          —
//       19    NEQ         —
//       20    Compare     14
//       21    Hash        15（仅重载用：无 commonExp 语法，不参与优先级排序）
//       22    Convert     16（仅重载用：无 commonExp 语法；按目标类型分派，见 type_sys.md §5.2.3）

#ifdef __cplusplus
extern "C"
{
#endif

// builtin.Operator 符号表位置。`BIU_OP_POS_COUNT` 既是元素个数上界，也用作
// 「该节点不是运算符」的哨兵（越界值，任何按位置取符号量的地方都会拒绝它）。
typedef enum biu_op_pos
{
    BIU_OP_POS_INDEX = 0,
    BIU_OP_POS_NEG,
    BIU_OP_POS_LOGIC_NOT,
    BIU_OP_POS_BIT_NOT,
    BIU_OP_POS_MUL,
    BIU_OP_POS_DIV,
    BIU_OP_POS_MOD,
    BIU_OP_POS_ADD,
    BIU_OP_POS_SUB,
    BIU_OP_POS_SHIFT_LEFT,
    BIU_OP_POS_SHIFT_RIGHT,
    BIU_OP_POS_BIT_AND,
    BIU_OP_POS_BIT_XOR,
    BIU_OP_POS_BIT_OR,
    BIU_OP_POS_LT,
    BIU_OP_POS_LE,
    BIU_OP_POS_GT,
    BIU_OP_POS_GE,
    BIU_OP_POS_EQ,
    BIU_OP_POS_NEQ,
    BIU_OP_POS_COMPARE,
    BIU_OP_POS_HASH,
    BIU_OP_POS_CONVERT,
    BIU_OP_POS_COUNT,
} biu_op_pos;

// class __op_table 的索引槽位（`biu_op_index_table` 的表序）。六个比较符不占槽位，
// 故 `BIU_OP_COUNT`（17）< `BIU_OP_POS_COUNT`（23）；`BIU_OP_COUNT` 同时是上界与
// 「无索引」的哨兵。
typedef enum biu_op_index
{
    BIU_OP_IDX_INDEX = 0,
    BIU_OP_IDX_NEG,
    BIU_OP_IDX_LOGIC_NOT,
    BIU_OP_IDX_BIT_NOT,
    BIU_OP_IDX_MUL,
    BIU_OP_IDX_DIV,
    BIU_OP_IDX_MOD,
    BIU_OP_IDX_ADD,
    BIU_OP_IDX_SUB,
    BIU_OP_IDX_SHIFT_LEFT,
    BIU_OP_IDX_SHIFT_RIGHT,
    BIU_OP_IDX_BIT_AND,
    BIU_OP_IDX_BIT_XOR,
    BIU_OP_IDX_BIT_OR,
    BIU_OP_IDX_COMPARE,
    BIU_OP_IDX_HASH,
    BIU_OP_IDX_CONVERT,
    BIU_OP_COUNT,
} biu_op_index;

// 契约自检：编号的个数被冻结。改动 builtin.Operator 的成员表（builtin.c 的
// operatorSymbols / type_sys.c 的 biu_op_index_table）却忘了同步这里，就编译不过。
// 这是全仓**唯一**允许出现这两个数字的地方——其余调用点一律用枚举名。
#ifdef __cplusplus
static_assert(BIU_OP_POS_COUNT == 23, "builtin.Operator 必须有 23 个成员（docs/grammar/exp.md §9.4）");
static_assert(BIU_OP_COUNT == 17, "class __op_table 必须有 17 个槽位（docs/type_sys.md §5.2.1）");
#else
_Static_assert(BIU_OP_POS_COUNT == 23, "builtin.Operator 必须有 23 个成员（docs/grammar/exp.md §9.4）");
_Static_assert(BIU_OP_COUNT == 17, "class __op_table 必须有 17 个槽位（docs/type_sys.md §5.2.1）");
#endif

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_OP_ENUM_H
