# Tasks

## 1. 基线与公开 API

- [x] 1.1 建立基线：`ninja -C build unit_test` 后运行 `ctest --test-dir build -R "Int\.|Builtin\."`，确认既有 Int / builtin 用例全绿，记录当前用例数；验证：命令退出码为 0，结果与 `docs/PROJECT_OVERVIEW.md` 的现有计数一致。
- [x] 1.2 在 `src/biu_rt/bigint.h` 增加本变更的 C API 声明与契约注释（`biu_int_neg` / `add` / `sub` / `mul` / `div` / `mod` / `compare` / `bit_not` / `bit_and` / `bit_or` / `bit_xor` / `shl` / `shr` / `hash32` / `install_ops`），并把文件头的「本轮范围」改为新范围；验证：`ninja -C build biu_rt` 编译通过，且头文件声明与 `design.md` D1 清单逐项一致。
- [x] 1.3 在 `src/biu_rt/bigint.c` 建立内部辅助骨架：幅值视图、`malloc` 临时区封装、容量 / 字节数溢出检查、`INT32_MAX` 上限检查；验证：编译通过，且 `Int.PayloadValidation`、`Int.NewErrors` 用例仍然通过。

## 2. 比较、取负、加法与减法

- [x] 2.1 实现 `biu_int_compare`（返回 `-1` / `0` / `1` 的新 Int）与 `biu_int_neg`；验证：新增 `Int.CompareApi` / `Int.Neg` 用例，以 `mpz_cmp` 与符号翻转作 oracle，覆盖零、单 limb、多 limb、`INT64_MIN` 幅值、容量不同但数值相等，`ctest -R "Int\.(CompareApi|Neg)"` 通过。
- [x] 2.2 实现 `biu_int_add` / `biu_int_sub`：同号 `mpn_add`、异号先比幅值再 `mpn_sub`、跨 limb 进位与借位、结果规范化；验证：新增 `Int.AddSub` 用例，覆盖 `(2^64-1)+1`、多 limb 加法、异号相消为零、负数加负数、借位链，结果与 `mpz_add` / `mpz_sub` 一致。
- [x] 2.3 更新 `docs/runtime/bigint.md`：C API 表补入 `compare` / `neg` / `add` / `sub` 的契约与错误条件，新增「比较、取负、加减」语义小节并说明 `size` 符号即数值符号；验证：文档 API 表与 `bigint.h` 声明逐项对照无缺项，且 `ninja -C build unit_test` 通过。

## 3. 乘法、除法与取余

- [x] 3.1 实现 `biu_int_mul`：零短路、单 limb `mpn_mul_1` 捷径、多 limb `mpn_mul`、符号相乘、容量 `nA+nB`；验证：新增 `Int.Mul` 用例覆盖零乘、单 limb、多 limb、双负数、`(2^64-1)^2`，结果与 `mpz_mul` 一致。
- [x] 3.2 实现内部 `divmod`：`|a| < |b|`、`|b| == 1`、除数为零短路；`mpn_lshift` 归一化除数 / 被除数、`mpn_tdiv_qr`、余数 `mpn_rshift` 还原、商余符号按截断向零修正；验证：新增 `Int.DivMod` 用例覆盖 `7/-2`、`-7/2`、`-7/-2`、多 limb 组合、整除、被除数绝对值小于除数，结果与 `mpz_tdiv_q` / `mpz_tdiv_r` 一致且恒满足 `(a/b)*b + a%b == a` 与 `|a%b| < |b|`。
- [x] 3.3 实现公开 `biu_int_div` / `biu_int_mod`（共用内部 `divmod`，单返回值）与除零错误路径；验证：`Int.DivModErrors` 用例确认 `x/0`、`x%0` 返回 NULL 且置 `ctx->error`，操作数载荷不变；成功路径返回值类型正确。
- [x] 3.4 更新 `docs/runtime/bigint.md`：新增除法 / 取余的截断语义、归一化流程、临时缓冲与错误条件；更新 `docs/roadmap.md` §3 中 `builtin.Int` 行的算术状态；验证：文档与实现的边界行为一致（截断矩阵逐条对照）。

## 4. 位运算与移位

- [x] 4.1 实现 `biu_int_bit_not`（`~x = -x-1` 直接公式）与通用补码转换辅助；验证：新增 `Int.BitNot` 用例覆盖 `~0 == -1`、`~1 == -2`、`~(-1) == 0`、多 limb 负值，结果与 `mpz_com` 一致。
- [x] 4.2 实现 `biu_int_bit_and` / `bit_or` / `bit_xor`：`N = max(|a|,|b|) + 1` 补码转换、逐 limb 运算、符号位判定与幅值还原；验证：新增 `Int.Bitwise` 用例覆盖正正、负正、负负、多 limb，结果与 `mpz_and` / `mpz_ior` / `mpz_xor` 一致，且 `-1 & 3 == 3`。
- [x] 4.3 实现移位计数解析与 `biu_int_shl` / `biu_int_shr`：负计数置错、零计数返回新副本、左移容量检查与 `mpn_lshift`、右移饱和与负数 `-ceil(|a|/2^n)` 修正；验证：新增 `Int.Shift` 用例覆盖 `1<<100`、`-8>>1 == -4`、`-1>>100 == -1`、`1>>100 == 0`、零计数、负计数报错、超出 limb 上限的左移报错。
- [x] 4.4 更新 `docs/runtime/bigint.md`：新增无限二进制补码位运算、算术右移 / 饱和、左移溢出与移位计数约束小节；验证：用例与文档逐条对应，`ctest -R "Int\.(BitNot|Bitwise|Shift)"` 通过。

