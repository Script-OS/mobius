# Design

## Context

- 现有运算符协议（`docs/type_sys.md` §5.2）：`builtin.Operator` 的成员按 `op_enum.h` 固定编号；`class.__op_table`（`body[6]`）每个槽位是 `op_impl_list`（步长 3：左操作数类型 / 右操作数类型 / 实现）。`biu_op_impl_add` 从被 `@op` 标记函数的**参数约束**组三元组；`biu_call_op_at` 以操作数类型匹配并调用，`biu_compare` 是六个比较符的专用求值入口。
- `@op(Operator.<名>)` 只允许类体中的 `def`；参数个数 = arity、至少一个参数约束为 `Self`（`decorator.hpp`）。函数的返回约束已经存放在函数描述对象 `body[4]`，但当前**不参与**运算符注册。
- `builtin` 的导出变量由 `builtin_var_enum.h` 唯一定义（当前 20 项），`builtin.c` 按表构造 closure；前端 `scope.hpp` 与该名字表共用，`import.hpp` 另有一份 builtin 公开名字表。
- 约束：`Convert` 不能有 `commonExp` 语法；`builtin.Int` 的 `__op_table` 不应新增实现；现有运算符索引 / builtin 变量下标均为**尾部追加**约定，避免破坏生成代码中的立即量与既有测试。

## Goals / Non-Goals

**Goals:**

- 增加 `builtin.Operator.Convert`：唯一一个按**目标类型**分派的运算符，仅经显式入口求值。
- 支持 `@op(Operator.Convert)`：源类型类体中声明，1 个 `Self` 参数，返回类型即目标类型。
- 提供 `builtin.convert(obj, type)`：默认可见的内置函数，校验 type 后委托协议。
- 目标类型**精确匹配**、无隐式恒等回退；错误路径与 GC 纪律和既有运算符一致。
- 保持既有运算符（含 `builtin.Int` 的 14 项）行为与下标不变，只做尾部追加。

**Non-Goals:**

- 隐式转换、自动强制转换、转换链、转换缓存。
- 目标类型按可赋值性的宽松匹配（基类 / 接口扩展不算同一类型）。
- `builtin.Int` 或其它内置类型的 Convert 实现。
- `commonExp` 的 Convert 词形 / 优先级 / AST 节点。
- `__op_table` 的 MRO 合并（子类继承基类运算符）——沿用既有「只查源对象所属类」的行为。
- 转换的静态返回类型推导（`builtin.convert` 的返回约束为 `Any`，目标由运行期校验）。

## Decisions

### D1. `Convert` 尾部追加到 `builtin.Operator`，无语法形式

- `op_enum.h` 的 `biu_op_pos` 末尾追加 `BIU_OP_POS_CONVERT`（位置 22），`biu_op_index` 末尾追加 `BIU_OP_IDX_CONVERT`（索引 16）；`BIU_OP_POS_COUNT` 22 → 23，`BIU_OP_COUNT` 16 → 17。
- `biu_op_index_table` 末尾追加 `{BIU_OP_POS_CONVERT, "Convert", 1}`；前端 `op.hpp` 的 `opIndexNames` / `opIndexArities` 同序追加。
- `Convert` 不进入 `commonExp` 的优先级表 / AST / lowering；它不是 `Hash` 的变体，也不参与 `Compare` 协议。
- 源码中 `Convert` 只能写作 `Operator.Convert`（枚举成员）或 `@op(Operator.Convert)`；`convert(obj, type)` 是普通函数调用。

理由：尾部追加保证既有位置 / 索引 / 生成代码立即量不变；位置和索引两套编号由 `op_enum.h` 唯一定义，所有表按 `BIU_OP_COUNT` 定长，新增一项即可被 static_assert 和交叉表测试守住。

### D2. 重载声明在源类型类体中，返回类型就是目标类型

`@op(Operator.Convert)` 只允许出现在类体中的 `def` 上，且：

