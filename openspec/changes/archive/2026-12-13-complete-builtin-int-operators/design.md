# Design

## Context

- 现状（见 `proposal.md` - Why）：`builtin.Int` 的 `$impl` 载荷（`int32_t size` + 内联 `mp_limb_t[]`）、构造 API、`biu_new` 零值预填充已完成；`__op_table` 为 NULL，因此 `biu_call_op_at` 对 Int 恒走「两侧均无匹配」失败路径，`biu_compare` 也无法对 Int 生效。
- 分派链路已就绪且**不应改动**：`biu_call_op_at` 以 `__op_table.<index>` 的 `op_impl_list` 逆序匹配，要求承载侧约束为 `Self`；命中后以「类方法」调用共享函数对象，操作数作位置实参；`biu_call` 从函数对象的 Self 上下文槽（`body[1]`）解析参数 / 返回约束中的 `Self`（`type_sys.md` §5.2.2、`call.md` §4.1）。
- 比较协议已就绪：`biu_compare` 经 `builtin.Operator.Compare` 分派，要求结果是 `builtin.Int`，只读 `size` 的符号（`ops.h` §6）。
- Hash 目前只有枚举值 / 槽位 / 分派链路，返回值协议未定义；`hash_map` 的字节哈希是 MurmurHash3 x86_32，桶位取低 32 位（`hash_map.h`）。
- 约束：`$impl` 载荷格式与既有 C API 冻结；libgmp 已链接，但按 `bigint.md` §8 的既定方向只用 **mpn 低层接口**、不用 `mpz_*` 高层接口；临时工作区用 `malloc`、不进 GC 堆；`builtin` 实现为 runtime C 代码，不引入 `.biu` 标准库源文件。

## Goals / Non-Goals

**Goals:**

- 在 `bigint.c` 内建立可独立测试的 mpn 算术层，并把它包装成 14 个原生运算符实现（算术 6 + 位运算 6 + Compare + Hash）。
- 在 builtin init 中一次性装配合法的 `builtin.Int.__op_table`，使语言层表达式 `1 + 2`、`1 < 2`、`-x`、`x & y`、显式 `Hash` 分派端到端可用。
- 语义落定：截断向零的除 / 余；无限二进制补码的位运算与算术右移；Hash 返回非负 32 位 Int。
- 失败路径、GC 纪律与文档契约保持一致：失败只置 `ctx->error`、不修改操作数、不泄漏临时内存与 pin。

**Non-Goals:**

- `Index` / `LogicNot` 的重载；进制 / 十进制输出（`to_decimal` / `to_i64`）；`builtin.Str` / `builtin.Range`。
- `hash_map` 以 Int 为键的接线（只定义 Hash 的返回值协议，不新增消费方）。
- 乘法 / 除法的亚二次算法、Karatsuba、常量折叠、小整数缓存、`Int` 子类支持、跨架构哈希稳定性。
- 修改 `type_sys.*` 的分派逻辑、`$impl` 布局或既有构造接口。

## Decisions

### D1. 算术层放在 `bigint.c`，以 C API + 原生 `BIU_FN` 包装实现

新增 `bigint.h` 公开 API：`biu_int_neg`、`biu_int_add`、`biu_int_sub`、`biu_int_mul`、`biu_int_div`、`biu_int_mod`、`biu_int_compare`（返回 `-1/0/1` 的 Int）、`biu_int_bit_not`、`biu_int_bit_and`、`biu_int_bit_or`、`biu_int_bit_xor`、`biu_int_shl`、`biu_int_shr`、`biu_int_hash32`（`bool` + `uint32_t *` 出参）、`biu_int_install_ops`。每个运算符另有 `static` 的 `BIU_FN` 薄包装（校验实参元组后调用上述原语），它们是 `__op_table` 的实现槽。

理由：原语可被单元测试、未来常量折叠与十进制输出复用；薄包装保持「运算符实现 = 标准 `BIU_FN`」的既有约定，分派链路零改动。备选「只写 `BIU_FN`」会让数值逻辑无法独立测试；备选「用 `.biu` 源码定义重载」违背 builtin 由 runtime 实现的定位。

### D2. 只用 mpn 低层接口，临时缓冲用 `malloc`

| 运算 | 实现 |
|---|---|
| 比较 | 先比 `|size|`，等长时 `mpn_cmp`；符号不同直接由 `size` 符号决定 |
| 取负 | 改符号后复制幅值（零保持零） |
| 加 / 减 | 同号 `mpn_add`（容量 `max+1`）；异号先比幅值再 `mpn_sub`（容量 `max`）；结果交 `biu_int_new` 规范化 |
| 乘 | `mpn_mul`（容量 `nA+nB`；单 limb 因子可用 `mpn_mul_1` 捷径）；符号 = 两 `size` 符号之积；任一为零短路 |
| 除 / 余 | `mpn_tdiv_qr` 求幅值商余，再按截断语义定符号（D3） |
| 位运算 | 补码转换后逐 limb 运算（D4） |
| 移位 | `mpn_lshift` / `mpn_rshift`，负数右移按补码规则修正（D5） |
| 哈希 | 规范编码后 `MurmurHash3_x86_32`（D6） |

