# Design

## Context

`builtin.Int` 已提供任意精度整数与 14 个原生运算符，`builtin.Convert` 协议（`biu_call_convert` / `builtin.convert`）已按**精确目标类型**分派，`builtin.Int` 当前的 Convert 槽为 NULL。Float 需要新增一套 binary64 class，并同时改变 Int 的 `__op_table[Convert]` 与 Int 运算符描述名测试；`type-conversion` 中「Int 不提供 Convert」的限制必须随之删除。仓库现有 `string.c` / `str.h` 的命名冲突经验：本功能的头文件不能命名为 `float.h`（C 标准头）。

## Goals / Non-Goals

**Goals:**

- 新增默认可见的 `builtin.Float` class（导出下标 22，`BIU_BUILTIN_COUNT` 23）。
- `$impl` 为恰好 8 字节的 `biu_bytes`，宿主字节序的 IEEE 754 binary64；`Float()` = `+0.0`。
- 实现 `Neg` / `Add` / `Sub` / `Mul` / `Div`；除零遵循 IEEE，不报运行期错误。
- 通过 `Compare` 实现六个比较运算符；`-0 == +0`、无穷正常、NaN 比较报错。
- 通过 `Operator.Convert` 实现 Int→Float（最近偶数舍入、溢出错误）与 Float→Int（向零截断、NaN/Inf 错误）。
- 更新 Int 表/命名、builtin 计数、文档与测试。

**Non-Goals:**

- 不实现浮点字面量、`Float` 成员方法、`Hash`、`Mod`、`Index`、`LogicNot` 或隐式 Int/Float 混算。
- 不实现十进制浮点输出 / 解析、格式化、round/trunc 等显式方法。
- 不承诺跨架构字节序或 NaN payload 的序列化契约；`$impl` 是进程内表示。
- 不改变 Convert 协议本身、`builtin.Str`、GC 布局或 ABI。

## Decisions

### D1：新增 `flt.h` / `flt.c`，不使用 `float.h`

`src/biu_rt/flt.h`（布局常量 / 公开 C API）与 `flt.c`（class、运算符、转换、prefill）。头文件不能叫 `float.h`：runtime 的 include 路径包含 `src/biu_rt`，会遮蔽 C 标准 `<float.h>`。`flt.h` / `flt.c` 文件名对应。

公开 API：

```c
biu_ptr biu_float_class(runtime_ctx *ctx);
bool biu_float_is(runtime_ctx *ctx, biu_ptr obj);
const biu_bytes *biu_float_impl_of(runtime_ctx *ctx, biu_ptr obj);
biu_ptr biu_float_from_double(runtime_ctx *ctx, double value);
bool biu_float_to_double(runtime_ctx *ctx, biu_ptr obj, double *out);
biu_ptr biu_float_neg(runtime_ctx *ctx, biu_ptr value);
biu_ptr biu_float_add(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
biu_ptr biu_float_sub(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
biu_ptr biu_float_mul(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
biu_ptr biu_float_div(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
biu_ptr biu_float_compare(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
biu_ptr biu_float_to_int(runtime_ctx *ctx, biu_ptr value);
```

`biu_float_create_class(state, classType, funcType, intClass, typeVarType)` 在 builtin init 中构造 class、prefill、`__op_table`；`biu_int_install_convert(state, intClass, floatClass, funcType, typeVarType)` 在 `biu_int_install_ops` 之后追加 Int→Float 的 Convert 条目。

### D2：Float class 布局

- 实例：唯一成员 `$impl`（槽 0），容量 1；`$impl` 是 `biu_bytes`，大小必须恰为 8；double 通过 `memcpy` 读写以避开对齐假设。
- class：容量 `BIU_CLASS_MEMBERS_BASE`（8）；成员索引表 1 项 `$impl`；无类成员；`body[5]` 是 prefill（写 8 字节 `+0.0`）；`body[6]` 是 `__op_table`。
- `Float()` 由 prefill 构造 8 字节零的实例。
- `__op_table`（长度 `BIU_OP_COUNT`）：
  - `Neg`：`(Self, NULL, builtin.Float.neg)`
  - `Add` / `Sub` / `Mul` / `Div`：`(Self, Self, builtin.Float.add/sub/mul/div)`
  - `Compare`：`(Self, Self, builtin.Float.compare)`，返回 Int
  - `Convert`：`(Int, NULL, builtin.Float.convert)`，目标 Int
  - 其余槽 NULL。
- `builtin.Float` 导出下标 22（`Str` 21 之后尾追加）；closure 追加 `Float`，`import.hpp` 公开名表追加 `Float`。`BIU_BUILTIN_COUNT` 22 → 23。

### D2.1：函数描述名纪律

所有语言层可调用函数使用 `owner.<lowerCamelCase>`：

- `builtin.Float.neg` / `add` / `sub` / `mul` / `div` / `compare` / `convert`
- `builtin.Int.convert`（Int 侧）

`builtin.Float.__prefill` 是内部预填充实现，不暴露给语言层调用；C 实现函数使用 C 约定的 snake_case（`biu_float_from_double` 等），两者都不属于该小驼峰契约。测试必须逐项断言上述完整描述名。

### D3：算术与比较

