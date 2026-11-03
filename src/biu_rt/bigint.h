#ifndef BIU_RT_BIGINT_H
#define BIU_RT_BIGINT_H

// builtin.Int —— 基础大整数类型（docs/runtime/bigint.md）。
//
// 定位：mobius 的基础整数类型之一，是一个**正常的 class**（唯一成员 `$impl`）；
// `$impl` 成员的值是一个 biu_bytes，其内容即「符号 + 幅值」的大整数实现数值。
// limb 类型直接采用 GMP 的 mp_limb_t（载荷布局与 mpz_t 对齐，见下），后续运行时
// 算术将由 libgmp 的 mpn（low-level）接口实现；本轮只提供**表示与构造**。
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
// 不变量（biu_int_impl_of 逐项校验，不符 → ctx->error）：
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
// ---- 本轮范围 ----
// 含：类型对象识别、载荷视图、构造（limb 数组 / u64 / i64 / **十进制数字串**）与
// biu_new 零值预填充。**不含任何算术**（cmp / add / sub / mul / div / 移位 / 位运算）
// 与十进制**输出**；这些与 builtin.Int 的 __op_table 填充一并留下一轮，届时基于 mpn
// 实现（mpn_cmp / mpn_add / mpn_sub / mpn_mul / mpn_get_str）。
//
// ---- 错误与 GC 纪律（与 ops.h §4 同一惯例）----
//   - 入口不清 ctx->error；失败置静态哨兵并返回 NULL/false；
//     biu_int_class / biu_int_is 为纯查询，不置错。
//   - 返回的 Int 与 biu_new 一致：构造期 pin=true，挂接完成后 unpin 再返回；
//     调用方须在下次分配前让其可达（挂接到 pin 根）。
//   - 入参须由调用方在调用期间保持可达（本组函数不 pin/恢复入参的 GC 状态）。
//   - 失败出口逐一 unpin 已建未挂接的 pin 对象。

#include <gmp.h>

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
        int32_t size;     // 带符号 limb 数（同 mpz_t._mp_size）
        mp_limb_t limbs[]; // |size| 个 limb，小端
    } biu_int_impl;

    // builtin.Int 类型对象（经 ctx->builtins 的 closure 变量环境按名解析 "Int"）。
    // 未注册 / 变量缺失 / 不是 class → NULL（纯查询，不置错）。
    biu_ptr biu_int_class(runtime_ctx *ctx);

    // obj 是否为 builtin.Int 的实例（普通对象、extendType == 0、
    // biu_class_of(obj->type) == builtin.Int）。纯查询，不置错。
    bool biu_int_is(runtime_ctx *ctx, biu_ptr obj);

    // 校验并返回 obj 的 $impl 载荷视图；任一不变量不符 → 置 ctx->error 并返回 NULL。
    const biu_int_impl *biu_int_impl_of(runtime_ctx *ctx, biu_ptr obj);

    // 由「符号 × 幅值」构造 builtin.Int 实例（规范化副本）。
    //   sign   >0 正、<0 负；幅值为 0 时结果恒为规范零（size = 0）
    //   limbs  幅值 limb 数组（n == 0 时可为 NULL）
    //   n      limb 个数（分配容量 = n；须 <= INT32_MAX）
    // 失败（NULL ctx / builtin 未注册 / n 越界 / limbs 为 NULL 且 n > 0 / 分配失败）
    // → 置 ctx->error 并返回 NULL。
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
    // INT32_MAX、builtin 未注册、分配失败）→ 置 ctx->error 并返回 NULL。
    biu_ptr biu_int_from_decimal(runtime_ctx *ctx, const char *digits, size_t len);

    // builtin.Int class 的成员预填充函数安装（builtin 模块 init 时调用）：
    // 把 class body[BIU_CLASS_AST_FIELD] 置为一个内建函数对象，使
    // biu_new(ctx, builtin.Int, ...) 的实例 $impl 恒为零值载荷（Int() = 0）。
    //   intClass        builtin.Int class 对象
    //   funcMetatype    builtin.Func（函数描述对象的 type）
    void biu_int_install_prefill(GCState *state, biu_object *intClass, biu_object *funcMetatype);

#ifdef __cplusplus
}
#endif

#endif // BIU_RT_BIGINT_H
