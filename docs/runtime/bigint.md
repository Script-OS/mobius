# builtin.Int（大整数）参考

> 状态：类型对象、`$impl` 载荷、构造原语（含**任意精度十进制解析** `biu_int_from_decimal`）与 `biu_new` 零值预填充均已实现；**不含运行时算术**（运算符、比较实现、十进制输出留下一轮，见 §8）。
> 实现位置：`src/biu_rt/bigint.h`（载荷结构与 C API 契约主文档）、`src/biu_rt/bigint.c`、`src/biu_rt/builtin.c`（class 构造与 closure 变量）。
> 一般对象布局见 [builtin.md](../builtin.md) §2；类型系统对象见 [type_sys.md](../type_sys.md)；函数对象 / 函数描述对象见 [layout.md](layout.md) §5.1 与 [type_sys.md](../type_sys.md) §2；GC 见 [gc.md](gc.md)。

---

## 1. 定位与范围

`builtin.Int` 是 mobius 的**基础整数类型之一**，提供任意精度整数（大整数）能力：

- 它是一个**正常的 `class`**：`extendType = BIU_CLASS_EXTEND_TYPE`、`type` → `builtin.Class`，有且仅有**一个成员 `$impl`**（class 成员索引表恰 1 项）。
- 具体数值存放在 `$impl` 的 **`biu_bytes`** 里：载荷 = 带符号 limb 数头部 + 内联 `mp_limb_t` 数组（符号 + 幅值，§3）。
- limb 类型直接使用 **libgmp 的 `mp_limb_t`**，载荷布局与 `mpz_t` 对齐（§3.1）；GMP 目前用于表示层复制 / 清零（`mpn_copyi` / `mpn_zero`）与十进制解析的逐位累加（`mpn_mul_1` / `mpn_add_1`），**算术尚未实现**，下一轮由 `mpn` 低层接口承担（§8）。

本轮交付：

| 项 | 状态 |
|---|---|
| `builtin.Int` class 对象 + 成员索引 `$impl` + closure 变量 `Int` | 已实现 |
| `$impl` 载荷格式与校验（`biu_int_impl_of`） | 已实现 |
| 构造：`biu_int_new` / `biu_int_from_u64` / `biu_int_from_i64` | 已实现 |
| 构造：`biu_int_from_decimal`（十进制数字串 → 任意精度，大整数字面量的落地原语） | 已实现 |
| `biu_new(builtin.Int)` 零值预填充（`Int()` = 0） | 已实现 |
| 算术 / 比较实现 / 十进制**输出** / `__op_table` | **未实现**（§8） |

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
| `body[6]`（`__op_table`） | NULL（本轮无运算符重载） |
| closure 变量 | `Int`（第 16 个模块变量，追加于 `Operator` 之后） |

**实例**是普通对象：`extendType == 0`、`type` → `builtin.Int`、容量 1、`body[0]`（`$impl`）= `biu_bytes`。

`$impl` 名称以 `$` 开头：`IdentifierRE` 要求字母 / 下划线开头，故语言源码**无法书写** `.` + `$impl`（内部成员）；仅运行时 C API 与 `biu_get`（C 侧按名）可见。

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

仅借 `mpz_t` 的**布局/语义**（带符号计数、小端 limb 数组），不使用 `mpz_*` 高层接口；下一轮算术走 `mpn`（§8）。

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
| `void biu_int_install_prefill(GCState *state, biu_object *intClass, biu_object *funcMetatype)` | 安装 class `body[5]` 的成员预填充函数对象（§6）；builtin init 时调用 |

### 4.1 错误与 GC 纪律（与 `ops.h` §4 同一惯例）

- 入口**不清** `ctx->error`；失败置静态哨兵并返回 NULL / `false`。`biu_int_class` / `biu_int_is` 为纯查询，不置错。
- 返回的 Int 与 `biu_new` 一致：构造期 `pin = true`，挂接完成后 `unpinGCItem` 再返回——**调用方须在下次分配前让其可达**（挂接到 pin 根）。
- 入参须由调用方在调用期间保持可达（本组函数不 pin / 恢复入参的 GC 状态）。
- 失败出口逐一 unpin 已建未挂接的 pin 对象。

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

`biu_rt` 源列表含 `src/biu_rt/bigint.c`；`unit_test` 同样获得 `GMP_INCLUDE_DIR`（测试包含 `bigint.h`）。产物 `libbiu_rt.so` 的 `NEEDED` 含 `libgmp.so.10`。

目前只使用 `mpn_copyi` / `mpn_zero`（表示层复制 / 清零）与 `mpn_mul_1` / `mpn_add_1`（十进制解析的逐位 `value*10 + digit`，仍是构造而非算术运算），**不调用任何算术接口**。比较协议（`Compare` 结果→六比较符）已由 ops 的 `biu_compare` 实现，它只读载荷 `size` 的符号（§3.2 末），同样不依赖下面这些算术接口。

