# builtin.Int（大整数）参考

> 状态：类型对象、`$impl` 载荷、构造原语（含**任意精度十进制解析** `biu_int_from_decimal`）、`biu_new` 零值预填充、**全部数值运算符**（比较 / 取负 / 加 / 减 / 乘 / 除 / 取余 / 位运算 / 移位 / 32 位 Hash）与 **`__op_table` 装配**均已实现；十进制**输出**仍留空（§9）。
> 实现位置：`src/biu_rt/bigint.h`（载荷结构与 C API 契约主文档）、`src/biu_rt/bigint.c`（构造 + mpn 算术 + 运算符装配）、`src/biu_rt/builtin.c`（class 构造、closure 变量与 `biu_int_install_ops` 调用）。
> 一般对象布局见 [builtin.md](../builtin.md) §2；类型系统对象见 [type_sys.md](../type_sys.md)；函数对象 / 函数描述对象见 [layout.md](layout.md) §5.1 与 [type_sys.md](../type_sys.md) §2；GC 见 [gc.md](gc.md)。

---

## 1. 定位与范围

`builtin.Int` 是 mobius 的**基础整数类型之一**，提供任意精度整数（大整数）能力：

- 它是一个**正常的 `class`**：`extendType = BIU_CLASS_EXTEND_TYPE`、`type` → `builtin.Class`，有且仅有**一个成员 `$impl`**（class 成员索引表恰 1 项）。
- 具体数值存放在 `$impl` 的 **`biu_bytes`** 里：载荷 = 带符号 limb 数头部 + 内联 `mp_limb_t` 数组（符号 + 幅值，§3）。
- limb 类型直接使用 **libgmp 的 `mp_limb_t`**，载荷布局与 `mpz_t` 对齐（§3.1）；GMP 用于表示层复制 / 清零、十进制解析与全部数值算术（`mpn` 低层接口，§8）——**不调用 `mpz_*` 高层接口**。

交付状态：

| 项 | 状态 |
|---|---|
| `builtin.Int` class 对象 + 成员索引 `$impl` + closure 变量 `Int` | 已实现 |
| `$impl` 载荷格式与校验（`biu_int_impl_of`） | 已实现 |
| 构造：`biu_int_new` / `biu_int_from_u64` / `biu_int_from_i64` | 已实现 |
| 构造：`biu_int_from_decimal`（十进制数字串 → 任意精度，大整数字面量的落地原语） | 已实现 |
| `biu_new(builtin.Int)` 零值预填充（`Int()` = 0） | 已实现 |
| 比较 / 取负 / 加 / 减 / 乘 / 除 / 取余（§4.2 / §4.3） | 已实现（mpn；除法截断向零） |
| 位运算 / 移位（§4.4） | 已实现（无限二进制补码 / 算术右移） |
| Hash（§4.5） | 已实现（非负 32 位 Int 协议） |
| `__op_table`（14 个原生运算符实现 + Convert→Float，§2.1） | 已实现 |
| 十进制**输出** / `to_i64` | **未实现**（§9） |
| `Index` / `LogicNot` 重载 | 未实现（非目标，§9） |

---

## 2. 类型对象定义

`biu_module$init$builtin`（[builtin.md](../builtin.md) §5.1）构造 `builtin.Int` 并放入 closure 变量环境：

| 项 | 值 |
|---|---|
| 对象形态 | `biu_object`（普通 class 对象） |
| `extendType` | `BIU_CLASS_EXTEND_TYPE` |
| `type` | `builtin.Class` |
| `body[0]`（`__name`） | `biu_bytes`「builtin.Int」 |
| `body[3]`（`__member_index`） | `biu_tuple`，长度 `1 × BIU_MEMBER_INDEX_STRIDE`：唯一成员 `("$impl", NULL)`（约束槽 NULL = 无约束） |
| `body[5]`（`__ast`，成员预填充函数） | 内建函数对象（§6）；`biu_new` 直调，写入零值 `$impl` |
| `body[6]`（`__op_table`） | `biu_tuple`，长度 `BIU_OP_COUNT`（17）：14 个原生条目（算术 6 + 位运算 6 + `Compare` + `Hash`）+ `Convert`→`Float` 条目；`Index` / `LogicNot` 为 NULL；见 §2.1 / [float.md](float.md) §4.1 |
| closure 变量 | `Int`（第 16 个模块变量，追加于 `Operator` 之后） |

