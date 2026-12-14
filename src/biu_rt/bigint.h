#ifndef BIU_RT_BIGINT_H
#define BIU_RT_BIGINT_H

// builtin.Int —— 基础大整数类型（docs/runtime/bigint.md）。
//
// 定位：mobius 的基础整数类型之一，是一个**正常的 class**（唯一成员 `$impl`）；
// `$impl` 成员的值是一个 biu_bytes，其内容即「符号 + 幅值」的大整数实现数值。
// limb 类型直接采用 GMP 的 mp_limb_t（载荷布局与 mpz_t 对齐，见下），算术由 libgmp
// 的 mpn（low-level）接口实现。
//
// ---- $impl 载荷格式（biu_bytes.value 起始处）----
//
//   typedef struct biu_int_impl
//   {
//       int32_t   size;     // 带符号 limb 数（同 mpz_t._mp_size）：>0 正、<0 负、0 = 零
//       mp_limb_t limbs[];  // |size| 个 limb，小端（最低有效 limb 在前）
//   } biu_int_impl;
//
//   mpz_t                   本设计
//   ----------------------  ------------------------------------------------
//   _mp_size（带符号计数）   size（int32_t，同义）
//   _mp_d（limb 指针）       limbs[]（紧跟头部，内联于同一个 biu_bytes）
//   _mp_alloc（容量）        不单独存：capacity = (bytes.size - sizeof(biu_int_impl))
//                                                / sizeof(mp_limb_t)
//
// 不变量（biu_int_impl_of 逐项校验，不符 → ctx->exception）：
//   1. bytes.size >= sizeof(biu_int_impl) 且余数为 sizeof(mp_limb_t) 的整数倍；
//   2. |size| <= capacity、size != INT32_MIN、capacity <= INT32_MAX；
//   3. size == 0 ⟺ 零值（无 limb）；size != 0 时最高位 limb 非 0（无冗余前导零）；
//   4. 数值 = sign(size) × Σ limbs[i]·(2^GMP_LIMB_BITS)^i。
//   容量可大于 |size|（构造时按调用方给出的 limb 数分配，规范化只改 size）。
//   载荷仅作本运行期内表示（无序列化契约），limb 布局直接采用宿主机 GMP 的格式。
//
// 对齐：sizeof(biu_int_impl) 与 offsetof(biu_bytes, value) 均为 _Alignof(mp_limb_t)
// 的整数倍（64 位 limb 时分别 8 / 16），createGCBytes 以 PTR_ALIGNMENT 对齐分配，
// 故 limbs 天然对齐；bigint.c 以静态断言 + 读取侧运行期检查固化该前提。
//
// ---- 范围 ----
// 含：类型对象识别、载荷视图、构造（limb 数组 / u64 / i64 / 十进制数字串）、
// biu_new 零值预填充、**全部数值运算符的底层 C API**（比较 / 取负 / 加 / 减 / 乘 /
// 除 / 取余 / 位运算 / 移位 / 32 位哈希）与 __op_table 装配。
//
// 数值语义（与 docs/runtime/bigint.md 一致）：
//   * 除 / 取余：**截断向零**。q · b + r = a，|r| < |b|，r 的符号随 a（整除时为规范零）。
//   * 位运算：**无限二进制补码**（~x = -x-1；-1 & 3 = 3）。
//   * 右移：算术右移（负数向负无穷取整），超过位宽时饱和为 0 / -1；左移保留符号。
//   * 移位计数必须是非负 Int；负数计数 / 左移超出 limb 上限 → 错误。
//   * Hash：返回 [0, 2^32) 的非负 Int，输入为「符号字节 + 小端 limb 字节」的规范编码，
//     固定 MurmurHash3_x86_32 seed 0，与容量 / 实例身份无关（无跨架构契约）。
//
// 不含：十进制**输出**（to_decimal / to_i64）、Index / LogicNot 运算符重载。
//
// ---- 错误与 GC 纪律（与 ops.h §4 同一惯例）----
//   - 入口不清 ctx->exception；失败置静态哨兵并返回 NULL/false；
//     biu_int_class / biu_int_is 为纯查询，不置错。
//   - 返回的 Int 与 biu_new 一致：构造期 pin=true，挂接完成后 unpin 再返回；
//     调用方须在下次分配前让其可达（挂接到 pin 根）。
//   - 入参须由调用方在调用期间保持可达（本组函数不 pin/恢复入参的 GC 状态）。
//   - 失败出口逐一 unpin 已建未挂接的 pin 对象并释放 malloc 临时区。
//   - 算术 / 位运算 / 移位 / 比较只读操作数，任何失败都不修改输入实例。