---

## 8. 下一轮：`mpn` 算术基线（本轮仅规格）

| 运算 | mpn 接口 | 说明 |
|---|---|---|
| 幅值比较 | `mpn_cmp`（等长前提） | 先比 `\|size\|`（已规范化），再 `mpn_cmp`；符号相反直接按 `size` 符号 |
| 加 / 减 | `mpn_add` / `mpn_sub` | 同号相加（容量 `max+1`）；异号取幅值大者减小者（容量 `max`）；减出零 → `size = 0` |
| 乘 | `mpn_mul` | 容量 `nA+nB`，结果符号 = 两 `size` 符号之积；任一为零短路 |
| 取负 / 绝对 | `mpn_copyi` + 改 `size` 符号 | 零保持 `size = 0` |
| 十进制**输出** | `mpn_get_str` | 临时工作区用 `malloc`（不进 GC 堆）；输入解析已实现（见 §1 / `biu_int_from_decimal`） |

载荷与 C API 已按上述约定设计，接入算术时**不需改动格式或已有接口**。

---

## 9. 非目标（本轮）

- 任何运行时算术：`cmp` / `add` / `sub` / `mul` / `neg` / `abs` / 除法取余 / 移位 / 位运算（注：语言层比较不再受此限制——`biu_compare` 只用载荷符号推导；`builtin.Int` **自身**的 `Compare` 实现仍待 `mpn_cmp` 与 `__op_table` 填充）；
- 十进制**输出** / 字符串转换（`to_decimal` / `to_i64`）——输入方向（`from_decimal`）已实现；
- `builtin.Int` 的 `__op_table` 填充（含其自身的 `Compare` 实现——语言级 `+` / `==` 等；六个比较符的**求值协议**已由 ops 的 `biu_compare` 实现）；
- 语言级显式构造（`Int()` 已可用）、`builtin.Str` 转换（字面量接线已完成：`docs/grammar/exp.md` §9.3）；
- 载荷序列化 / 跨架构契约、跨 limb 宽度兼容；
- 实例可变性 / 别名优化与小整数缓存；`$impl` 的写保护元数据（`ops` 仍可写）。

---

## 10. 测试基准

`test/int_test.cpp`（Catch2，`[int]`，9 用例，oracle 本文档）：

| 用例 | 覆盖 |
|---|---|
| `Int.ClassObject` | class 形态、成员索引 `$impl`、`__op_table` NULL、闭包变量 `Int`、预填充函数已装 |
| `Int.PayloadLayout` | 零值仅头部、单 limb、`UINT64_MAX` 切分、多 limb 布局与载荷长度 |
| `Int.FromI64` | `-1`（size = −1）、`INT64_MIN`、零归一 |
| `Int.NewNormalization` | 高位零裁剪且容量保留、中间零 limb 不裁剪、符号 × 零 |
| `Int.NewErrors` | `limbs == NULL && n > 0`、`n > INT32_MAX`、builtin 未注册、NULL ctx |
| `Int.PayloadValidation` | 载荷过短 / 非 limb 整数倍 / size 超容量 / 最高位 limb 为 0 / `INT32_MIN` / `$impl` 非 bytes / 槽位缺失 / 非 Int 实例 |
| `Int.BiuNewZero` | `biu_new(builtin.Int)` 经预填充得到零值实例（容量 1） |
| `Int.MemberAccess` | `biu_get(inst, "$impl")` == 实例 `body[0]` |
| `Int.GCSurvival` | 两周期收集后实例与载荷仍可读 |

另：`test/builtin_test.cpp` 更新 closure 变量数 15 → 16、`checkedIndex(Int, {"$impl"})`、class 对象列表含 `Int`。

---

## 11. 交叉引用

| 内容 | 位置 |
|---|---|
| 载荷结构、C API 契约（头注释为契约主文档） | `src/biu_rt/bigint.h` |
| 实现（校验 / 构造 / 预填充） | `src/biu_rt/bigint.c` |
| `builtin.Int` class 构造与 closure 变量 | `src/biu_rt/builtin.c`（`biu_module$init$builtin`） |
| builtin 模块与对象总表 | [builtin.md](../builtin.md) §3 / §5 |
| 成员索引表 / class 布局 / `__op_table` | [type_sys.md](../type_sys.md) §5 |
| 成员预填充函数与 `biu_new` | [type_sys.md](../type_sys.md) §5.5 / §5.6 |
| 函数对象 / 函数描述对象布局 | [layout.md](layout.md) §5.1、[type_sys.md](../type_sys.md) §2 |
| `biu_bytes` / GC 标记 | [gc.md](gc.md) §2.2 / §3.4 |
| 运算符重载分派（未来接 `builtin.Int`） | [type_sys.md](../type_sys.md) §5.2.2、[grammar/exp.md](../grammar/exp.md) §5 |