**实例**是普通对象：`extendType == 0`、`type` → `builtin.Int`、容量 1、`body[0]`（`$impl`）= `biu_bytes`。

`$impl` 名称以 `$` 开头：`IdentifierRE` 要求字母 / 下划线开头，故语言源码**无法书写** `.` + `$impl`（内部成员）；仅运行时 C API 与 `biu_get`（C 侧按名）可见。

### 2.1 `__op_table` 装配（`biu_int_install_ops`）

`biu_module$init$builtin` 在 closure 挂接之后调用 `biu_int_install_ops(state, intType, funcType, typeVarType)`（此时 `intType` 经 module closure 可达）：

- **共享 Self**：一个无名 `type_var`（`extendType = BIU_TYPE_VAR_EXTEND_TYPE`、`type → builtin.TypeVar`、name 槽 NULL），作为全部条目的操作数 / 返回约束。
- **14 个原生函数对象 + 1 个 Convert 函数对象**：描述对象 6 槽（`body[0]` 名称 `builtin.Int.<lowerCamelCase>`——短名首字母小写，如 `builtin.Int.neg` / `builtin.Int.bitNot` / `builtin.Int.shiftLeft` / `builtin.Int.compare` / `builtin.Int.convert`，这些是函数描述名而非 class 成员名；`body[3]` = `biu_native`、原生条目 `body[4]` 返回约束 = Self、Convert 条目返回约束 = Float、`body[5]` 参数描述表 = arity 个 `(left/right/value, Self, NULL)`）；函数对象 2 槽（`body[0]` self = NULL、**`body[1]` Self 上下文 = `intClass`**）。实现是 `bigint.c` 的 `static BIU_FN` 薄包装：校验实参元组槽数后调用对应数值原语。
- **表**：长度 `BIU_OP_COUNT` 的 `biu_tuple`；每个已重载槽为 `(Self, Self, fn)`（二元）或 `(Self, None, fn)`（一元）；`Convert` 槽为 `(Float, None, fn)`（目标类型在左槽，[float.md](float.md) §4.1）；`Index` / `LogicNot` 保持 NULL。

构造期对象一律 `pin=true`，逐层挂接后 unpin；全部成功后**一次性**写 class `body[6]`，任一分配失败则保持 NULL（运算符退化为分派报错，不阻塞 builtin 初始化）。结构不变量由 `biu_op_table_check` 在测试中校验。

`Self` 上下文槽使 `biu_call` 步骤 3.1 把参数 / 返回约束的 `Self` 解析为 `builtin.Int`，从而在调用协议层校验操作数与结果（[type_sys.md](../type_sys.md) §5.2.2）。分派走既有 `biu_call_op_at` / `biu_call_op`；六个比较符经 `biu_compare`（[grammar/exp.md](../grammar/exp.md) §5.2）。

测试：`Int.ClassObject`（17 槽 / 15 个非 NULL / Self / 函数对象 Self 上下文 / Convert 指向 Float）、`Int.OpFunctionNames`（15 个完整函数描述名）、`Int.OpDispatch`、`Int.CompareProtocol`、`Int.OpErrors`、`Int.OpsSurviveGC`。

---

## 3. `$impl` 载荷格式

载荷位于 `biu_bytes.value` 起始处（`bigint.h`）：

```c
typedef struct biu_int_impl
{
    int32_t    size;    // 带符号 limb 数（同 mpz_t._mp_size）：>0 正、<0 负、0 = 零
    mp_limb_t  limbs[]; // |size| 个 limb，小端（最低有效 limb 在前）
} biu_int_impl;
```

数值 = `sign(size) × Σ limbs[i]·(2^GMP_LIMB_BITS)^i`。

### 3.1 与 `mpz_t` 的对应

| `mpz_t` | 本设计 | 说明 |
|---|---|---|
| `_mp_size`（带符号 limb 数） | `size`（`int32_t`） | 同义：符号 + 有效 limb 数 |
| `_mp_d`（limb 指针） | `limbs[]` | 不另分配：内联在同一个 `biu_bytes` 尾部 |
| `_mp_alloc`（容量） | 不单独存 | `capacity = (bytes.size − sizeof(biu_int_impl)) / sizeof(mp_limb_t)` |