所有临时 limb 数组用 `malloc`（容量先做 `size_t` 溢出检查与 `INT32_MAX` 上限检查），每条失败路径 `free`；临时缓冲不进入 GC 堆，避免给大整数运算增加标记开销。备选 `mpz_t`（`mpz_add` / `mpz_tdiv_qr` / `mpz_and`）能少写代码，但违反 `bigint.md` 的 mpn-only 约定、需在 mpz 与 `$impl` 之间来回导入导出，且其内部堆行为不受本运行时控制。

### D3. 除法与取余：幅值商余 + 截断向零符号修正

对 `a = q·b + r`：先以 `|a|`、`|b|` 用 `mpn_tdiv_qr` 得 `q0 = ⌊|a|/|b|⌋`、`r0 = |a| mod |b|`；截断语义下 `q = sign(a)·sign(b)·q0`、`r = sign(a)·r0`，`r0 == 0` 时余数为规范零。除数为零、`|a| < |b|`（商 0、余 a）、`|b| == 1`（商 ±a、余 0）分别短路。

`mpn_tdiv_qr` 要求除数最高位为 1：先用 `mpn_lshift` 把除数与除数各左移 `clz(dp[dn-1])` 位（除数长度不变、被除数可能多一个 limb），调用后把余数右移同一位数并规范化；商容量按归一化后的被除数长度计算、余数容量为 `dn` 个 limb，`qxn` 传 0。`Div` / `Mod` 共用一个内部 `divmod` 辅助函数，但保留两个单返回值公开入口，避免一次返回两个 GC 对象带来的 pin 纪律复杂度；`divmod` 内部在建立第二个结果前临时 pin 第一个结果（二者最终只有一个交给调用方，另一个不可达后交 GC）。

备选：向下取整（Python / GMP fdiv）——用户选择截断向零，且它与 C / Java / Go 的 `%` 余数符号直觉一致。备选：手写 Knuth Algorithm D——归一化、估商修正与边界处理重复实现 GMP 已有实现，风险更高。

### D4. 位运算：`N = max(|a|,|b|) + 1` limb 的无限二进制补码

把两个操作数各自转换为 `N` limb 的补码表示：非负值零扩展复制幅值；负值先零扩展复制幅值，再整体取反并加 1（进位传播）。逐 limb 执行 AND / OR / XOR 后，若结果最高位为 0 则为非负，否则为负；负结果再「取反加 1」还原幅值，最后交 `biu_int_new` 规范化。多出的 1 个 limb 用于容纳符号位（否则最高位为 1 的正数会被误判为负）。`BitNot` 不走通用路径，直接按恒等式 `~x = -x-1` 实现：非负 → 幅值加 1、符号取负；负 → 幅值减 1（`|x| == 1` 时得零）。

备选：按幅值逐 limb 运算并单独保留符号——不满足补码恒等式，且 `-1 & 3` 之类结果反直觉；备选：负数报错——限制过大，用户已选择无限补码。N+1 的临时缓冲在最坏情况下约为两输入之和，属于可接受的基线成本。

### D5. 移位：左移精确、右移算术且饱和

移位计数必须是合法 `builtin.Int`：

- 负计数 → 置错。
- 计数为 0 → 返回输入的副本（新实例）。
- 计数过大（`|size| > 1` limb 或超出可表示范围）时：左移视为结果超出 limb 数上限 → 置错（被操作数为零时短路为零）；右移直接饱和。
- 左移：`capacity = |a| + count/GMP_LIMB_BITS + 1`，先检查 `capacity <= INT32_MAX` 与字节数不溢出，再用 `mpn_lshift` 写入指定位偏移；符号不变。
- 右移：`count >= |a|·GMP_LIMB_BITS` 时，非负 → 0、负 → -1；否则非负值直接 `mpn_rshift` 幅值；负值按 `-ceil(|a|/2^n) = -((|a|-1) >> n) - 1` 计算（先减 1、右移、加 1），保证 `-8 >> 1 == -4`、`-1 >> 100 == -1`。

备选：逻辑右移（补零）——会让负数变为正数，与无限补码语义冲突；备选：超大右移报错——与「算术右移 = 除以 2^n」的数学直觉不符。

### D6. Hash：规范编码 + MurmurHash3 x86_32 + 固定 seed 0