- 参数恰好 1 个，约束必须是 `Self`（被转换对象）；
- 声明的返回类型（函数描述对象 `body[4]`）就是目标类型；
- 不允许修饰 `__init__`；同一个 def 上 `@op` 至多一次（沿用既有校验）。

```
class A:
    @op(Operator.Convert)
    def to_b(x: Self) -> B:
        ...
```

`convert(a, B)` 查 `A` 的 `__op_table[Convert]`，按返回类型 `B` 选实现。**不查目标类 `B` 的表**，也不引入全局注册表。

理由：`@op` 的承载类就是实现所在的类；把转换声明在源类型上，与既有运算符「承载侧拥有表」的模型一致，且避免目标类型在定义时依赖源类型（减少循环依赖）。用户已确认此选择。

### D3. `op_impl_list` 复用左槽存放目标类型，保持 stride = 3

`Convert` 条目的布局为：

```
(targetType, NULL, impl)
   ↑           ↑
   目标类型     右操作数 = None（单操作数）
```

- **左槽**：声明返回类型（目标类型）；若声明为 `Self`，目标在分派时解析为源类型类自身（显式恒等重载）。
- **右槽**：保持 NULL（`Convert` arity = 1，没有第二个操作数）。
- **实现槽**：函数对象 / 函数描述对象。

因此 `BIU_OP_IMPL_STRIDE` 仍为 3，既有所有运算符条目、`biu_op_impl_list` 访问器与测试夹具不必改布局。备选「新增第 4 个 target 槽并把 stride 改为 4」模型更整齐，但会让全部既有条目 / 测试 / 文档改动，收益不足；备选「把目标放进右槽」会把「右操作数类型」语义弄得更隐晦。

`biu_op_impl_add` 对 `index == BIU_OP_IDX_CONVERT` 特判：

1. arity 必须为 1、参数表恰 1 项、参数约束为 `Self`；
2. 读取 `desc->body[BIU_FUNC_RET_FIELD]`（经 `biu_slot_ptr`），要求非 NULL 且是类型对象（`biu_is_type_object`）；
3. 以 `(returnConstraint, NULL, fn)` 追加，而不是普通的 `(Self, NULL, fn)`。

`biu_op_table_check` 对 Convert 槽位放宽「左槽必须为 Self」：要求左槽非 NULL 且是类型对象（可为 Self）、右槽必须 NULL、实现槽合法；其它一元运算符仍要求左槽 Self、右槽 NULL。

### D4. 专用分派 `biu_call_convert`，`biu_call_op_at` 拒绝 Convert

新增（`type_sys.h` / `type_sys.c`）：

```c
biu_ptr biu_call_convert(runtime_ctx *ctx, biu_ptr obj, biu_ptr targetType);
```

执行：

1. 校验 `ctx` / `ctx->state` / `ctx->callerFrame`、`obj` 非 NULL、`targetType` 是非 NULL 的具体类型对象（拒绝 `builtin.None`、普通实例与未解析 `type_var`）。
2. 求源对象所属类：`biu_class_of(biu_self_type_of(obj))`；取不到类或 `__op_table[Convert]` 为 NULL → 无匹配 → 置错返回 NULL。
3. 逆序遍历 `op_impl_list`：要求右槽 NULL（结构不符 → 置错）；左槽为 `Self` 时解析为源类型类，否则保持声明类型；用**类型精确相等**谓词与 `targetType` 比较。
4. 命中后用与 `biu_call_op_at` 相同的类方法调用形态：实现为函数对象则直接作 callee，为函数描述对象 / 类型特化则包一层函数对象；构造 1 槽实参元组（`obj`）并 `biu_call`；实参元组调用后 unpin。
5. 调用结果必须满足 `targetType`（`biu_obj_is_type`），否则置错返回 NULL；成功返回结果。