仅借 `mpz_t` 的**布局/语义**（带符号计数、小端 limb 数组），不使用 `mpz_*` 高层接口；算术走 `mpn`（§8）。

### 3.2 不变量（`biu_int_impl_of` 逐项校验）

1. `bytes.size >= sizeof(biu_int_impl)` 且 `(bytes.size − sizeof(biu_int_impl))` 是 `sizeof(mp_limb_t)` 的整数倍；
2. `capacity <= INT32_MAX`、`|size| <= capacity`、`size != INT32_MIN`；
3. `size == 0` ⟺ 零值（无 limb）；`size > 0` → `limbs[size−1] != 0`，`size < 0` → `limbs[−size−1] != 0`（**无高位冗余 limb**）；
4. 容量可大于 `|size|`：构造时按调用方给出的 limb 数分配，规范化只改 `size`（不搬移、不缩容）；
5. 零的唯一表示是 `size == 0`（不存在 `-0`）。

任一不符 → `ctx->error` 置静态哨兵并返回 NULL。

> **比较协议消费的正是 `size` 的符号**：`builtin.Int` 的数值符号 = `sign(size)`，因此「`Compare` 结果 → 六个比较运算符」的推导（ops 的 `biu_compare`，见 [runtime.md](runtime.md) §2 / `src/biu_rt/ops.h` §6）**不需要任何大整数算术**——只要结果实例的载荷合法，`size > 0 / == 0 / < 0` 即「大于 / 等于 / 小于」。

### 3.3 对齐与 limb 宽度

- `sizeof(biu_int_impl)` 与 `offsetof(biu_bytes, value)`（本机 16）都是 `_Alignof(mp_limb_t)` 的整数倍；`createGCBytes` 按 `PTR_ALIGNMENT = sizeof(uintptr_t)` 对齐分配 ⇒ `limbs` 天然满足 `mp_limb_t` 对齐。`bigint.c` 以 `_Static_assert` 固化，并在读取侧再做一次地址检查。
- limb 宽度跟随宿主 GMP（`GMP_LIMB_BITS`，本机 64）；载荷**只作本运行期内表示**，无序列化 / 跨架构契约。

---

## 4. C API（`src/biu_rt/bigint.h`）