- 算术：读取两侧 Float 的 double，执行 C `double` 运算（`-` / `+` / `-` / `*` / `/`），用 `biu_float_from_double` 返回新 Float。除零不检查（IEEE inf/NaN）；不实现 `Mod`。
- `Compare`：严格验证两侧 Float；任一 `isnan` → 置错返回 NULL；否则按 `<` / `>` / `==` 返回 -1 / 0 / 1 的新 Int。`-0.0 == +0.0`；无穷按 C 比较。六个比较运算符由 `biu_compare` 统一映射，Float 不单独登记六槽。
- 非 Float / 畸形 `$impl` → 错误，不修改输入。

### D4：Int ↔ Float 转换

#### D4.1 注册与描述名

- Int：`biu_int_install_convert` 在既有 14 项表上把 `__op_table[Convert]` 写成 `(Float, NULL, fnIntToFloat)`；函数描述名 `builtin.Int.convert`，参数 `Self`、返回 Float，Self 上下文 = Int class。
- Float：`__op_table[Convert]` 写成 `(Int, NULL, fnFloatToInt)`；描述名 `builtin.Float.convert`，参数 `Self`、返回 Int，Self 上下文 = Float class。
- 两侧都走 `biu_call_convert` 的精确目标匹配；`biu_call_op_at` 仍拒绝 Convert。

#### D4.2 Int→Float

- 校验 Int 载荷（`biu_int_impl_of`）。
- 用 GMP 做精确整数到 binary64 的 **round-to-nearest, ties-to-even**：先把 `$impl` 的符号 + limbs 导入 `mpz_t`，再用 `mpq_t` / `mpf_t` 或等价的精确比较将结果落到最近可表示 double；绝不能依赖 `mpz_get_d` 的向零截断结果直接作为最终值。
- 结果超出 double 有限范围 → 置错；下溢到 0 / subnormal 按最近舍入规则处理。
- 源 Int 不变。

#### D4.3 Float→Int

- 校验 Float 与 `$impl`；`isnan` / `isinf` → 置错。
- 用 GMP `mpz_set_d` 得到向零截断的整数（`mpz_set_d` 对有限 double 的语义），把 `mpz_t` 的符号 + limbs 通过 `mpz_export` / `mpz_size` 复制到临时 `mp_limb_t` 数组，再调用 `biu_int_new` 构造规范 Int；零采用规范零表示。
- 源 Float 不变；非 Float / 畸形载荷 → 错误。

### D5：Int 表与命名契约的同步

- `biu_int_install_ops` 仍只装配 14 个原生条目；`biu_int_install_convert` 在其后追加第 15 个非 NULL 槽位，`bigint.c` 的 `_Static_assert`（14 个表项）保持不变。
- `builtin.Int` 主 spec 的命名要求由 14 个名称扩展为 15 个（新增 `builtin.Int.convert`）；`Index` / `LogicNot` 仍 NULL，`Convert` 非 NULL。
- `test/int_test.cpp`：`Int.ClassObject` 不再跳过 Convert，非 NULL 计数 15；`Int.OpFunctionNames` 增加 Convert 名称；新增 Int→Float 转换用例。
- `type-conversion` 删除旧的「Int 不提供 Convert」要求，新增 Int ↔ Float 转换要求。

### D6：测试与文档

- 新 `test/float_test.cpp`：class/空值、算术（含除零 inf/NaN）、Compare（含 -0/+0、无穷、NaN 错误）、Float→Int、Int→Float、非法载荷、GC。
- `test/int_test.cpp`：Convert 槽/描述名/转换行为。
- `test/builtin_test.cpp` / `iter_test.cpp` / `ops_test.cpp` / `import_test.cpp`：closure 23 变量、Float 导出、公开名、计数。
- 函数描述名逐项断言：Float 七个名称 + `builtin.Int.convert`。
- `test/class_runtime_test.cpp` 或 `test/exp_lowering_test.cpp`：JIT `convert(2, Float) + convert(3, Float)` 与比较端到端。
- 新增 `docs/runtime/float.md`；更新 `docs/builtin.md`、`docs/runtime/runtime.md`、`docs/runtime/layout.md`、`docs/runtime/bigint.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md`（测试计数 / 行数 / tree）。

## Risks / Trade-offs

- **主机字节序 / double 表示**：`$impl` 直接存 8 字节宿主 double，不跨架构序列化；文档明确。
- **NaN 与 Compare 三值协议**：NaN 比较必须报错而非 IEEE 的 unordered；这是协议限制，由 spec / 测试明确。
- **Int→Float 最近偶数舍入**：不能直接用 `mpz_get_d` 的截断结果；实现需精确余数比较，测试覆盖 ties / subnormal / 溢出。
- **Float→Int 大数**：double 范围远超 64 位，必须经 GMP 构造任意精度 Int，不能转 `int64_t`。
- **Int 表由 14 变 15**：`bigint.c` 的 14 项 static assert 不变，但测试/文档必须区分「14 个原生表项」与「15 个非 NULL 槽」。
- **导出下标尾追加**：既有 0..21 不变；`builtin_var_enum` / `import.hpp` / 计数测试三处同步。

## Migration Plan

1. 新增 `flt.h/.c`，接入 CMake 与 builtin init。
2. 生成 Float class / zero prefill / 算术 / Compare。
3. 实现 Int↔Float 转换，接入 Int Convert 槽。
4. 更新 Int/builtin 计数与测试、文档。
5. 回滚：移除 Float 导出与 flt.c 接入、恢复 Int Convert 槽 / 计数 / 文档；无数据迁移。

## Open Questions

无。