**精确相等谓词**：`a == b`（同一类型对象）或 `biu_type_is_type(ctx, a, b) && biu_type_is_type(ctx, b, a)`（互相扩展 = 同一类型）。这使两个分别构造但结构相同的 `type_spec` 也视为同一目标，同时类类型仍按身份精确匹配；接口按项目的结构化定义，结构相同的接口视为同一类型（在文档中注明）。不满足互相扩展的基类 / 子类关系不会被选中。

**为什么拒绝 `biu_call_op_at` 的 Convert**：该入口只有 `(op, left, right)`，没有目标类型；若 Convert 条目的左槽是 `Self`（显式 `-> Self`），现有 arity-1 匹配可能误命中并在无目标的情况下调用实现。因此 `biu_call_op_at` / `biu_call_op` 在入口显式拒绝 `BIU_OP_IDX_CONVERT`（置错），Convert 的唯一运行期入口是 `biu_call_convert` / `builtin.convert`。

### D5. `builtin.convert(obj, type)` 作为新的 builtin 导出变量

- `builtin_var_enum.h` 尾部追加 `BIU_BUILTIN_CONVERT`（索引 20），`BIU_BUILTIN_COUNT` 20 → 21；`builtin_var_name` 返回 `"convert"`。
- `builtin.c` 构造一个函数对象：
  - 描述对象 6 槽：`body[0]` = `builtin.convert`，`body[3]` = 原生函数 `biu_builtin_convert`，`body[4]` = `builtin.Any`（返回约束），`body[5]` = 2 项参数描述表 `(obj: Any, type: Any)`；
  - 函数对象 2 槽：`type` = 描述对象，self / Self 上下文均为 NULL；
- `biu_builtin_convert`（`builtin.c` 内 static BIU_FN）：
  - 校验 `args` 为 2 槽元组；
  - `type` 实参必须非 NULL、`extendType != 0` 且不是 `BIU_TYPE_VAR_EXTEND_TYPE`（具体类型对象）；
  - 委托 `biu_call_convert(ctx, obj, type)`；失败返回 NULL（错误由下游置）。
- closure 按 `builtin_var_enum.h` 的顺序填充；`import.hpp` 的 builtin 公开名字表尾部追加 `convert`。由于 `scope.hpp` 从同一枚举建名字表，`convert` 默认可见（无需 `import builtin`）。

备选：把 convert 做成 `builtin` 模块的成员（`builtin.convert`）——本项目 builtin 函数（如 `op`）都是导出变量，不是成员索引，因此采用导出变量。

### D6. 错误、GC 与返回约束纪律

- `biu_call_convert` 不清 `ctx->error`（与 `biu_call_op_at` 一致）；失败置静态哨兵并返回 NULL。
- 无匹配、目标非法、表结构非法、实现返回类型不符、`biu_call` 自身失败 → 一律 NULL + error；不静默返回 `None`。
- 入口不修改 `obj`；实参元组 pin=true 创建、`biu_call` 后 unpin；描述对象形态的实现包一层函数对象的处理与 `biu_call_op_at` 相同，失败出口逐一 unpin。
- 返回结果未 pin，与其它运算符一致由调用方（`biu_call` 的返回约束校验 / 生成代码的帧槽）保活。
- `biu_op_impl_add` 的 Convert 校验失败时不写入表；`biu_op_table_check` 对 Convert 的特殊规则与普通运算符一起守住结构不变量。

### D7. 测试策略