| 函数 | 契约 |
|---|---|
| `biu_ptr biu_int_class(runtime_ctx *ctx)` | 经 `ctx->builtins` 的 closure 按名解析 `Int`；未注册 / 非 class → NULL（纯查询，不置错） |
| `bool biu_int_is(runtime_ctx *ctx, biu_ptr obj)` | obj 是否为 `builtin.Int` 实例（普通对象、`extendType == 0`、`biu_class_of(obj->type) == builtin.Int`）；纯查询 |
| `const biu_int_impl *biu_int_impl_of(runtime_ctx *ctx, biu_ptr obj)` | 校验并返回载荷视图；任一不变量 / 类型不符 → 置错 + NULL |
| `biu_ptr biu_int_new(runtime_ctx *ctx, int sign, const mp_limb_t *limbs, size_t n)` | 由符号 × 幅值构造（规范化副本）：裁剪高位零 limb、零归 `size = 0`；容量 = n；`n > INT32_MAX` / `limbs == NULL && n > 0` / builtin 未注册 / 分配失败 → 置错 + NULL |
| `biu_ptr biu_int_from_u64(runtime_ctx *ctx, uint64_t v)` | 按 `GMP_LIMB_BITS` 切分为若干 limb 后转 `biu_int_new` |
| `biu_ptr biu_int_from_i64(runtime_ctx *ctx, int64_t v)` | 负数取幅值（`INT64_MIN` 安全：先 `+1` 取负再补 1）后转 `biu_int_new` |
| `biu_ptr biu_int_compare(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 返回 `-1` / `0` / `1` 的新 Int（左小于 / 等于 / 大于右）；先比符号与 `\|size\|`，等长用 `mpn_cmp`；非 Int / 非法载荷 → 置错 + NULL |
| `biu_ptr biu_int_neg(runtime_ctx *ctx, biu_ptr a)` | 取负：零保持零，非零翻转符号、幅值不变 |
| `biu_ptr biu_int_add(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 精确加法：同号 `mpn_add`（容量 `max+1`），异号先比幅值再 `mpn_sub`；失败 → 置错 + NULL |
| `biu_ptr biu_int_sub(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 精确减法（`a + (-b)` 的符号组合，无中间实例）；失败 → 置错 + NULL |
| `biu_ptr biu_int_mul(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 精确乘法：容量 `nA+nB`；单 limb 因子走 `mpn_mul_1`，否则 `mpn_mul`；任一为零 → 规范零 |
| `biu_ptr biu_int_div(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 截断向零的商（`7 / -2 = -3`）；除数为零 → 置错 + NULL |
| `biu_ptr biu_int_mod(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 截断除法的余数（符号随被除数，`7 % -2 = 1`）；除数为零 → 置错 + NULL |
| `biu_ptr biu_int_bit_not(runtime_ctx *ctx, biu_ptr a)` | 无限补码取反（`~x = -x-1`）：`~0 = -1`、`~(-1) = 0` |
| `biu_ptr biu_int_bit_and(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 无限补码按位与（`n = max(\|a\|,\|b\|)+1` limb 转换） |
| `biu_ptr biu_int_bit_or(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 无限补码按位或（同上转换） |
| `biu_ptr biu_int_bit_xor(runtime_ctx *ctx, biu_ptr a, biu_ptr b)` | 无限补码按位异或（同上转换） |
| `biu_ptr biu_int_shl(runtime_ctx *ctx, biu_ptr a, biu_ptr count)` | 左移 `a × 2^count`（保留符号）；负计数 / 结果超 limb 上限 → 置错 + NULL |
| `biu_ptr biu_int_shr(runtime_ctx *ctx, biu_ptr a, biu_ptr count)` | 算术右移（负数向负无穷取整）；超位宽饱和为 0 / -1；负计数 → 置错 + NULL |
| `bool biu_int_hash32(runtime_ctx *ctx, biu_ptr a, uint32_t *out)` | 规范编码 + `MurmurHash3_x86_32(..., 0)`，写 `[0, 2^32)` 到 `*out`；失败 → `false` + 置错 |
| `void biu_int_install_prefill(GCState *state, biu_object *intClass, biu_object *funcMetatype)` | 安装 class `body[5]` 的成员预填充函数对象（§6）；builtin init 时调用 |
| `void biu_int_install_ops(GCState *state, biu_object *intClass, biu_object *funcMetatype, biu_object *typeVarMetatype)` | 装配 class `body[6]` 的 14 个原生运算符实现（§2.1）；builtin init 时、closure 挂接后调用 |
| `void biu_int_install_convert(GCState *state, biu_object *intClass, biu_object *floatClass, biu_object *funcMetatype, biu_object *typeVarMetatype)` | 追加 Convert→Float 条目（声明于 `flt.h`；必须在 `biu_int_install_ops` 之后调用） |

### 4.1 错误与 GC 纪律（与 `ops.h` §4 同一惯例）

- 入口**不清** `ctx->error`；失败置静态哨兵并返回 NULL / `false`。`biu_int_class` / `biu_int_is` 为纯查询，不置错。
- 返回的 Int 与 `biu_new` 一致：构造期 `pin = true`，挂接完成后 `unpinGCItem` 再返回——**调用方须在下次分配前让其可达**（挂接到 pin 根）。
- 入参须由调用方在调用期间保持可达（本组函数不 pin / 恢复入参的 GC 状态）。
- 失败出口逐一 unpin 已建未挂接的 pin 对象。

### 4.2 比较、取负、加、减语义

- **数值符号 = `size` 的符号**（§3.2）：比较先比符号，异号直接定序；同号再比 `|size|`，等长用 `mpn_cmp`（载荷已规范化，无前导零 limb）。
- **取负**只翻转符号、不改幅值；零的唯一表示仍是 `size = 0`。
- **加 / 减**：同号 `mpn_add`，结果可能多一个 limb（进位）；异号先比幅值，以大幅值减小幅值，符号取大幅值一方；幅值相等 → 规范零。`Sub` 是同一实现的「取反 b 符号」分支，不分配中间实例。
- 所有结果经 `biu_int_new` 规范化并返回**新实例**；输入只读。失败（非 Int / 非法载荷 / 容量超 `INT32_MAX` / 字节数溢出 / OOM）→ 置错 + NULL。
- 测试：`test/int_test.cpp` 的 `Int.CompareApi` / `Int.Neg` / `Int.AddSub`，以 `mpz_cmp`、符号翻转、`mpz_add` / `mpz_sub` 为 oracle。

### 4.3 乘法、除法与取余

- **乘法**：任一操作数为零 → 规范零；否则容量 `nA+nB`，单 limb 因子走 `mpn_mul_1`（乘积写 `an+1` limb），多 limb 走 `mpn_mul`；符号 = 两 `size` 符号之积。容量 / 字节数溢出 → 置错。
- **除法 / 取余 = 截断向零**：对 `|a| ≥ |b|` 用 `mpn_tdiv_qr` 得 `q0 = |a| / |b|`、`r0 = |a| mod |b|`；商符号 = `sign(a)·sign(b)`，余数符号随 `a`，`r0 == 0` → 规范零。
- **GMP 归一化前提**：除数最高位必须为 1。实现先左移 `clz(dp[dn-1])` 位（商容量按归一化后被除数的有效长度计算、余数容量 `dn`、`qxn = 0`），算完把余数右移同位并裁剪；`|a| < |b|` / `|b| == 1` / `|a| == |b|` / `a == 0` 短路（不分配大临时数组）。
- **临时缓冲**：`dp` / `np` / `qp` / `rp` / `rden` 全部 `malloc`（不进 GC 堆），成功与失败出口都 `free`。`Div` / `Mod` 共用一个内部 `divmod`；商在余数构造期间临时 pin，公开入口只返回一个结果，另一个不可达交 GC。
- 除数为零 → 置错 + NULL；非 Int / 非法载荷 / OOM 同上。
- 测试：`Int.Mul` / `Int.DivMod` / `Int.DivModErrors`，对照 `mpz_mul` / `mpz_tdiv_q` / `mpz_tdiv_r`，并断言 `a == (a/b)*b + a%b`、`|a%b| < |b|`。

### 4.4 位运算与移位

- **无限二进制补码**：`BitAnd` / `BitOr` / `BitXor` 取 `N = max(|a|,|b|) + 1` limb；非负值零扩展，负值整体取反加一得到补码；逐 limb 运算后按最高位判符号，负结果再取反加一还原幅值。多出的 1 limb 用于容纳符号位（否则最高位为 1 的正数会被误判为负）。结果交 `biu_int_new` 规范化。
- **BitNot** 走 `~x = -x-1` 的公式：非负 → 幅值加一、符号取负；负 → 幅值减一、符号为正（`|x| == 1` → 零）。
- **移位计数**：必须是合法非负 `builtin.Int`；负计数 → 置错 + NULL。超出 64 位可表示范围的计数归为 `huge`：左移报错（`0` 除外，短路为准零），右移饱和（非负 0 / 负 -1）。
- **左移**：`capacity = |a| + count/GMP_LIMB_BITS + 1`；先检查 `capacity <= INT32_MAX` 与字节数不溢出，再用 `mpn_lshift` 写入位偏移；符号不变。超出可表示上限 → 置错。
- **右移**：算术右移。`count >= |a|·GMP_LIMB_BITS` 时饱和；否则非负值 `mpn_rshift` 幅值；负值按 `-ceil(|a| / 2^n) = -(((|a|-1) >> n) + 1)` 计算（先减一、右移、加一）。零计数返回输入的新副本。
- 测试：`Int.BitNot` / `Int.Bitwise` / `Int.Shift`，对照 `mpz_com` / `mpz_and` / `mpz_ior` / `mpz_xor` / `mpz_mul_2exp`，覆盖负数、多 limb、饱和与错误路径。

### 4.5 Hash 协议（非负 32 位 Int）

- `biu_int_hash32` 把 Int 的数学值编码为字节序列：1 字节符号码（0 = 零 / 1 = 正 / 2 = 负）+ `|size|` 个 limb 的**小端字节**（逐 limb 按字节位移写出，不依赖宿主字节序）。编码不包含 `$impl` 容量、实例地址或 GC 状态。
- 用 `MurmurHash3_x86_32(buf, len, 0)`（固定 seed 0）得到 32 位哈希；`len` 超过 murmur 的 `int` 上限 → 置错 + `false`。
- **协议**：`Hash` 运算符被显式分派时返回 `[0, 2^32)` 的非负 `builtin.Int`（`biu_int_from_u64(h)`）。数学值相等 ⇒ 哈希相等（与容量 / 实例身份 / GC 周期无关）；同一数值重复分派稳定。哈希允许碰撞，不承诺唯一性；**无跨架构契约**（limb 宽度随 GMP 配置变化）。
- 消费方接线（`hash_map` 以 Int 为键，取 Hash 结果低 32 位作桶哈希）留后续，不在本轮。
- 测试：`Int.Hash` / `Int.HashStable`（范围、等值一致性、容量无关、两轮 GC 后稳定、符号参与编码、错误路径）。

---

## 5. 构造流程（`biu_int_new`）

1. 校验 `ctx` / `state` / `n` / `limbs`，解析 `builtin.Int` class；
2. 规范化幅值：从尾部裁剪零 limb 得 `mag`；`mag == 0` → `size = 0`，否则 `size = ±mag`；
3. `createGCBytes(pin=true, sizeof(biu_int_impl) + n*sizeof(mp_limb_t))` → 写 `size` 头 → `mpn_copyi` 复制 `mag` 个 limb → `mpn_zero` 清零剩余容量；
4. `createGCObject(pin=true, type = builtin.Int, size = 1)` → `body[0] = $impl` 载荷；
5. 解除 pin（载荷经实例 body 槽可达），返回实例。

---

## 6. `biu_new` 零值预填充（`Int()` = 0）

class `body[5]`（`BIU_CLASS_AST_FIELD`，成员预填充函数）装一个内建函数对象（描述对象 6 槽：名称 `builtin.Int.__prefill`、`body[3]` = `biu_native` 指向预填充函数、无 spec_desc / arg_desc；函数对象容量 `BIU_FUNC_OBJ_SIZE`、self / Self 上下文两槽均空）。

> **返回约束（`body[4]`）留 NULL 是正确的**：预填充函数的成功路径**恒返回 NULL**
> （零值预填充，见下），而 `body[4] == NULL` 对可调用描述对象的语义正是「严格
> `builtin.None`」（[call.md](call.md) §4.2.1）。该函数由 `biu_new` 直调、不经 `biu_call`
> 的参数装配，故这一点同时与调用协议的返回值校验一致。

`biu_new(ctx, builtin.Int, args, kwargs)` 在调用 `__init__` 之前经 `biu_run_prefill` 直调该函数（[type_sys.md](../type_sys.md) §5.5），预填充函数：

- 从 `args[1]`（实例化用成员索引表）按名 `"$impl"` 定位槽位（不硬编码 0，兼容未来索引表重排）；
- 写入零值载荷（`biu_bytes`，长度 `sizeof(biu_int_impl)`，`size = 0`）。

因此 `biu_new(builtin.Int)` 的实例恒为**合法零值**（`Int()` = 0）；`builtin.Int` 的成员索引表无 `__init__`，不会再有后续初始化。

> 说明：预填充函数是 builtin class 的实现细节（`body[5]`），不属语言层可见成员。

---

## 7. 构建与 GMP 接入

`CMakeLists.txt`：

```cmake
find_path(GMP_INCLUDE_DIR gmp.h HINTS /usr/include/${CMAKE_LIBRARY_ARCHITECTURE})
find_library(GMP_LIBRARY NAMES gmp)
# 缺失 → FATAL_ERROR
target_include_directories(biu_rt PRIVATE ... ${GMP_INCLUDE_DIR})
target_link_libraries(biu_rt PRIVATE mimalloc atomic ${GMP_LIBRARY})
```

`biu_rt` 源列表含 `src/biu_rt/bigint.c`（以及 `murmur/MurmurHash3.c`）；`unit_test` 同样获得 `GMP_INCLUDE_DIR` 与 `${GMP_LIBRARY}`（测试用 `mpz_t` 作算术 oracle，§10）。产物 `libbiu_rt.so` 的 `NEEDED` 含 `libgmp.so.10`。

数值层使用 `mpn_cmp` / `mpn_add` / `mpn_sub` / `mpn_mul` / `mpn_mul_1` / `mpn_tdiv_qr` / `mpn_lshift` / `mpn_rshift` / `mpn_add_1` / `mpn_sub_1` / `mpn_copyi` / `mpn_zero`（§8）。比较协议（`Compare` 结果→六比较符）由 ops 的 `biu_compare` 承接，它只读载荷 `size` 的符号（§3.2 末）。

---

## 8. 已实现的 `mpn` 基线

| 运算 | mpn / 其他接口 | 说明 |
|---|---|---|
| 幅值比较 | `mpn_cmp`（等长前提） | 先比 `\|size\|`（已规范化），再 `mpn_cmp`；符号相反直接按 `size` 符号 |
| 取负 | `mpn_copyi` + 改符号 | 零保持 `size = 0` |
| 加 / 减 | `mpn_add` / `mpn_sub` | 同号相加（容量 `max+1`，只传实际长度，避免未写的高位）；异号取幅值大者减小者（容量 `max`）；减出零 → `size = 0` |
| 乘 | `mpn_mul` / `mpn_mul_1` | 容量 `nA+nB`，单 limb 因子走 `mpn_mul_1`；符号 = 两 `size` 符号之积；任一为零短路 |
| 除 / 余 | `mpn_lshift` / `mpn_tdiv_qr` / `mpn_rshift` | 除数左移 `clz` 位归一化 → `mpn_tdiv_qr`（`qxn = 0`，商容量按归一化后被除数有效长度）→ 余数右移还原；截断向零符号修正；短路径见 §4.3 |
| 位运算 | 补码转换 + 逐 limb 运算 | `N = max(\|a\|,\|b\|)+1` limb；`BitNot` 走 `~x = -x-1` |
| 移位 | `mpn_lshift` / `mpn_rshift` / `mpn_add_1` | 左移容量检查；负数右移按 `-(((|a|-1) >> n) + 1)` |
| Hash | `MurmurHash3_x86_32` | 规范编码 = 符号码 + 小端 limb 字节，固定 seed 0（§4.5） |
| 十进制输入 | `mpn_mul_1` / `mpn_add_1` | `biu_int_from_decimal` 的逐位 `value*10 + digit` |
| 十进制**输出** | `mpn_get_str`（待实现） | 临时工作区用 `malloc`（不进 GC 堆） |

载荷格式与 C API 在接入算术前后保持不变；临时 limb 缓冲一律 `malloc`、不进 GC 堆。

---

## 9. 非目标

- 十进制**输出** / 字符串转换（`to_decimal` / `to_i64`）——输入方向（`from_decimal`）已实现；
- `Index` / `LogicNot` 的运算符重载（`__op_table` 对应槽保持 NULL）；
- `hash_map` 以 Int 为键的接线（Hash 协议已定义，消费方留后续）；
- `builtin.Range` 与语言级显式构造的其它转换（`Int()` 已可用；`builtin.Str` 已实现，见 [string.md](string.md)）；
- 载荷序列化 / 跨架构契约、跨 limb 宽度兼容、跨架构哈希稳定性；
- 实例可变性 / 别名优化 / 小整数缓存；`$impl` 的写保护元数据（`ops` 仍可写）；
- `builtin.Int` 子类的运算符语义（分派的 `Self` 会接受子类实例，但数值原语按精确类校验 → 置错）。

---

## 10. 测试基准

`test/int_test.cpp`（Catch2，`[int]`，25 用例，oracle 本文档；测试用 `mpz_t` 作算术 oracle）：

| 用例 | 覆盖 |
|---|---|
| `Int.ClassObject` | class 形态、成员索引 `$impl`、`__op_table` 结构（17 槽 / 15 个非 NULL / `(Self, …)` / 函数对象 Self 上下文 / Convert→Float / `biu_op_table_check`）、闭包变量 `Int`、预填充函数已装 |
| `Int.OpFunctionNames` | 15 个完整函数描述名（`builtin.Int.neg` … `builtin.Int.hash`、`builtin.Int.convert`）、Index / LogicNot 槽位为 NULL |
| `Int.PayloadLayout` | 零值仅头部、单 limb、`UINT64_MAX` 切分、多 limb 布局与载荷长度 |
| `Int.FromI64` | `-1`（size = −1）、`INT64_MIN`、零归一 |
| `Int.FromDecimal` | 零 / 前导零 / `2^64` / 30 位大数 / 非法入参 |
| `Int.CompareApi` | 零 / 异号 / 多 limb / 等值不同容量 / 非 Int 错误（`mpz_cmp`） |
| `Int.Neg` | 零 / 单 limb / 多 limb / `INT64_MIN` 幅值，输入不变、新实例 |
| `Int.AddSub` | 跨 limb 进位 / 借位链、异号相消为零、负数相加、加零（`mpz_add` / `mpz_sub`） |
| `Int.Mul` | 零短路、单 limb、`(2^64-1)^2`、多 limb、双负数（`mpz_mul`） |
| `Int.DivMod` | 截断矩阵（`7/-2` 等）、多 limb 归一化边界、恒等式、`\|r\|<\|b\|`（`mpz_tdiv_q` / `r`） |
| `Int.DivModErrors` | 除零 / 非 Int / 操作数不变 / 失败后合法运算 / NULL ctx |
| `Int.BitNot` | 恒等式与多 limb 负值（`mpz_com`） |
| `Int.Bitwise` | 正 / 负 / 多 limb 的 `&` / `\|` / `^`，`-1 & 3 == 3`（`mpz_and/ior/xor`） |
| `Int.Shift` | `1<<100`、`-8>>1`、饱和、零计数、负计数 / 超大计数的错误 |
| `Int.Hash` | 范围、等值 / 容量无关、符号参与、错误路径 |
| `Int.HashStable` | 两轮 GC 后 / 新实例的哈希稳定 |
| `Int.NewNormalization` | 高位零裁剪且容量保留、中间零 limb 不裁剪、符号 × 零 |
| `Int.NewErrors` | `limbs == NULL && n > 0`、`n > INT32_MAX`、builtin 未注册、NULL ctx |
| `Int.PayloadValidation` | 载荷过短 / 非 limb 整数倍 / size 超容量 / 最高位 limb 为 0 / `INT32_MIN` / `$impl` 非 bytes / 槽位缺失 / 非 Int 实例 |
| `Int.OpDispatch` | 14 个运算符经 `biu_call_op_at` / `biu_call_op` 分派，含一元与 Hash，结果对照 API 原生值 |
| `Int.CompareProtocol` | 六比较符经 `biu_compare` → `True`/`False`；六符号直接 `biu_call_op` 置错 |
| `Int.OpErrors` | Index / LogicNot 未重载、非 Int、arity 不符、除零 / 负移位，失败后恢复 |
| `Int.OpsSurviveGC` | 两轮 GC 后表 / 分派 / 比较 / Hash 行为与回收前一致 |
| `Int.BiuNewZero` | `biu_new(builtin.Int)` 经预填充得到零值实例（容量 1） |
| `Int.MemberAccess` | `biu_get(inst, "$impl")` == 实例 `body[0]` |
| `Int.GCSurvival` | 两周期收集后实例与载荷仍可读 |

另：`test/builtin_test.cpp` 保持 closure 20 变量、`checkedIndex(Int, {"$impl"})`、class 对象列表含 `Int`；`unit_test` 链接 `${GMP_LIBRARY}` 以使用 `mpz_t` oracle。

---

## 11. 交叉引用

| 内容 | 位置 |
|---|---|
| 载荷结构、C API 契约（头注释为契约主文档） | `src/biu_rt/bigint.h` |
| 实现（校验 / 构造 / mpn 算术 / 运算符装配） | `src/biu_rt/bigint.c` |
| `builtin.Int` class 构造与 closure 变量 | `src/biu_rt/builtin.c`（`biu_module$init$builtin`） |
| builtin 模块与对象总表 | [builtin.md](../builtin.md) §3 / §5 |
| 成员索引表 / class 布局 / `__op_table` | [type_sys.md](../type_sys.md) §5 |
| 成员预填充函数与 `biu_new` | [type_sys.md](../type_sys.md) §5.5 / §5.6 |
| 函数对象 / 函数描述对象布局 | [layout.md](layout.md) §5.1、[type_sys.md](../type_sys.md) §2 |
| `biu_bytes` / GC 标记 | [gc.md](gc.md) §2.2 / §3.4 |
| 运算符编号契约（`biu_op_pos` / `biu_op_index`） | `src/biu_rt/op_enum.h` |
| 运算符重载分派 / `Compare` 协议 | [type_sys.md](../type_sys.md) §5.2.2、[grammar/exp.md](../grammar/exp.md) §5、`src/biu_rt/ops.h` §6 |
| Hash 算法（MurmurHash3） | `src/biu_rt/murmur/`、[runtime/hash_map.md](hash_map.md) |
