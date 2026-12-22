# Proposal

## Why

`builtin.Int` 目前只有表示与构造（`$impl` 载荷 + `biu_int_new` / `biu_int_from_*` / `biu_new` 零值预填充），`__op_table` 为 NULL。因此语言层的 `1 + 2`、`1 < 2`、`x << n`、`-x` 以及 `biu_call_op(Hash, …)` 都能生成正确的分派代码，却在运行期因「两侧操作数均无匹配实现」而报错——比较协议 `biu_compare` 也因此无法用于 Int。补上运算符实现是让表达式求值、比较、哈希与后续十进制输出真正可用的前置条件。

## What Changes

- 在 `src/biu_rt/bigint.c` 增加基于 libgmp **mpn 低层接口**的大整数原语：取负、加、减、乘、除/取余（**截断向零**：商向零取整，余数符号随被除数）、幅值比较、位运算与移位、32 位哈希；`$impl` 载荷格式与既有构造接口不变。
- 位运算与右移对负数采用**无限二进制补码**语义：`~x = -x-1`，`-1 & 3 = 3`，`-8 >> 1 = -4`，`-1 >> 100 = -1`；左移保留符号。移位计数必须是非负 `builtin.Int`，负数计数报错。
- 为 `builtin.Int` 装配 `__op_table`：填满 16 槽中的 **14 槽**——算术 6（`Neg` / `Add` / `Sub` / `Mul` / `Div` / `Mod`）、位运算 6（`BitNot` / `ShiftLeft` / `ShiftRight` / `BitAnd` / `BitXor` / `BitOr`）、比较协议 `Compare`（一次实现覆盖 `LT` / `LE` / `GT` / `GE` / `EQ` / `NEQ`）、`Hash`；`Index` 与 `LogicNot` 保持未重载（分派仍报错）。
- 每个重载条目为 runtime 原生 BIU_FN 构成的函数对象：参数 / 返回约束为 `Self`，Self 上下文槽 = `builtin.Int`，从而由既有 `biu_call_op` / `biu_call` 完成参数类型校验与 `Compare` 结果类型校验。
- 新增 `Hash` 返回值协议：返回 `[0, 2^32)` 的非负 `builtin.Int`（MurmurHash3 x86_32，输入为「符号字节 + 小端 limb 字节」的规范编码，固定 seed 0，跨运行稳定）；`hash_map` 等消费方接线仍留后续。
- `bigint.h` 公开算术 / 位运算 / 比较 / 哈希 C API，供运算符实现与单元测试共用；错误一律置 `ctx->error` 静态哨兵并返回 NULL（除零、负移位计数、非 Int 操作数、非法载荷、容量溢出、OOM）。
- 同步规格文档与既有测试：`docs/runtime/bigint.md`、`docs/builtin.md`、`docs/grammar/exp.md`、`docs/type_sys.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md`；更新 `Int.ClassObject` / `builtin_test` 中「`__op_table` 为 NULL」的断言，并新增 C API、操作符分派、GC、错误路径与 JIT 端到端用例。

## Capabilities

### New Capabilities

- `builtin-int`: `builtin.Int` 作为任意精度整数类型的完整行为契约——表示与构造之外，算术、比较协议、位运算与哈希的运算符重载、分派、数值语义、错误与 GC 行为。

### Modified Capabilities

<!-- 无既有能力：openspec/specs/ 为空，本变更首次建立 builtin-int 能力。 -->

## Impact

- **代码**：`src/biu_rt/bigint.h` / `bigint.c`（主体）、`src/biu_rt/builtin.c`（init 装配 `__op_table`）、`src/biu_rt/ops.h`（删除「`builtin.Int` 无 `__op_table`」的已知限制注释）；`$impl` 载荷布局、`biu_int_new` / `biu_int_from_*` / 零值预填充接口保持不变。
- **依赖**：继续使用已链接的 libgmp（新增 `mpn_add` / `mpn_sub` / `mpn_mul` / `mpn_tdiv_qr` / `mpn_lshift` / `mpn_rshift` / `mpn_cmp` 等 low-level 接口）与既有 murmur 实现，无新增第三方依赖；临时工作区用 `malloc`（不进 GC 堆）。
- **行为**：此前运行期报错的 Int 运算符表达式（`1 + 2`、`1 < 2`、`-x`、`x & y` 等）将成功；`biu_compare` 对两个 Int 可用；`Hash` 从「不可用」变为有明确协议。非 Int 操作数、除零、负移位计数仍按失败路径置错。
- **测试**：`test/int_test.cpp`（新增用例并修订 `Int.ClassObject`）、`test/builtin_test.cpp`、`test/exp_lowering_test.cpp`（新增 Int 运算符的 JIT 端到端）及 `grammar_test/exp/` 下新增示例；不改变既有测试语义。
- **文档**：上述规格文档与总览的状态、`__op_table` 描述、roadmap 留空项同步。
- **非目标**：`Index` / `LogicNot` 重载；十进制输出 / `to_i64`；`builtin.Str` / `builtin.Range`；`hash_map` 以 Int 为键的接线；整数缓存、常量折叠或别名优化。