- 枚举 / 索引 / 前端名字表：23 个位置、17 个索引、`Convert` = 位置 22 / 索引 16 / arity 1；`biu_op_index_table` 与 `op.hpp` 逐项一致；`biu_op_symbol_at(BIU_OP_POS_CONVERT)` 可取到符号。
- 注册：手工构造 class + 调用 `biu_op_impl_add`，验证 Convert 条目为 `(目标类型, NULL, fn)`、`biu_op_table_check` 通过；参数个数 / 无 Self / 返回 None / 非类体等错误由前端 / 运行期分别覆盖。
- 分派：mock 源类声明两个目标（B、C）+ 同目标重复登记，验证精确匹配、逆序优先、`biu_call_convert` 的实参 / Self 上下文 / 结果；无匹配 / 目标非类型 / `biu_call_op_at(Convert)` 拒绝。
- builtin：closure 21 变量、`convert` 函数形状（2 参数、返回 Any、默认可见）、`biu_call` 调用成功 / 目标非类型 / arity 错误；`import.hpp` 公开表与真实 init 对表。
- 端到端：`@op(Operator.Convert)` 的类定义 + `convert(obj, Target)` 的 JIT 执行（新示例 + `ExpLowering` 用例），验证实际返回目标类型实例；再跑 `builtin.Int` 的既有 14 项运算符回归。
- GC：两轮回收后转换注册 / 实现仍可用，转换结果与回收前一致。
- 全量 `ctest`；文档与测试计数同步。

## Risks / Trade-offs

- **精确相等对 `type_spec` / 接口的语义**：使用「互相扩展」作为同一类型；两个结构相同但分别构造的 type_spec / interface 会匹配，而类仍按身份。若未来要求 type_spec 按指针身份，需改 `biu_type_is_type` 的相等谓词并补测试；本轮在文档中明确。
- **源类表 vs 继承**：`convert` 只查源对象所属类的表；基类声明的 Convert 对子类实例不可见（与既有运算符一致，但可能反直觉）→ 文档注明，MRO / 基类表合并留后续变更。
- **无隐式恒等回退**：`convert(x, T)` 在 `x` 已是 `T` 时仍要求显式重载，用户可能期望恒等；这是明确选择，文档与测试覆盖。
- **尾部追加的计数扩散**：`Operator` 22→23、`__op_table` 16→17、builtin 20→21；多处 static_assert / 表长 / 文档 / 测试需要同步，容易漏改 → 由 `op_enum.h` / `builtin_var_enum.h` 的 static_assert、`OpDecorator.NameTable` 交叉表与 `Builtin.ClosureVariables` / `OperatorSymbols` 守护。
- **`builtin.Int` 的 static_assert**：`bigint.c` 目前断言安装 `BIU_OP_COUNT - 2` 项；新增 Convert 后必须改成 14 / `BIU_OP_COUNT - 3`，否则编译失败或槽位数错误 → 测试 `Int.ClassObject` 断言 Convert 槽为 NULL、其余 14 项不变。
- **返回类型只在运行期校验**：`@op(Convert)` 的返回表达式在类定义时求值，若求值结果不是类型对象或为 `None`，注册期置错；编译器不做静态类型检查，错误在类初始化 / 运行时暴露。
- **函数名 `convert` 的遮蔽**：作为 builtin 默认可见变量，模块作用域同名绑定会遮蔽它；与既有 builtin 变量一致，无需特殊处理。

## Migration Plan

- 纯尾部追加：既有 `Operator` 位置 / `__op_table` 索引 / builtin 变量下标全部保持不变；仅新增最后一项，生成代码中的立即量无需重排。
- 需要同步更新的是表长（16→17、20→21）、static_assert、前端名字表、文档与测试；无磁盘 / 缓存 / 序列化格式变化。
- 回滚 = 回退本变更；`Convert` 与 `convert` 消失，既有运算符 / builtin 变量下标不变。

## Open Questions

- 子类实例是否应继承基类 `__op_table` 的 Convert 条目（MRO / 表合并）属于既有运算符模型的独立问题，留后续变更；本轮按「只查源对象所属类」实现。
- `type_spec` / 接口的「同一类型」是否需要收紧为结构指纹或指针身份，留待类型系统对类型相等给出统一谓词时再评估。
- 转换链 / 自动转换 / 转换缓存是后续独立能力，本轮不引入。