编码字节 = 1 字节符号码（0 = 零 / 1 = 正 / 2 = 负）后接 `|size|` 个 limb 的**小端字节**（逐 limb 按字节位移写出，不依赖宿主字节序），长度为 `1 + |size|·sizeof(mp_limb_t)`；不包含容量、实例地址或 GC 状态。用 `MurmurHash3_x86_32(buf, len, 0)` 得到 32 位哈希，`biu_int_from_u64` 转成 `[0, 2^32)` 的非负 Int。编码前检查长度不超过 `INT_MAX`（murmur 的 `int len` 上限）。

理由：`hash_map` 的桶位协议就是低 32 位，未来接线只需从 Hash 结果取低 32 位；固定 seed 使测试与跨运行结果可复现，且不引入安全承诺。备选：64 位（x64_128）——用户选择 32 位；备选：对幅值哈希——正负同幅值会碰撞，降低区分度；备选：按 `$impl` 容量 / 指针哈希——数学相等但容量不同的 Int 会哈希不一致，违反规格。

### D7. `__op_table` 在 builtin init 中直接装配，一次挂接

在 `bigint.c` 新增 `biu_int_install_ops(state, intClass, funcMetatype, typeVarMetatype)`：

1. 构造一个**无名 `type_var`**（`extendType = BIU_TYPE_VAR_EXTEND_TYPE`、`type → builtin.TypeVar`、名称槽 NULL）作为共享的 `Self` 约束对象。
2. 对 14 个运算符逐个构造：函数描述对象（6 槽，`body[0]` 名称如 `builtin.Int.Add`、`body[3]` 指向 `biu_native`、`body[4]` 返回约束 = Self、`body[5]` 参数描述表 = arity 个 `(name, Self, NULL)`）→ 函数对象（2 槽，`type` = 描述对象、`body[0]` self = NULL、**`body[1]` Self 上下文 = `intClass`**）。
3. 构造长度 `BIU_OP_COUNT` 的 `biu_tuple` 表，槽全 NULL；每个被重载的槽填入 `(Self, Self, fn)`（二元）或 `(Self, NULL, fn)`（一元），`Index`（0）与 `LogicNot`（2）保持 NULL。
4. 全部装配完成后**一次性**写 `intClass->body[BIU_CLASS_OP_TABLE_FIELD]`；任一步分配失败 → 释放 / unpin 已建对象、保持槽为 NULL、返回（与 `biu_int_install_prefill` 的「失败即降级」一致）。

构造期对象一律 `pin=true`，挂接完成后按「表 → 列表 → 函数对象 → 描述对象 → Self」的可达关系 `unpin`；调用点放在 `builtin.c` 的 closure 挂接之后，此时 `intType` 已经由 module closure 可达。

理由：**原子性**——不会出现「部分槽已注册、部分失败」的半成品表；也不依赖 `biu_op_impl_add` 入口的 `ctx->error = NULL` 语义（那会掩盖 init 早期错误）。备选：逐个调用 `biu_op_impl_add`——复用校验，但每次清错、失败后留下部分表，且要求额外区分一元 / 二元约束装配；本设计在测试里用 `biu_op_table_check` 校验最终表，获得同等保障。

### D8. `Self` 约束同时承担分派匹配与参数 / 返回校验

`__op_table` 条目的承载侧约束必须是 `Self`（`biu_call_op_at` 规则 3），因此条目统一用 `(Self, Self)` / `(Self, None)`。函数对象 `body[1] = intClass` 使 `biu_call` 步骤 3.1 把参数 / 返回约束里的 `Self` 解析为 `builtin.Int`：非 Int 操作数在调用协议层即被拒绝，运算结果也被校验为 Int。这避免在原生实现里重复做「结果是不是 Int」的检查，也保持与用户自定义 `@op` 完全相同的调用形态。

备选：条目直接写具体类型 `builtin.Int`——承载侧会因「约束不是 Self」被跳过，无法分派；备选：函数对象 `body[1]` 留空——`Self` 不消解，参数校验失败。

### D9. 错误、GC 与临时资源纪律

- 原语入口不清 `ctx->error`；失败置静态哨兵并返回 NULL（除 `biu_int_hash32` 返回 `false`）。失败前**不修改**输入实例；所有结果经 `biu_int_new` 构造（pin → 挂接 → unpin）。
- 原生包装先校验 `args` 是元组且槽数等于 arity（防御 `biu_call` 之外的手工调用），操作数经 `biu_int_impl_of` 取载荷（类型与不变量统一校验）。
- 每个 `malloc` 临时区在所有成功 / 失败出口成对释放；容量计算先做溢出检查；`biu_int_new` 失败时已建未挂接对象由其自身 unpin。
- 需要一次建立两个结果的原语（内部 `divmod`）先把第一个结果 `pin`，第二个建立后再按最终是否返回决定 `pin` 状态，避免两次分配之间的中间对象失去可达性。
- 结果未 pin 地与 `biu_int_new` 一致交调用方；运算符包装不额外 pin，`biu_call` 在返回约束校验前已把结果挂到 `callerFrame->value[BIU_FRAME_ARGS]`。

