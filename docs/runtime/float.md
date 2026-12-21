# builtin.Float（64 位 IEEE 754 浮点）

> 状态：**已实现**。`builtin.Float` class、8 字节 binary64 `$impl`、`Float()` 零值、
> `Neg` / `Add` / `Sub` / `Mul` / `Div`、`Compare` 六比较符、Float→Int / Int→Float
> 显式 Convert、错误与 GC 契约。
>
> 相关：[builtin.md](../builtin.md) §3、[bigint.md](bigint.md)（Int 侧 Convert）、
> [type-conversion.md](type-conversion.md)、[exp.md](../grammar/exp.md) §5.3、
> `src/biu_rt/flt.h` / `flt.c`。

---

## 1. 模块与布局

| 文件 | 内容 |
|---|---|
| `src/biu_rt/flt.h` | Float 布局常量、公开 C API |
| `src/biu_rt/flt.c` | class、prefill、算术、Compare、双向转换、Int 表接入 |

> 头文件命名为 `flt.h`（不是 `float.h`）：runtime 的 include 路径包含 `src/biu_rt`，
> 名为 `float.h` 会遮蔽 C 标准头。

`builtin.Float` 是普通 class（`extendType == BIU_CLASS_EXTEND_TYPE`、`type → builtin.Class`），
class 容量 **`BIU_CLASS_MEMBERS_BASE`（8）**，实例容量 **1**。

### 1.1 实例成员

| 槽 | 名称 | 值 |
|---|---|---|
| 0 | `$impl` | 恰好 `sizeof(double)`（8）字节的 `biu_bytes`，宿主字节序 binary64 |

`Float()` 由 prefill 写入 8 字节 `+0.0`。`$impl` 缺失、非 `biu_bytes`、长度不是 8 的实例
被所有 Float 操作拒绝。

### 1.2 class 成员与 `__op_table`

Float 没有公开语言层成员。class `body[5]` 是内部 `builtin.Float.__prefill`；class
`body[6]` 是 `__op_table`：

| 索引 | 描述名 | 左 / 右约束 |
|---|---|---|
| `Neg` | `builtin.Float.neg` | `(Self, None) -> Self` |
| `Add` | `builtin.Float.add` | `(Self, Self) -> Self` |
| `Sub` | `builtin.Float.sub` | `(Self, Self) -> Self` |
| `Mul` | `builtin.Float.mul` | `(Self, Self) -> Self` |
| `Div` | `builtin.Float.div` | `(Self, Self) -> Self` |
| `Compare` | `builtin.Float.compare` | `(Self, Self) -> Int` |
| `Convert` | `builtin.Float.convert` | `(Self, None) -> Int`（目标 Int） |

其余槽为 NULL。函数描述名遵守小驼峰纪律；C API 为 snake_case；`__prefill` 是内部函数，
不属于用户可调用函数契约。`Float` 不实现 `Mod` / `Index` / `LogicNot` / `Hash`。

## 2. 算术

- `Neg` / `Add` / `Sub` / `Mul` / `Div` 返回**新** Float，输入不变。
- 按 IEEE 754 binary64 执行 C `double` 运算；除零产生 `±inf` / `NaN`，不置运行期错误。
- 不提供 `Mod`；Float 与 Int 不隐式混算，须先 `convert`。
- 非 Float / 畸形 `$impl` → 置错，不返回结果。

## 3. 比较

六个比较运算符经 `Compare` 协议（`biu_compare`）统一实现：

- 有限值按数学大小；`-0.0 == +0.0`；`+inf` / `-inf` 按 IEEE 顺序。
- 任一操作数为 `NaN` → 置运行期错误（Compare 的三值 Int 无法表达 unordered）。
- 排序比较（`<`/`<=`/`>`/`>=`）遇到非 Float 操作数置错；`==`/`!=` 在没有可匹配 `Compare` 时按 `biu_compare` 的对象身份回退（例如 Float 与 Int 各自实现都不接受对方时为 False），匹配到 Float 的 `Compare` 后仍由实现校验并传播错误。

## 4. 显式转换

### 4.1 Int → Float

- `builtin.Int.__op_table[Convert]` 目标为 `builtin.Float`，描述名 `builtin.Int.convert`。
- 把 Int 的符号 + limbs 导入 GMP `mpz_t`，以 53 位二进制精度、**round-to-nearest,
  ties-to-even** 落到最近可表示 binary64。
- 超出 double 有限范围 → 置错；下溢到 0 / subnormal 按最近舍入。
- 源 Int 不变。

### 4.2 Float → Int

- `builtin.Float.__op_table[Convert]` 目标为 `builtin.Int`。
- 有限值向零截断为任意精度 Int（`mpz_set_d` + limb 导出 + `biu_int_new`），不是
  `int64_t` 转换。
- `NaN` / `±inf` → 置错；`-0.0` → 规范零。
- 源 Float 不变。

## 5. 错误与 GC

- 所有入口不清既有 `ctx->error`；失败置静态错误哨兵、返回 `NULL` / `false`，不修改输入。
- 非 Float、缺失 / 非 bytes / 长度非 8 的 `$impl`、非 Int、溢出 / NaN / Inf 转换 → 错误。
- Float class、7 个运算符 / Convert 函数对象、Int 的 Convert 条目在至少两轮完整 GC 后仍可用。
- 返回的新 Float / Int 未 pin（与 `biu_int_*` 一致），调用方须在下一次分配前挂接。

## 6. 测试

新增 `test/float_test.cpp`：

| 用例 | 覆盖 |
|---|---|
| `Float.ClassObject` | class 布局、`$impl`、默认可见、7 个函数描述名、未实现槽、`Float()` 零值 |
| `Float.FromDouble` | 普通值 / ±0 / NaN / Inf 字节往返 |
| `Float.Arithmetic` | 四则、一元负、除零 inf/NaN、非 Float / Mod 错误 |
| `Float.Compare` | 六比较符、-0/+0、无穷、NaN 错误、非 Float 的排序错误 / 判等身份回退 |
| `Float.ToInt` | 正负截断、零、1e20 大数、NaN / Inf / 非 Float |
| `Int.ToFloat` | 精确值、ties-to-even、溢出、非 Int |
| `Float.Errors` | 缺失 / 非 bytes / 长度错误、非 Float、描述名 |
| `Float.GC` | 两轮 GC 后算术 / 比较 / 双向转换 |

JIT：`ExpLowering.JitFloat` 覆盖 `convert(2, Float) + convert(3, Float)`、比较和 Float→Int。