#include <gmp.h>
#include <stdint.h>

#include "call.h" // runtime_ctx（含 biu_ptr / GCState / biu_object / biu_bytes）

#ifdef __cplusplus
extern "C"
{
#endif

    // $impl 在 builtin.Int 实例 body 中的槽位（成员索引表恰好 1 项，序 0）
#define BIU_INT_IMPL_SLOT 0

    // $impl 载荷视图（见文件头格式说明）
    typedef struct biu_int_impl
    {
        int32_t size;      // 带符号 limb 数（同 mpz_t._mp_size）
        mp_limb_t limbs[]; // |size| 个 limb，小端
    } biu_int_impl;

    // builtin.Int 类型对象（经 ctx->builtins 的 closure 变量环境按名解析 "Int"）。
    // 未注册 / 变量缺失 / 不是 class → NULL（纯查询，不置错）。
    biu_ptr biu_int_class(runtime_ctx *ctx);

    // obj 是否为 builtin.Int 的实例（普通对象、extendType == 0、
    // biu_class_of(obj->type) == builtin.Int）。纯查询，不置错。
    bool biu_int_is(runtime_ctx *ctx, biu_ptr obj);

    // 校验并返回 obj 的 $impl 载荷视图；任一不变量不符 → 置 ctx->exception 并返回 NULL。
    const biu_int_impl *biu_int_impl_of(runtime_ctx *ctx, biu_ptr obj);

    // 由「符号 × 幅值」构造 builtin.Int 实例（规范化副本）。
    //   sign   >0 正、<0 负；幅值为 0 时结果恒为规范零（size = 0）
    //   limbs  幅值 limb 数组（n == 0 时可为 NULL）
    //   n      limb 个数（分配容量 = n；须 <= INT32_MAX）
    // 失败（NULL ctx / builtin 未注册 / n 越界 / limbs 为 NULL 且 n > 0 / 分配失败）
    // → 置 ctx->exception 并返回 NULL。
    biu_ptr biu_int_new(runtime_ctx *ctx, int sign, const mp_limb_t *limbs, size_t n);

    // 由无符号 / 有符号 64 位整数构造（按 GMP_LIMB_BITS 切分为若干 limb）。
    biu_ptr biu_int_from_u64(runtime_ctx *ctx, uint64_t value);
    biu_ptr biu_int_from_i64(runtime_ctx *ctx, int64_t value);

    // 由**十进制数字串**构造（任意精度；docs/grammar/exp.md §9.3 的大整数字面量落地原语）：
    //   digits  len 个 ASCII 数字（'0'..'9'，无符号前缀、无分隔符——`_` 已由前端剥掉）
    // 实现：按上界 capacity = len*4/GMP_LIMB_BITS + 2 直接分配 $impl 载荷，再逐位
    // `value = value*10 + digit` 累加（mpn_mul_1 / mpn_add_1，原地）；前导零被吸收、
    // 全零 → 规范零（size == 0）。未用到的容量尾部清零。
    // 注：不用 `mpn_set_str`——它接受**二进制编码的数字**（每字节 0..base-1）而不是
    // ASCII 数字字符，直接喂 "12345" 会得到 49*10^4+50*10^3+… 的错误结果。
    // 失败（ctx/state 为 NULL、digits 为 NULL 或 len == 0、含非数字字节、容量溢出 / 超
    // INT32_MAX、builtin 未注册、分配失败）→ 置 ctx->exception 并返回 NULL。
    biu_ptr biu_int_from_decimal(runtime_ctx *ctx, const char *digits, size_t len);

    // ---- 数值原语（docs/runtime/bigint.md §4）----
    //
    // 全部原语的公共契约：
    //   * 操作数须为合法 builtin.Int（经 biu_int_impl_of 校验）；非 Int / 非法载荷 →
    //     置 ctx->exception 并返回 NULL。
    //   * 成功返回**新构造**的 builtin.Int 实例（输入不被修改）；零结果规范化（size == 0）。
    //   * 入口不清 ctx->exception；失败置静态哨兵。返回实例未 pin（与 biu_int_new 一致），
    //     调用方须在下一次分配前让其可达。

    // 比较：返回 -1 / 0 / 1 的新 Int（左 < / == / > 右）。先比符号与 |size|，等长用 mpn_cmp。
    biu_ptr biu_int_compare(runtime_ctx *ctx, biu_ptr a, biu_ptr b);

    // 取负：零保持零；非零翻转符号、幅值不变。
    biu_ptr biu_int_neg(runtime_ctx *ctx, biu_ptr a);

    // 加 / 减：同号 mpn_add（结果可多 1 limb），异号先比幅值再 mpn_sub；容量上限 INT32_MAX。
    biu_ptr biu_int_add(runtime_ctx *ctx, biu_ptr a, biu_ptr b);
    biu_ptr biu_int_sub(runtime_ctx *ctx, biu_ptr a, biu_ptr b);

    // 乘：mpn_mul（单 limb 因子走 mpn_mul_1）；容量 nA+nB；任一为零 → 规范零。
    biu_ptr biu_int_mul(runtime_ctx *ctx, biu_ptr a, biu_ptr b);

    // 除 / 取余：**截断向零**。biu_int_div 返回向零取整的商；biu_int_mod 返回符号随
    // 被除数的余数（a = q·b + r、|r| < |b|）。除数为零 → 置错 + NULL。
    biu_ptr biu_int_div(runtime_ctx *ctx, biu_ptr a, biu_ptr b);
    biu_ptr biu_int_mod(runtime_ctx *ctx, biu_ptr a, biu_ptr b);

    // 按位取反 / 与 / 或 / 异或：无限二进制补码语义（~x = -x-1）。
    biu_ptr biu_int_bit_not(runtime_ctx *ctx, biu_ptr a);
    biu_ptr biu_int_bit_and(runtime_ctx *ctx, biu_ptr a, biu_ptr b);
    biu_ptr biu_int_bit_or(runtime_ctx *ctx, biu_ptr a, biu_ptr b);
    biu_ptr biu_int_bit_xor(runtime_ctx *ctx, biu_ptr a, biu_ptr b);

    // 左 / 右移：count 须为合法非负 Int。
    //   左移：a × 2^count，保留符号；结果 limb 数超出 INT32_MAX / 分配溢出 → 错误。
    //   右移：算术右移（负数向负无穷取整）；超过位宽时饱和（非负 0 / 负 -1）。
    // 负计数 → 置错 + NULL；0 计数返回输入的新副本。
    biu_ptr biu_int_shl(runtime_ctx *ctx, biu_ptr a, biu_ptr count);
    biu_ptr biu_int_shr(runtime_ctx *ctx, biu_ptr a, biu_ptr count);

    // 32 位哈希（docs/runtime/bigint.md Hash 协议）：成功把 [0, 2^32) 写入 *out 并返回
    // true；a 非 Int / 载荷非法 / 编码长度超过 murmur 的 int 上限 / out == NULL → 置错并
    // 返回 false。编码 = 1 字节符号码（0 零 / 1 正 / 2 负）+ |size| 个 limb 的小端字节。
    bool biu_int_hash32(runtime_ctx *ctx, biu_ptr a, uint32_t *out);

    // builtin.Int class 的成员预填充函数安装（builtin 模块 init 时调用）：
    // 把 class body[BIU_CLASS_AST_FIELD] 置为一个内建函数对象，使
    // biu_new(ctx, builtin.Int, ...) 的实例 $impl 恒为零值载荷（Int() = 0）。
    //   intClass        builtin.Int class 对象
    //   funcMetatype    builtin.Func（函数描述对象的 type）
    void biu_int_install_prefill(GCState *state, biu_object *intClass, biu_object *funcMetatype);

    // builtin.Int class 的 __op_table 装配（builtin 模块 init 时、closure 挂接后调用）：
    // 构造一个共享的无名 Self type_var + 14 个原生运算符实现（Neg / BitNot / Mul / Div /
    // Mod / Add / Sub / ShiftLeft / ShiftRight / BitAnd / BitXor / BitOr / Compare / Hash），
    // 一次性写入 class body[BIU_CLASS_OP_TABLE_FIELD]（17 槽；Index / LogicNot / Convert 保持 NULL）。
    // 每个条目为 (Self, Self, fn) 或 (Self, None, fn)；函数对象的参数 / 返回约束为 Self、
    // Self 上下文槽 = intClass，使 biu_call 把操作数与结果校验为 builtin.Int。
    //   intClass           builtin.Int class 对象
    //   funcMetatype       builtin.Func（函数描述对象的 type）
    //   typeVarMetatype    builtin.TypeVar（Self type_var 的 type）
    // 失败（任一分配失败）→ 保持 body[6] 为 NULL 并释放已建对象（运算符退化为分派报错）。
    void biu_int_install_ops(GCState *state, biu_object *intClass, biu_object *funcMetatype,
                             biu_object *typeVarMetatype);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_BIGINT_H