## 5. Hash 协议

- [x] 5.1 实现 `biu_int_hash32`：符号字节 + 小端 limb 字节的规范编码、`MurmurHash3_x86_32(..., 0)`、长度上限检查、`malloc` 临时区释放；验证：新增 `Int.Hash` 用例覆盖零 / 正 / 负 / 多 limb，结果均在 `[0, 2^32)`，与容量和实例身份无关。
- [x] 5.2 增加 Hash 不变性测试：同值不同容量、两次 GC 之后、重复分派均得到相同哈希，且正负号参与编码；验证：`Int.HashStable` 用例通过。
- [x] 5.3 更新 Hash 协议文档：`docs/runtime/bigint.md` 的 Hash 小节、`docs/grammar/exp.md` §5.2 / §6 第 6 条「返回值协议」、`docs/type_sys.md` §5.2.1 的 Hash 说明；验证：三处均写明「非负 32 位 Int、Murmur x86_32、固定 seed、容量无关、无跨架构契约」，且不再有「返回值协议留空」表述。

## 6. 运算符实现装配与分派

- [x] 6.1 在 `bigint.c` 增加 14 个 `static BIU_FN` 包装（实参元组校验 → 调用对应原语）与 `biu_int_install_ops`：无名 `Self` type_var、14 个函数描述对象 / 函数对象（`body[1] = intClass`、参数与返回约束为 Self）、16 槽 `__op_table`（`Index` / `LogicNot` 保持 NULL）、一次性写 `body[6]`、失败时保持 NULL；验证：新增结构断言确认 `biu_op_table_check` 通过、16 槽中 14 非 NULL、一元条目右槽为 NULL、每条目承载侧为 Self。
- [x] 6.2 在 `src/biu_rt/builtin.c` 的 closure 挂接之后调用 `biu_int_install_ops`（传入 `intType` / `funcType` / `typeVarType`）；更新 `test/int_test.cpp` 的 `Int.ClassObject`（删除 `__op_table == NULL` 断言，改为结构断言）与 `test/builtin_test.cpp` 中相关期望；验证：`ctest -R "Int.ClassObject|Builtin\."` 通过。
- [x] 6.3 增加分派测试：经 `biu_call_op_at` 逐个求值 14 个运算符（含 `Neg`/`BitNot`/`Hash` 一元形态），经 `biu_compare` 求值六个比较符并断言 `True`/`False`，分派 `Index` / `LogicNot` 断言置错，非 Int 操作数断言置错；验证：新增 `Int.OpDispatch` / `Int.CompareProtocol` / `Int.OpErrors` 用例通过。
- [x] 6.4 增加 GC 与失败生命周期测试：两轮 GC 后 `__op_table`、函数对象仍可分派且结果与回收前一致；除零失败后操作数可读、后续合法运算成功；更新 `docs/builtin.md` 的 `builtin.Int` 行 / §3 实体状态 / §6 状态、`docs/grammar/exp.md` 的 Int 原子与运算符留空项、`docs/type_sys.md` 的「已知限制」、`src/biu_rt/ops.h` §6 的「builtin.Int 无 `__op_table`」注释；验证：`ctest -R "Int\.(GCSurvival|OpDispatch|OpErrors)"` 通过，且 `grep -rn "builtin.Int 目前没有 __op_table" src docs` 无命中。
- [x] 6.5 重写 `docs/runtime/bigint.md` 的范围与状态：标题状态行、§1 交付表、§2 `body[6]` 行（14 槽已填、`Index` / `LogicNot` 为 NULL）、§8 改为「已实现的 mpn 基线」、§9 非目标、§10 测试基准表、§11 交叉引用；验证：文档与实现、`test/int_test.cpp` 用例清单逐项一致，且不再出现「未实现 / 本轮无运算符重载」的旧状态。

## 7. JIT 端到端与全量回归

- [x] 7.1 新增 `grammar_test/exp/demo_int_ops.biu`：用模块级 `let` 绑定算术（含跨 limb）、位运算、移位、比较结果；在 `test/exp_lowering_test.cpp` 增加 `ExpLowering.JitIntArithmetic`，JIT 执行后从 module closure 读取各 Int 载荷与 Bool 符号，与手算 / `mpz` oracle 对照；同时让既有 `demo_nested` / `demo_compare` 的真实 Int 分派路径纳入断言；验证：该用例通过且 `ctx.error == nullptr`。
- [x] 7.2 更新 `docs/PROJECT_OVERVIEW.md`：`bigint.h` / `bigint.c` 目录注释、builtin / 大整数组件状态段、测试计数与用例说明；同步 `docs/runtime/runtime.md` §2 的 GMP / 算术状态行与 `docs/roadmap.md` 中 `builtin.Int`、`Hash`、比较协议、表达式求值相关行的状态；验证：`grep -rn "算术 / 比较.*未实现\|算术待下一轮\|Int 无 __op_table\|builtin.Int.*表示与构造已实现.*算术" docs src` 无残留，文档计数与 `ctest -N` 实际一致。
- [x] 7.3 全量回归：`cmake --build build`（或 `ninja -C build`）后运行 `ctest --test-dir build --output-on-failure`；验证：全部用例（含 `unit_test`、`mlir_smoke_test`、`mlir_gen_test`）通过，无新增警告，`openspec validate "complete-builtin-int-operators" --type change --strict` 通过。

## Workflow follow-up

- 按项目评审要求完成代码与文档评审后，再启动归档流程。
- 归档前确认本变更的 delta 只涉及 `builtin-int` 能力，且主规格已同步。