### D10. 测试策略

- `test/int_test.cpp` 用 **`mpz_t` 作为 oracle**（测试代码可用 GMP 高层接口：`mpz_import` / `mpz_export` 与 `mpz_add` / `mpz_tdiv_qr` / `mpz_and` 等），覆盖 API 与分派两条路径；重点包括跨 limb 进位、异号相消、多 limb 乘除恒等式、负数补码位运算、移位边界、除零 / 负移位 / 非 Int / 非法载荷。
- `biu_op_table_check` 验证最终表结构；`biu_call_op_at` 逐个运算符分派；`biu_compare` 验证六个比较符 → Bool；`Hash` 验证范围、等值一致性、容量无关与重复稳定。
- `test/builtin_test.cpp` 与 `Int.ClassObject` 更新：`__op_table` 非 NULL、16 槽、14 个条目、接口自检；closure 变量数保持 20。
- `test/exp_lowering_test.cpp` 增加 JIT 端到端：新示例 `grammar_test/exp/demo_int_ops.biu` 用模块级 `let` 绑定算术 / 位运算 / 比较结果，执行后从 module closure 读取 Int 载荷与 Bool 符号并对照预期；同时让既有 `demo_nested` / `demo_compare` 的 JIT 路径覆盖真实 Int 分派。
- 全量 `ninja -C build && ctest --test-dir build`（或项目既有构建命令）必须通过；文档中的用例计数同步更新。

## Risks / Trade-offs

- **`mpn_tdiv_qr` 的除数归一化前提**（最高位必须为 1）→ 忘记归一化会得到未定义结果：设计固定「左移 `clz` 位 + 余数右移还原」流程，并用多 limb 乘除恒等式、边界值（1 limb / 2 limb / 商 0 / 整除）对 `mpz_tdiv_qr` 逐项回归。
- **无限补码的 `N+1` 临时缓冲**：最坏约为两输入 limb 数之和，且有 3 份拷贝（两输入 + 结果）→ 先做容量上限与溢出检查；对大数位运算接受基线内存开销，暂不做原地优化。
- **Hash 只保证同 limb 宽度 / 同宿主语义下稳定**：规范编码已去掉容量与地址，但 limb 宽度随 GMP 配置变化 → 文档明确「无跨架构哈希契约」；不作安全或分布式一致性承诺。
- **`Self` 校验依赖函数对象 Self 上下文槽**：若未来 `biu_call` 的 Self 解析规则变化，内置运算符会一起失效 → 在 `Int.ClassObject` 中固化「description 约束为 Self、函数对象 `body[1] == intClass`」的结构断言，并有分派测试兜底。
- **`builtin.Int` 子类**：分派的 `Self` 会接受子类实例，但原语按「精确类」校验载荷，子类实例会置错 → 文档声明「运算符仅保证 `builtin.Int` 实例；子类不支持」，测试覆盖错误路径；不在本轮引入子类语义。
- **builtin init 中装配失败**：表保持 NULL、builtin 仍可用但 Int 运算符退化为报错 → 与既有 `install_prefill` 的失败策略一致；测试覆盖「未装配时 `biu_call_op_at` 置错」不回归。
- **文档漂移**：多处文档声明「Int 无 `__op_table` / 算术未实现」→ 任务中单列文档同步，并在验收时 grep 全仓残留表述。

## Migration Plan

- 纯运行期增量行为：不改 `$impl` 载荷、不改磁盘 / 缓存格式、不改 `biu_module$init$builtin` 的入口签名与 closure 变量数，无需数据迁移。
- 回滚 = 回退本变更；`__op_table` 回到 NULL 后，此前依赖 Int 运算符成功的行为会重新变为运行期错误（既有测试中相关断言同步回退）。
- 发布顺序：先完成原语与单元测试，再装配 `__op_table` 并跑 JIT 端到端，最后同步文档与用例计数。

## Open Questions

- `hash_map` 以 Int 为键的接入（取 Hash 结果低 32 位作为桶哈希）属于后续独立变更；本轮只冻结 Hash 的返回值协议。
- 十进制输出 / `to_i64` 与常量折叠可在本轮原语之上另开变更实现；不影响本设计的 API 与表结构。
- Hash 是否需要进程级随机 seed（抗碰撞攻击）留待安全需求出现时再评估；当前固定 seed 0 服务于可复现测试。
