# Mobius 类型系统参考（type_sys）

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt` 的类型系统约定层）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biu_rt/type_sys.h` / `type_sys.c`，动态库目标 `biu_rt`。类型检查辅助（`biu_obj_is_type` / `biu_type_is_type`）实现于 `type_sys.c`；`biu_call` 的参数类型检查调用 `biu_obj_is_type`（见 [call.md](runtime/call.md) §4.2）。
> 运行时整体定位见 [runtime.md](runtime/runtime.md)；builtin 内置模块（一般对象布局、builtin 中的对象细节、两个标准接口）见 [builtin.md](builtin.md)；GC 底层对象结构（六类型、三色标记、pin/unpin）见 [gc.md](runtime/gc.md)；虚拟栈帧 / closure / var_desc / 函数对象的布局见 [layout.md](runtime/layout.md)；函数调用协议见 [call.md](runtime/call.md)。

---

## 1. 定位与总览

**类型系统**是 `biu_rt` 中规定「类型」如何表示与判定的约定层：它定义各**类型对象**（class / 函数描述对象 / 类型特化对象 / 类型占位符 / 枚举 / 符号量 / 接口 / 类型表达式 / 特殊类型）的布局、扩展（is-a）关系语义、类型特化（type_spec）与占位符消去（fill_type_var）流程、类型替代（vTable）机制，以及若干构造/判定辅助函数。

本文档的「**类型**」指满足下述布局约定的对象：

- 类型由 `biu_object`（或其扩展形态）描述，**`extendType` 不为 0**（特殊类型 NULL / Any 的处理见 §14）；
- 类型的 `type` 字段指向其「类型的类型」（metatype），如 class 对象的 `type` 指向 `builtin.Class`。

**对象归属（重要）**：

- **函数描述对象**、**参数描述对象**是类型系统的一部分（§2、§4），自 [layout.md](runtime/layout.md) §5 迁入本文档；[layout.md](runtime/layout.md) 仅保留函数对象布局（§5.1）与交叉引用。
- **函数对象**（可调用对象：`type` 指向函数描述对象）**不是类型系统的组成部分**——它只是类型为「函数描述对象」的普通 `biu_object` 实例，布局见 [layout.md](runtime/layout.md) §5.1。

**模型变更（无「类型特化函数对象」）**：

- 不存在「类型特化函数对象」这一独立对象形态。**类型特化时，函数对象的 `type` 变为一个类型特化的函数描述对象**——即一个 `type` 指向 `builtin.TypeSpec`、`body[0]` 携带特化实参、`body[1]` 指向原始函数描述对象的类型对象（§7）。
- 因此函数对象的 `type` 有两种合法取值：普通函数描述对象（`type` → `builtin.Func`）或类型特化的函数描述对象（`type` → `builtin.TypeSpec`，raw 为函数描述对象）。类型特化相关能力见 §7。

**builtin 元类型对象**（`builtin.Class` / `builtin.Func` / `builtin.TypeSpec` / `builtin.TypeVar` / `builtin.Enum` / `builtin.Symbol` / `builtin.Interface` / `builtin.TypeExp` / `builtin.Any` 等）的对象细节（成员名表、自指、None/Any 语义）见 [builtin.md](builtin.md) §3；本阶段经 **`runtime_ctx.builtins`**（biu_ptr 指向 builtin module 对象，经其 closure 变量环境**按名解析**锚点；`NULL` = 未注册 → 保守降级，见 §16.2；由 builtin 模块 init 入口填充，[builtin.md](builtin.md) §5.1）识别，**类型种类的识别全面改用 extendType 分派**（8 个互异常量，见 §16.1），不依赖注册表。

## 2. 函数描述对象

函数描述对象是**类型**，描述一个函数（或其特化形态）的签名与实现：

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_FUNC_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.Func`（§6） |
| `body[0]`（`BIU_FUNC_NAME_FIELD`，对应成员名 `__name`） | `biu_bytes`，存储**完整类型名**（§15 规则） |
| `body[1]`（`BIU_FUNC_CLOSURE_FIELD`，对应成员名 `__closure`） | **函数定义时的 closure**（闭包捕获环境，见 [layout.md](runtime/layout.md) §3；无捕获可为 NULL） |
| `body[2]`（`BIU_FUNC_SPEC_DESC_FIELD`，对应成员名 `__spec_desc`） | **类型特化参数描述**：`biu_tuple`，格式与**参数描述对象**一致（§4）；当函数没有任何特化参数时为 NULL |
| `body[3]`（`BIU_FUNC_PTR_FIELD`，对应成员名 `__ptr`） | `biu_native`，储存**实际的函数指针**（`BIU_FN`） |
| `body[4]`（`BIU_FUNC_RET_FIELD`，对应成员名 `__ret`） | **返回值类型**（NULL = `builtin.None` 严格约束：仅 NULL 通过；无约束显式用 Any）。**由调用协议在返回点强制**（[call.md](runtime/call.md) §4.2.1 步骤 9：先按特化实参消解、再 `biu_obj_is_type` 判定），因此**可调用**描述对象必须由构造方显式声明该槽；唯一留 NULL 的正确情形是「该函数恒返回 None」（如 `builtin.Int.__prefill`）或对象**不可调用**（`biu_func_type_new` 无函数指针） |
| `body[5]`（`BIU_FUNC_ARG_DESC_FIELD`，对应成员名 `__arg_desc`） | **参数描述对象**（§4；NULL = 零参数） |

> **笔误修正说明**：用户原始规格中「body[4]」出现两次。按 `builtin.Func` 的成员名表（见 [builtin.md](builtin.md) §3）修正为：`body[3]`=函数指针、`body[4]`=返回值类型、`body[5]`=参数描述对象。

- 槽位常量定义于 `type_sys.h`（`BIU_FUNC_*`）；`body[]` 槽位经 `object_set_field(..., FIELD_TAG_COMMON)` 写入，GC 自动标记。
- 供调用协议装配使用：`biu_call` 按 `BIU_FUNC_ARG_DESC_FIELD` / `BIU_FUNC_PTR_FIELD` 读取参数描述与函数指针（[call.md](runtime/call.md) §4）。

### 2.1 无实现函数描述对象的构造（`biu_func_type_new`）

`FuncType` 表达式（`{ 参数 -> 返回 }`，[grammar/exp.md](grammar/exp.md) §3）在运行期就是一个**无实现的函数描述对象**，由 ops 组件的原语构造（`src/biu_rt/ops.h` §9）：

```c
biu_ptr biu_func_type_new(runtime_ctx *ctx, biu_ptr param_types, biu_ptr ret_type);
```

- `param_types`：`biu_tuple`，元素为类型对象（NULL 或 `extendType != 0`），可为空元组；按序展开为**参数描述对象**（stride 3：名字槽 **NULL**＝参数无名称、类型槽＝对应元素、默认值槽 NULL）；
- `ret_type`：返回类型（同样须为类型对象）；
- 结果：`biu_object`，`extendType = BIU_FUNC_EXTEND_TYPE`、`type` → `builtin.Func`、`body[2]`（泛型特化参数描述）与 `body[3]`（函数指针）**为 NULL**、`body[4]` = `ret_type`、`body[5]` = 参数描述对象。

**函数类型 ≠ 函数实现**：`body[3]` 为 NULL 意味着 `biu_call` 会报「函数指针缺失」——函数类型表达式产出的是**类型**，不可直接调用。它在类型判定中的行为与其它函数描述对象一致（§3 的参数逆变 / 返回协变规则照常适用）。

### 2.2 有实现函数描述对象的构造（`biu_func_new`）

`def` 语句（[grammar/def.md](grammar/def.md) §4）在**定义点**装配一个**有实现**的函数描述对象，
并把它包成函数对象。运行期入口（`src/biu_rt/ops.h` §13）：

```c
biu_ptr biu_func_new(runtime_ctx *ctx, biu_ptr name, biu_ptr spec_desc, biu_ptr arg_desc,
                     biu_ptr fn_native, biu_ptr ret_type, biu_ptr closure);
```

- `name`：`biu_bytes`，函数名（写入 `body[0]`）；
- `spec_desc` / `arg_desc`：类型特化参数描述 / 参数描述对象，NULL 或长度是 `BIU_PARAM_STRIDE`
  整数倍的 `biu_tuple`（分别写 `body[2]` / `body[5]`）；
- `fn_native`：`biu_native`，包着**函数体地址**（`BIU_FN`，写 `body[3]`）——由
  `biu_native_new(ctx, fn_ptr)` 从裸指针包出；
- `ret_type`：返回值类型（写 `body[4]`；NULL = `builtin.None` 严格约束）；
- `closure`：**定义处 closure**（写 `body[1]`，闭包捕获环境）；NULL 表示定义处没有 closure。
- 结果：`biu_object`，`extendType = BIU_FUNC_EXTEND_TYPE`、`type` → `builtin.Func`；
  返回的**函数对象**是另一个 `biu_object`（`body[0]` = self、`body[1]` = Self 上下文来源，
  非成员方法时均为 NULL，见 [layout.md](runtime/layout.md) §5.1）。

`closure` 槽是内层函数访问外层变量的**唯一**通道：`biu_callee_closure(ctx, callee)` 对函数
对象读的就是这个槽；它同时决定 `biu_closure_var_at` 能沿链读到哪一层
（[grammar/def.md](grammar/def.md) §5 的层模型）。

## 3. 函数描述对象扩展判定

对任意两个函数描述对象 `f1`、`f2`，若满足**如下全部条件**，则认为 **`f1` 是 `f2` 的扩展**（`biu_type_is_type(f1, f2)` 为真）：

1. **无默认值**：`f1`、`f2` 的每个参数都没有默认值（参数描述 `value[n*3+2]` 均为 NULL）。
2. **无命名可变参数**：`f1`、`f2` 都没有定义命名可变参数。
3. **可变参数**：如果 `f2` 定义了可变参数，则 `f1` 也定义了可变参数，并且 `f2` 可变参数的类型是 `f1` 可变参数类型的扩展。
4. **参数形态**，满足如下一条即可：
   - 两个函数参数数量一致；目标侧 `f2` 的参数名槽为非 NULL 时按序一致，为 NULL（函数类型字面量）时不比较参数名，参数按位置对应；
   - `f1` 定义了可变参数 / 命名可变参数，且 `f1` 的参数个数 ≤ `f2` 的参数个数，且 `f1` 中每个参数的名字都在 `f2` 中从 0 开始按序对应。
5. **参数约束（逆变）**：`f1` 和 `f2` 中按位置对应的参数，`f2` 参数的类型约束是 `f1` 参数的类型约束的扩展（`biu_type_is_type(f2.c, f1.c)`）。
6. **返回值（协变）**：`f1` 返回值类型是 `f2` 返回值类型的扩展（`biu_type_is_type(f1.ret, f2.ret)`）。

**零参数表示与参数名规则（已实现）**：`body[5]` 为 NULL（零参数 `def`）与参数描述对象为空元组（`{ -> T}`）按等价的零参数签名处理；非空但不是元组或长度不是 3 的倍数的参数表不兼容。目标侧 `f2` 参数名槽为 NULL 时不比较该位置参数名，参数按位置对应；目标侧具名时仍要求名称一致。该规则只作用于函数类型兼容；接口实例方法签名的完整判定仍要求参数名按序一致（§16.1 / [grammar/interface.md](grammar/interface.md)）。

> **约束槽位语义**（参数类型约束 / 返回值类型）：**C NULL = `builtin.None`（严格约束——仅 NULL 类型/值是它的扩展）**；**无约束不再用 NULL 表达，显式写 `builtin.Any`**（判定经 `ctx->builtins` 的 Any 锚点；见 §14 与 [roadmap.md](roadmap.md)）。

> **可变参数表示本阶段未定义**：可变参数在参数描述对象中的表示留空（见 §16）。涉及可变参数的判定分支（条件 3、条件 4 第二形态）保守按「无可变参数」处理——即条件 3 恒真（`f2` 无可变参数时无要求）、条件 4 仅取第一形态。

## 4. 参数描述对象

参数描述对象是**类型**（函数签名的一部分），是一个 `biu_tuple`：

- `value` 的长度是 **3 的倍数**，每个参数占 3 槽（`BIU_PARAM_STRIDE`）：

| 槽位 | 内容 |
|---|---|
| `value[n*3]`（`BIU_PARAM_NAME_OFF`） | `biu_bytes` 类型对象，描述**参数名** |
| `value[n*3+1]`（`BIU_PARAM_TYPE_OFF`） | 指向参数的**类型约束**（NULL = `builtin.None` 严格约束：仅 NULL 值通过；无约束显式用 Any） |
| `value[n*3+2]`（`BIU_PARAM_DEFAULT_OFF`） | `biu_native` 类型对象，指向一个 `BIU_FN` 实现，用于**产生参数默认值**（可为 NULL = 无默认值）；类型特化参数表的该槽同样被 `biu_type_spec` 用于尾部缺省填充 |

- 函数描述对象 `body[5]`（参数描述对象）与 class `body[2]`（类型特化参数描述）均采用本格式。
- 供 `biu_call` 参数装配（[call.md](runtime/call.md) §4）与 `biu_type_spec` 尾部缺省填充使用。

## 5. Class

### 5.1 定位

- **class 对象是类型**；class 是最为基础的类型，用于描述一个**带有具体实现的类型**——通常情况下，任何一个 `biu_object` 都会是一个实际 class 的实例。
- 一个具体的 class 通过一个 `biu_object` 对象描述；`type` 字段指向 `builtin.Class`（即 class 类型对象的类型）。**`builtin.Class` 本身也是一个 class 对象**（自指：`type` 指向它自身；细节见 [builtin.md](builtin.md) §3）。

### 5.2 布局

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_CLASS_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.Class` |
| `body[0]`（`BIU_CLASS_NAME_FIELD`，对应成员名 `__name`） | `biu_bytes`，**完整类型名**（§15 规则） |
| `body[1]`（`BIU_CLASS_CLOSURE_FIELD`，对应成员名 `__closure`） | 指向**定义时上下文的 closure** |
| `body[2]`（`BIU_CLASS_SPEC_DESC_FIELD`，对应成员名 `__spec_desc`） | **类型特化参数描述**：`biu_tuple`，格式与参数描述对象一致（§4）；当这个类没有任何特化参数时为 NULL |
| `body[3]`（`BIU_CLASS_MEMBER_INDEX_FIELD`） | **成员索引表**（§5.3），对应成员名 `__member_index` |
| `body[4]`（`BIU_CLASS_MIXINS_FIELD`） | **基类列表**：`biu_tuple`，每个元素按定义顺序指向特定 class——每个元素是类或类型特化的类，对应成员名 `__mixins` |
| `body[5]`（`BIU_CLASS_AST_FIELD`） | **特殊函数对象：成员预填充函数**（§5.5），对应成员名 `__ast` |
| `body[6]`（`BIU_CLASS_OP_TABLE_FIELD`） | **运算符重载表**（§5.2.1），对应成员名 `__op_table` |
| `body[7]`（`BIU_CLASS_CLASS_MEMBER_INDEX_FIELD`） | **类成员索引表**：格式同成员索引表（§5.3），用于定义当前类成员的索引信息，对应成员名 `__class_member_index` |
| `body[8+]`（`BIU_CLASS_MEMBERS_BASE` 起） | **代码实际定义的类成员**；注意类中定义的各种内部类型都应该作为类成员 |

- `builtin.Class` 的成员索引表需要描述一般 class body 0-7 的名称（成员名表见 [builtin.md](builtin.md) §3）。

### 5.2.1 `__op_table` 与 `op_impl_list`

`body[6]` 记录该 class 的**运算符重载**信息。这一节定义**数据模型**；检索与调用链路见 §5.2.2（`biu_call_op`）。

**运算符索引**：可重载运算符按 [exp.md](grammar/exp.md) §5.1 的固定顺序映射到连续索引 `0 .. BIU_OP_COUNT-1`。索引与枚举位置两套编号都由**零依赖头** `src/biu_rt/op_enum.h` 定义（`biu_op_index` 的 `BIU_OP_IDX_*` / 上界 `BIU_OP_COUNT` = 17；`biu_op_pos` 的 `BIU_OP_POS_*` / 上界 `BIU_OP_POS_COUNT` = 23），运行时与前端代码生成共用同一份，调用点不写裸数字（[exp.md](grammar/exp.md) §9.4）——

| 索引（`biu_op_index`） | 运算符 | `builtin.Operator` 枚举位置（`biu_op_pos enumPos`） | 操作数个数（`arity`） |
|---|---|---|---|
| `BIU_OP_IDX_INDEX`（0） | `Index` | `BIU_OP_POS_INDEX`（0） | 2 |
| `BIU_OP_IDX_NEG`（1） | `Neg` | `BIU_OP_POS_NEG`（1） | 1 |
| `BIU_OP_IDX_LOGIC_NOT`（2） | `LogicNot` | `BIU_OP_POS_LOGIC_NOT`（2） | 1 |
| `BIU_OP_IDX_BIT_NOT`（3） | `BitNot` | `BIU_OP_POS_BIT_NOT`（3） | 1 |
| `BIU_OP_IDX_MUL`（4） | `Mul` | `BIU_OP_POS_MUL`（4） | 2 |
| `BIU_OP_IDX_DIV`（5） | `Div` | `BIU_OP_POS_DIV`（5） | 2 |
| `BIU_OP_IDX_MOD`（6） | `Mod` | `BIU_OP_POS_MOD`（6） | 2 |
| `BIU_OP_IDX_ADD`（7） | `Add` | `BIU_OP_POS_ADD`（7） | 2 |
| `BIU_OP_IDX_SUB`（8） | `Sub` | `BIU_OP_POS_SUB`（8） | 2 |
| `BIU_OP_IDX_SHIFT_LEFT`（9） | `ShiftLeft` | `BIU_OP_POS_SHIFT_LEFT`（9） | 2 |
| `BIU_OP_IDX_SHIFT_RIGHT`（10） | `ShiftRight` | `BIU_OP_POS_SHIFT_RIGHT`（10） | 2 |
| `BIU_OP_IDX_BIT_AND`（11） | `BitAnd` | `BIU_OP_POS_BIT_AND`（11） | 2 |
| `BIU_OP_IDX_BIT_XOR`（12） | `BitXor` | `BIU_OP_POS_BIT_XOR`（12） | 2 |
| `BIU_OP_IDX_BIT_OR`（13） | `BitOr` | `BIU_OP_POS_BIT_OR`（13） | 2 |
| `BIU_OP_IDX_COMPARE`（14） | `Compare` | `BIU_OP_POS_COMPARE`（20） | 2 |
| `BIU_OP_IDX_HASH`（15） | `Hash` | `BIU_OP_POS_HASH`（21） | 1 |
| `BIU_OP_IDX_CONVERT`（16） | `Convert` | `BIU_OP_POS_CONVERT`（22） | 1 |

- 六个比较运算符 `LT` / `LE` / `GT` / `GE` / `EQ` / `NEQ`（`BIU_OP_POS_LT`..`BIU_OP_POS_NEQ`，即枚举位置 14..19）统一经 `Compare` 协议实现，**不占索引**：`biu_op_index_of_enum_pos` / `biu_op_index_of_name` / `biu_op_index_of_symbol` 对它们返回 `-1`；六个比较符的**求值入口**是 ops 组件的 `biu_compare`（`ops.h` §6 / [runtime.md](runtime/runtime.md) §2）：它把这些符号解析成一次 `Compare` 分派，再把 `builtin.Int` 结果的符号推导为 `builtin.Bool.True` / `False`。对 `EQ` / `NEQ`，若无匹配 Compare 或任一操作数为 None，按解包接口视图后的对象身份回退；`LT`/`LE`/`GT`/`GE` 仍要求匹配的 Compare。
- `Hash`（`BIU_OP_POS_HASH` / `BIU_OP_IDX_HASH`、`arity = 1`）是**仅用于运算符重载**的成员：`biu_op_index_of_*` 对它返回 `BIU_OP_IDX_HASH`，但它在 `commonExp` 中**没有语法形式、不参与运算优先级排序**（[exp.md](grammar/exp.md) §5）——运行期唯一入口是 `biu_call_op(ctx, Hash符号, 被哈希对象, NULL)`。**哈希协议已定义**：返回 `[0, 2^32)` 的非负 `builtin.Int`（规范编码 = 符号码 + 小端 limb 字节，MurmurHash3 x86_32、固定 seed 0；等值 ⇒ 同哈希，与容量 / 实例身份 / GC 周期无关；无跨架构契约）；`builtin.Int` 的实现已由 builtin init 装配。`hash_map` 消费方接线仍留后续。
- `Convert`（`BIU_OP_POS_CONVERT` / `BIU_OP_IDX_CONVERT`、`arity = 1`）同为**仅用于运算符重载**的成员：没有 `commonExp` 语法；与其它一元运算符不同，它的 `op_impl_list` 组左槽是**目标类型**（声明返回类型），右槽为 `None`，实现槽为函数对象 —— 求值入口是 §5.2.3 的 `biu_call_convert`（需要目标类型，不能走 `biu_call_op`）。
- 表本身为 `src/biu_rt/type_sys.c` 的 `biu_op_index_table`（`biu_op_desc { biu_op_pos enumPos; const char *name; int arity; }`），表项顺序即索引；`biu_op_index_of_name` 同时接受短名（`"Add"`）与完整类型名（`"builtin.Operator.Add"`）。

**格式不变量**：

1. `__op_table` 是一个 `biu_tuple`，长度**恰为** `BIU_OP_COUNT`（`biu_op_index` 的上界成员，= 17）；第 `i` 项对应索引 `i` 的运算符。
2. 每一项要么是 **NULL**（该运算符**完全没有**被重载），要么是一个 `op_impl_list`。
3. `op_impl_list` 也是一个 `biu_tuple`，长度是 `BIU_OP_IMPL_STRIDE`（3）的**整数倍**；每 3 个元素为一组，描述一个重载实现：
   - `+BIU_OP_IMPL_LEFT_OFF`（0）左操作数类型；**Convert 例外**：目标类型（§5.2.3）；
   - `+BIU_OP_IMPL_RIGHT_OFF`（1）右操作数类型；Convert 同样必须为 `None`；
   - `+BIU_OP_IMPL_FUNC_OFF`（2）实现该运算符的函数对象（或函数描述对象）。
4. 每组中**至少有一个**操作数类型是 `Self`（不带名字的 `type_var`，§8）；**Convert 例外**：左槽是目标类型，可为具体类型或 `Self`，右槽必须为 `None`。
5. `arity == 1` 的运算符（`Neg` / `LogicNot` / `BitNot` / `Hash` / `Convert`）右操作数类型**必须为 `None`**（NULL）；其余运算符的右操作数类型必须是非 `None` 类型。
6. 一个 class 如果**完全没有重载任何运算符**，`__op_table` 可以为 **NULL**（整个槽留空）。

**校验入口**：

```c
bool biu_op_table_check(runtime_ctx *ctx, biu_ptr opTable);   // 表为 NULL → 合法（规则 6）
biu_ptr biu_op_impl_list(biu_ptr cls, int index);             // 取某项的 op_impl_list；未重载/越界/非 class → NULL
```

`biu_op_table_check` 逐条检查上述不变量，任一不满足即置 `ctx->error` 并返回 `false`；Convert 的合法条目形如 `(目标类型, NULL, fn)` 或 `(Self, NULL, fn)`（目标为 `Self` 表示显式恒等重载，分派时解析为源类）。

### 5.2.2 运算符重载分派与求值（`biu_call_op`）

```c
biu_ptr biu_call_op(runtime_ctx *ctx, biu_ptr op, biu_ptr left, biu_ptr right);
```

`op` 为 `builtin.Operator.<名>` 符号量（`biu_op_index_of_symbol` 可识别者），`left` / `right` 为左 / 右操作数。返回实现结果；失败返回 NULL 并置 `ctx->error`。

**匹配规则**（与 §5.2.1 的数据模型一一对应）：

1. **优先左表**：先在左操作数的 `__op_table` 中检索；无匹配且运算符为二元时，**反射**到右操作数的 `__op_table` 再检索。
2. **逆序匹配**：单个 `op_impl_list` 内按组**从后往前**扫描——后写入的组优先，可用作后续覆盖前面的同签名实现。
3. **承载侧约束须为 `Self`**：检索左表时组内左操作数类型必须是 `Self`；反射检索右表时组内**右**操作数类型必须是 `Self`。承载侧不是 class（原生值、元类型等）或该运算符项为 NULL → 该侧无候选（不置错）。
4. **另一侧按类型约束校验**：另一操作数须满足组内对应位置的类型约束（`biu_obj_is_type`，§16.1）；组内另一侧为 `Self` 时先解析为**承载侧操作数的当前类型**（`biu_self_type_of`，§8.2）再校验。
5. **`TypeVar` 消解**：实现作为**类方法**被调用——Self 上下文 = 承载实现的类本身，不指向操作数实例；参数描述对象里的 `Self` 由 `biu_call` 步骤 3.1 从**条目自身的 Self 上下文槽**完成消解（[call.md](runtime/call.md) §4.1）。因此条目按类方法存放（Self 上下文槽 = 所属 class，由代码生成 / builtin init 写入；用户类的 `__op_table` 由 `@op` 生成，`builtin.Int` 的 14 项由 builtin init 直接装配）；条目该槽为空时 `Self` 不消解，沿用「约束原样 → 类型检查失败」的既有路径（见下「已知限制」）。

查询接口 `biu_op_has_impl(ctx, opIndex, left, right, &error)` 复用上述匹配阶段（不调用实现、不装配 callee）：左表优先、二元运算符反射右表；返回是否找到匹配，无匹配不置错，畸形 `__op_table` 等结构错误置错。`biu_compare` 用它在 `EQ` / `NEQ` 分支先判断是否存在可匹配 Compare；无匹配或操作数为 `None` 时才按解包接口视图后的对象身份回退，排序四符仍直接走分派并要求 Compare。

**调用形态**（重载实现本质是类方法，按 `biu_call` 的成员方法格式调用，**分派不改写 self / Self 上下文槽**）：

| 情形 | Self 上下文槽 | 位置实参 |
|---|---|---|
| 二元，命中左表 | 条目自身（类方法 → 所属 class） | 2 个：左操作数、右操作数 |
| 二元，反射命中右表 | 条目自身（同上） | 2 个：左操作数、右操作数 |
| 一元（`arity == 1`，含 `Neg` / `LogicNot` / `BitNot` / **`Hash`**；`Convert` 见 §5.2.3） | 条目自身（同上） | 1 个：左操作数（`Hash` 即被哈希对象） |

即「把 Self 上下文计入参数表」时，二元运算符的 Mobius 函数签名为 3 个参数（Self + 左、右操作数），一元为 2 个参数（Self + 左操作数），与 [exp.md](grammar/exp.md) §5.1 的「不含 self：二元 2 / 一元 1」等价。反射只影响「在哪张表里检索」，不影响实参顺序。

**不改写 self / Self 上下文（无绑定副本）**：`op_impl_list` 中存的是**类级共享**条目，分派时**不做任何槽改写**：

- 条目本身是**函数对象** → 直接以该共享条目作 callee 调用（零分配、零改写）；嵌套 / 递归分派互不干扰，也不需要为每次分派分配副本；
- 条目是**函数描述对象 / 其类型特化**（无 self / Self 上下文槽，且按 `biu_call` 的 callee 约定不能直接调用）→ 新分配一个函数对象（`type` = 该描述对象，两槽留空）包一层后调用，调用结束即解除 pin 交 GC。这不是「绑定」，只补足 callee 形态。

（`biu_new` 直接改共享 `__init__` 函数对象的 self 槽属另一路径，见 §5.6。）

**输入与错误语义**：

- `ctx` / `ctx->state` / `ctx->callerFrame` 任一为 NULL → 返回 NULL（无法装配调用，`ctx == NULL` 时也无法置错）。
- `op` 不可识别（含**六个比较符号**——它们不占索引，§5.2.1）→ 置错返回 NULL。
- 操作数个数与 `arity` 不符（一元传了右操作数、二元缺右操作数）、`left == NULL` → 置错返回 NULL。
- 两侧均无匹配 → **置错返回 NULL**（不静默返回 `None`）。
- `op_impl_list` 长度非 3 的整数倍、命中的实现槽为 NULL 或非函数对象 / 函数描述对象 → 置错返回 NULL（属构建期缺陷，不静默跳过）。
- 本函数**不清除**既有 `ctx->error`（与 `biu_call` / 本文件其余函数一致；入口清零的约定属 `ops.*`）。
- **`Convert` 不接受本入口**：它缺少目标类型参数；`biu_call_op_at` / `biu_call_op` 对 `BIU_OP_IDX_CONVERT` 一律置错，必须使用 §5.2.3 的 `biu_call_convert`。

**已知限制**：

- 命名 `type_var` 作约束时落到 §16.1 步骤 12「仅恒等」，分派不会命中；类型特化对象作约束时按 §7.2 的结构等价规则判定。
- 实现参数描述里的 `Self` 依赖条目自身的 Self 上下文槽（类方法 → 所属 class）：条目该槽为空时不消解，字面写 `Self` 的约束按原样参与判定（即实例不通过）。
- `Compare` 可分派，且「`Compare` 结果 → 六个比较运算符」的推导**已实现**——求值入口是 ops 组件的 `biu_compare`（六个比较符号 → 分派 `Compare` → 取 `builtin.Int` 结果载荷 `size` 的符号 → `builtin.Bool.True` / `False`），见 `src/biu_rt/ops.h` §6 与 [runtime.md](runtime/runtime.md) §2；`builtin.Int` 自身已由 builtin init 装配 `Compare` 等 14 个原生实现，可直接参与比较（[runtime/bigint.md](runtime/bigint.md) §2.1）。
- `op_impl_list` 的构造 / 写入由生成阶段经 `biu_op_impl_add` 完成（`@op(Operator.<名>)` 声明，见 [grammar/class.md](grammar/class.md) §6.3）；运行期原语按实现函数的**声明参数约束**组三元组，并在写入前再次校验 arity 与 `Self`。**Convert 特判**：参数必须恰 1 个且为 `Self`，返回约束必须是非 NULL 类型对象，写入 `(返回约束, NULL, 实现)`（见 §5.2.3）。

### 5.2.3 类型转换分派（`biu_call_convert`）

```c
biu_ptr biu_call_convert(runtime_ctx *ctx, biu_ptr obj, biu_ptr targetType);
```

`Convert` 的唯一按目标类型分派入口（`builtin.convert(obj, type)` 的底层实现）。

**参数**：

- `obj`：被转换对象（非 NULL）；其所属类（`biu_class_of(biu_self_type_of(obj))`）承载 `__op_table[Convert]`。
- `targetType`：具体类型对象（非 NULL、`extendType != 0`、不是未解析的 `type_var`）。`builtin.None`（NULL）与普通实例不接受。

**匹配**：

1. 源类没有 `__op_table[Convert]` → 无匹配错误。
2. 逆序遍历 `op_impl_list`（后登记者优先）；右槽必须为 `NULL`（Convert 没有第二个操作数），左槽为目标类型；左槽为 `Self` 时解析为源类。
3. 左槽与 `targetType` 按**类型精确相等**比较：同一对象，或 `biu_type_is_type(ctx, a, b) && biu_type_is_type(ctx, b, a)`（互相扩展）。类仍按身份精确匹配；分别构造但结构相同的 `type_spec` / `interface` 视为同一类型。
4. 基类 / 子类 / 接口扩展等**单向**可赋值关系不匹配。

**调用与结果**：命中实现后按 §5.2.2 的类方法形态调用：Self 上下文 = 源类，`obj` 作为唯一位置实参，目标类型不作为实参传入；结果必须满足 `targetType`（`biu_obj_is_type` 且非 NULL），否则置错。**无隐式恒等回退**：即使 `obj` 已满足目标类型，也必须存在显式 Convert 重载；没有匹配 → NULL + `ctx->error`。

**错误与 GC**：`ctx` / `state` / `callerFrame` 缺失、目标非法、表结构非法、实现槽非法、实现失败或结果不符 → NULL + 置错；本函数不清除既有错误。实参元组 pin=true 创建、调用后 unpin；函数描述对象形态的实现包一层函数对象的处理与 `biu_call_op_at` 相同。

### 5.3 成员索引表格式

成员索引表是一个 `biu_tuple`，存储类实例**实际全部成员按顺序的索引信息**：

- 个数是 **2 的倍数**（`BIU_MEMBER_INDEX_STRIDE`）；
- `value[n*2]`（`BIU_MEMBER_INDEX_NAME_OFF`）是 `biu_bytes` 格式，描述成员名称；
- `value[n*2+1]`（`BIU_MEMBER_INDEX_TYPE_OFF`）指向一个类型，是成员的**类型约束**。对于一些 `extendType` 不为 0 的对象对应的类型，部分成员的约束可能是**全 F 值（无意义值）**；如果成员是一个函数，存储的应该是一个**函数描述对象**。
- 成员索引表的**第 0 项必须是 `__init__` 函数**。

### 5.4 类实例化流程（如何从类创建一个实例）

1. 创建一个空 `biu_object`，**按照（合并后的）成员索引表长度预留 body 长度**，指定 `type` 为当前类。
2. **后根序**执行成员预填充函数：`postorder(D) = postorder(各基类，按基类列表顺序) ++ [D]`，
   每个类**恰好执行一次**（菱形继承的共同基类只跑一次）；如果基类是类型特化的类，需要额外解算类型特化过程、消除占位符号。
   「已访问」集合用 pinned `biu_tuple`（一般 GC 对象）承载、按需翻倍扩容，不用裸堆内存 ——
   其中的 class 指针因此在整段预填充期间对 GC 可达。
3. 因为顺序是「基类 → … → 最派生类」，同名成员的**最后写者是最派生类**。
4. 调用这个新对象的 `__init__`；派生类未定义时**继承基类的 `__init__`**。

成员索引表在类定义点（`biu_class_new`）就完成**合并**：基类表按列表顺序在前、自身成员在后，
同名项只保留一项（槽位取首次出现）且约束信息由后出现者覆盖 —— 详见
[grammar/class.md](grammar/class.md) §3.1。

### 5.5 成员预填充函数

- 符合 `BIU_FN` 格式（三参，见 [call.md](runtime/call.md) §2）。
- `args` 实际参数：`[0]` 需要填充的实例、`[1]` **实际在实例化的类的成员索引表**（即使是在调用基类的填充函数，也应该使用派生类的索引表）。
- 行为：根据索引表找到成员的正确位置，执行类内初始化语句（**从实际代码中编译得到**）。
- 无返回值。
- **定义处 closure**：预填充函数对象在**类定义点**按与嵌套 `def` 同款规则取得 closure
  （本帧拥有自己的 closure → `biu_frame_closure(frame)`，否则 → `biu_callee_closure(callee)`），
  同一个值也写进类对象的 `body[1]`。预填充体自身不拥有 closure，读外层名字时沿
  `biu_callee_closure(自己)` 得到这条链 —— 因此类体内的初始化 / 装饰器表达式可以引用外层
  名字；捕获分析相应地把**类体**当作一次嵌套边界（[grammar/class.md](grammar/class.md) §7）。
- **self 绑定**：写 `def` 成员的实例槽时同时调用 `biu_func_obj_bind_self`
  （`grammar/class.md` §6），使该函数对象的 `body[0]` 指向正在填充的实例；类方法在写
  类成员时调用 `biu_func_obj_bind_self_type`，把 `body[1]`（Self 上下文）绑为所属
  class、`body[0]` 保持 NULL。函数值成员两槽均保持 NULL。

### 5.6 `biu_new`

运行时提供一个工具函数 `biu_new`：

```c
biu_ptr biu_new(runtime_ctx *ctx, biu_ptr callee, biu_ptr args, biu_ptr kwargs);
```

- 签名与 `biu_call` 一致（[call.md](runtime/call.md) §4）；其中 `args` / `kwargs` 是实际调用 `__init__` 的参数，`callee` 是需要实例化的类（可以是类，也可以是类型特化的类）。
- **裸泛型类**：若 `callee` 是 class 且 `body[2]` 为非空 `spec_desc` → 置错（`List()` / `C()` 非法，必须先写 `{}`）；`spec_desc` 为 NULL 或空元组的普通 class 不受限，`C()` 合法。
- 流程即 §5.4；实现于 `type_sys.c`（成员索引表消占位规则见 §8）。

### 5.7 扩展关系

从定义上来说，**类是其任意一个基类的扩展**（`biu_type_is_type(子类, 任一基类)` 为真；基类链遍历见 §16）。

## 6. `builtin.Func`

- `builtin.Func` 是一个 **class 对象**，是所有**函数描述对象**的类型的类型——所有函数描述对象的 `type` 指向 `builtin.Func`（§2）。
- `builtin.Func` 的对象细节（成员名表等）见 [builtin.md](builtin.md) §3。

## 7. 类型特化（type_spec）

### 7.1 定位

- **类型特化对象是类型**。
- 类型特化的行为类似于其他语言的泛型、模板等功能；不同的是，**mobius 语言的类型特化不会在编译期展开**，而是在语言内通过一个类型特化对象**同时携带特化参数和原始类型**，实现类似于 curry 化惰性求值的能力，让类的行为表现得像一个高阶函数。
- 函数、类都可以增加类型特化功能，体现为**类型特化的函数描述对象**、**类型特化的类**。注意：不存在「类型特化函数对象」——函数被特化时，是**函数对象的 `type` 变为一个类型特化的函数描述对象**（§1 模型变更）。

### 7.2 布局

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_TYPE_SPEC_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.TypeSpec` |
| `body[0]`（`BIU_TYPE_SPEC_ARGS_FIELD`） | 一个 `biu_tuple`，其每个元素也是 `biu_tuple`，描述**每一层带有类型特化作用域的特化实参** |
| `body[1]`（`BIU_TYPE_SPEC_RAW_FIELD`） | **原始类型**（class 或函数描述对象） |

> **成员名**：`builtin.TypeSpec` 的成员索引表为 NULL → 成员名**未定义**（[builtin.md](builtin.md) §3）。

> **ops 层访问（type_spec 对象本身作为目标，非实例）**：builtin.TypeSpec 无成员名表且 type_spec 对象无独立成员存储。**两条读路径同走目标替换**——`raw`（`body[1]`）为 class 时视同原始 class 对象：`biu_get` 按名解析（与 `get(raw, name)` 等价、读 raw 存储）、`biu_get_fast` 的 index 为 raw body 槽序直读（`fast(spec, i)` ≡ `fast(raw, i)`，越界按 raw size）；`__name` 等返回 raw 类对象名，**含实参的特化显示名如「List<Int>」无存储、不提供**；**spec 自身内部槽（0 = 分层实参、1 = raw）不经 ops 开放**。raw 非 class（func_desc 等）→ error。`biu_set`/`biu_set_fast` 按内部类型对象只读拒绝（含 iface 穿透写）。契约详见 `src/biu_rt/ops.h` §0/§1/§3。

分层语义：

- 仅**嵌套的类**需要多层；在函数内定义时，由于函数上下文已被特化，函数内直接定义的可特化类在特化时仍然只有一层。
- 每层特化实参，按照对应的参数表顺序存储实际类型；嵌套类如果中间有类不需要特化，也需要一层。例如 `A{} -> B -> C{}`，在特化 C 时实际是 2 层，分别存储 A、C 的特化参数。

**类型特化的等价关系（§16.1 步骤 6）**：两个 `type_spec` 等价，当且仅当原始类型对象同一、层数相同、每层实参数量与顺序相同，且对应类型实参相互等价。`type_spec` 实参递归应用本规则，其它类型实参沿用现有精确等价关系（互相扩展；class 保持对象身份）；原始类型一般是 class，也可以是函数描述对象。该关系不驻留、不规范化，两个等价特化仍是不同的运行期对象；默认值填充与层结构保持 §7.3 规则不变。

### 7.3 `biu_type_spec`

增加辅助函数 `biu_type_spec`（标准 `BIU_FN` 格式）：

```c
biu_ptr biu_type_spec(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);
```

- `callee` 是：类、函数描述对象、**函数对象**、类型特化的类（缺少最后一层）、类型特化的函数描述对象（缺少最后一层）；
- 输出结果是：类型特化的类（具有全部层）、类型特化的函数描述对象（具有全部层）；若 `callee` 是函数对象，则返回**保留 body（self / self_type 等）的新函数对象**，其 `type` 指向类型特化的函数描述对象；
- `args` 为 `biu_tuple`，按序提供本层的特化实参。

实参约束与缺省：

- 显式实参数 MUST ≤ `spec_desc` 参数数；多于参数数 → 错误。
- 每个显式实参 MUST 是类型对象（`biu_is_type_object`：NULL 或 `biu_object` 且 `extendType` 不为 0），且是约束类型的扩展（经 `biu_type_is_type` 检查）。
- 尾部缺失参数按序调用该参数 `BIU_PARAM_DEFAULT_OFF` 的默认工厂；工厂以 `(ctx, 定义对象, emptyTuple)` 调用（若 callee 是函数对象，`定义对象` 传该函数对象本身，使方法类型参数默认表达式能经其 self / self_type 上下文读取外层类类型参数；否则传 raw 定义对象），结果同样 MUST 是类型对象且满足约束。缺失参数无工厂、工厂置错、结果不合法 → 错误。`args` 固定为空元组，类型参数默认表达式不能访问同一声明已补齐的部分类型实参。
- 只允许省略尾部；不允许具名类型实参或中间空洞。无 `spec_desc` 时要求实参为空。
- 显式实参全部提供时 MUST NOT 调用默认工厂。

### 7.4 扩展关系

类型特化的类是**其原始类的扩展**（`biu_type_is_type(类型特化的类, 原始类)` 为真）；原始类型、层结构和实参结构等价的两个类型特化相互扩展（§7.2）；对基类链上的类型特化条目，按原始类型参与判定（§16 判定顺序）。

## 8. 类型占位符（type_var）与占位符消去

### 8.1 定位与布局

- **类型占位符是类型**。
- 用于在未完整定义类型的场景使用，比如：class 的基类表、class 成员索引表中的类型。
- 是一个 `biu_object`：

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_TYPE_VAR_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.TypeVar` |
| `body[0]`（`BIU_TYPE_VAR_NAME_FIELD`） | 一个 `biu_bytes`，存储对应的**参数名**；**不带名字（槽为 NULL 或空 `biu_bytes`）= `Self`** |

**`Self` 的占位符构造入口 `biu_self_type_var(ctx)`**（`src/biu_rt/ops.h` §9）：新建一个 `type` → `builtin.TypeVar`、`extendType = BIU_TYPE_VAR_EXTEND_TYPE`、名字槽 NULL 的 `biu_object`——即「不带名字的 `type_var`」，故 `biu_is_self_type` 对它恒真。声明点约束、模块初始化、类预填充和默认值 thunk 中的 `Self` 仍按每次求值新建该占位符；声明作用域的消解由 §8.3 的 `biu_resolve_param_constraint_envs` 承担，旧单环境路径仍由 §8.2 / `biu_resolve_param_constraint_self` 承担。

**方法体 `Self` 表达式的求值入口 `biu_self_type_value(ctx, callee)`**（`src/biu_rt/ops.h` §9）：callee 是带 `self` / `self_type` 上下文的函数对象时，经 §8.1 的 `biu_self_type_of` 返回当前原始 class（泛型类型特化取 raw class）；普通函数、无自身 Self 上下文的嵌套函数或非函数 callee 没有上下文，回退为 `biu_self_type_var` 创建的无名占位符，非函数 callee 不置错。代码生成由 `IrGenState::resolveSelfExpr` 控制该路径：仅用户 `def` 函数体为 true；嵌套 `def` / `class` / `interface` / `enum` 的定义点求值会临时关闭并恢复，模块初始化、类预填充和默认值 thunk 保持 false（[grammar/exp.md](grammar/exp.md) §9.5）。

**命名 `type_var` 构造入口 `biu_named_type_var(ctx, name, pin)`**（`ops.h` §9）：`name` 须为非空 `biu_bytes`；新建名字槽为 `name` 的 type_var 占位符，供 `def` / `class` 声明点保存类型参数。`pin=true` 使占位符在约束求值 / 函数或类对象装配期间保活，绑定完成后由 `biu_gc_unpin(ctx, value)` 解除（`unpinGCItem` 是 C 宏，不能直接出现在生成 IR 中；装饰器延迟绑定时交给 `DeferredBind` 在最终绑定后解除）。命名占位符与 `Self` 都经 `biu_is_self_type` 以「名字槽是否为 NULL / 空」区分。

**读取实际类型值（函数体 / 方法体 / 类预填充）**：

| 原语 | 说明 |
|---|---|
| `biu_func_type_arg(ctx, callee, index)` | 从当前函数对象的 `type_spec` 读取函数自身类型参数的实际值；未特化 / 越界 / 实参仍是占位符 → 置错 + NULL |
| `biu_class_type_arg(ctx, context, index)` | 从实例 / class / 类型特化类读取类类型参数的实际值；未特化 / 越界 / 实参仍是占位符 → 置错 + NULL |
| `biu_callee_self_context(ctx, callee)` | 当前函数对象的 Self / 类上下文来源：`self_type` 槽优先（类方法 / `@op`），否则 `self` 槽（实例方法 / `__init__`）；普通函数两槽为空 → NULL |
| `biu_self_type_value(ctx, callee)` | 用户函数体内 `Self` 表达式：按 callee 的函数对象 Self 上下文解析为当前原始 class；无上下文回退 `biu_self_type_var` 占位符；非函数 callee 不置错 |

代码生成在声明点用 `biu_named_type_var` 保存占位符；在函数 / 方法 / 预填充体入口用上面的读取原语把**实际类型对象**物化为 const 局部变量（被内层函数引用时落 closure 槽）。类特化身份经 `biu_class_env_of` 保留 `type_spec`（与 `biu_self_type_of` 的「降为 raw class」区分）。从 `C{Int}.m` 访问类方法时，`biu_get` 派生函数对象并把 `self_type` 设为 `C{Int}`（`biu_func_obj_derive_self_type`），`@op` / Convert 分派也按承载类的特化身份派生上下文。

**`Self`（当前类型）**：不带名字的 `type_var` 不表示泛型参数，而表示**当前类型**。判定入口 `biu_is_self_type(biu_ptr type)`；`biu_self_type_of(biu_ptr source)` 给出某个对象/类型对应的「当前类型」——

- class 对象 → 它自身；
- 类型特化的类 → 原始 class（递归 `biu_spec_raw`）；
- 普通实例 → 其 `type` 递归（因此实例的 `Self` = 其 class）；
- 其余（NULL / 其他类型对象）→ NULL（无法确定当前类型）。

解析结果统一是**当前类型对应的 class 对象**，从而 `biu_obj_is_type(实例, Self)` 可经 class 基类链正常判定。

> **笔误修正说明**：用户原始规格中「bultin[0]」应为 `body[0]`。

> **成员名**：`builtin.TypeVar` 的成员索引表为 NULL → 成员名**未定义**（[builtin.md](builtin.md) §3）。

### 8.2 `biu_fill_type_var` 占位符消去

定义一个辅助函数 `biu_fill_type_var` 执行**占位符消去流程**：

```c
biu_ptr biu_fill_type_var(runtime_ctx *ctx, biu_ptr env, biu_ptr target);
```

- 输入两个类型特化对象：`env`（环境类型特化对象，**已完成特化**）、`target`（需要被消去占位符的类型特化对象）；
- 返回结果是**消去结果**（消去结果应该是新创建的）；如果不能完全消去应该报错（返回 NULL 并置 `ctx->error`）。

消去规则（本阶段的精确化定义）：

1. `env` 与 `target` **层数必须一致**，否则报错。
2. **从内层向外层查找参数名**：先消最内层，再逐层向外。
3. **同层按位置对应为主**：`target` 第 i 层第 j 个实参为占位符 → 取 `env` 第 i 层第 j 个实参替换；`env` 对应实参仍为占位符 → 报错「无法完全消去」。
4. **名字校验仅最内层可得**：占位符的名字与该层 scope 的参数名表比对——最内层 scope 的参数名表 = target 原始类型的 `spec_desc`（§4 格式）；**外层 scope 的参数名表不随类型特化对象携带，本阶段仅按位置对应**（文档注明为后续工作）。
5. **不带名字的占位符 = `Self`（当前类型）**：跳过名字表查找，直接解析为当前类型对应的 class（§8.1 的 `biu_self_type_of(env)`）；无当前类型上下文（`env` 无法给出 class）→ 报错。
6. 复合实参（类型特化对象 / 类型表达式 / 接口）**递归消去**（含其中的 `Self`）。
7. 结果为**新建**类型特化对象（原始类型引用共享）；有占位符无法消去 → 报错。

`Self` 的**已知限制**：`biu_resolve_param_constraint`（`env == NULL`，即非特化的普通调用）**不解析**复合约束中的 `Self`（约束原样返回）；需要 `Self` 上下文的路径应改用

```c
biu_ptr biu_resolve_param_constraint_self(runtime_ctx *ctx, biu_object *env, biu_object *rawDesc,
                                          biu_ptr constraint, biu_ptr selfSource);
```

- `constraint` 恰为裸 `Self` 且 `env == NULL` → 返回 `biu_self_type_of(selfSource)`；
- `selfSource` 为 NULL（无当前类型）→ 裸 `Self` 原样返回，行为与调用原函数一致；
- `env != NULL`（特化调用）→ 走上面 1–7 的消去流程，`selfSource` 用于解析复合约束中的 `Self`；
- `biu_call` 以被调函数对象的 **Self 上下文来源**作为 `selfSource`：
  `biu_func_obj_self_source(fn)` = `body[1]` 非 NULL 时取它（类方法 → 所属 class），
  否则回退 `body[0]`（实例方法 → 实例）。`biu_func_param` 在函数体入口用同一来源解析
  参数约束中的裸 `Self`，保证声明约束与装配期判定一致。

> **签名说明（与计划的偏差）**：计划草案中为两参 `biu_fill_type_var(env, target)`；消去结果需要新分配（`createGCObject`），必须持有 `GCState`——故实际签名为 `biu_fill_type_var(runtime_ctx *ctx, biu_ptr env, biu_ptr target)`，`ctx` 提供 `state` 与错误标志。`biu_new` 对成员索引表的逐项消占位现在改走 §8.3 的递归类环境消解（不再走本节的旧位置化实现）。

### 8.3 两层参数约束消解与声明作用域

`biu_fill_type_var` 保持既有位置化 / 最内层名字校验语义（§8.2）。声明作用域内的类型参数（值参数约束、返回约束、类成员约束、成员写入与 `mixin` 实参）改走：

```c
biu_ptr biu_resolve_param_constraint_envs(runtime_ctx *ctx,
    biu_object *funcEnv, biu_object *funcRawDesc,
    biu_object *classEnv, biu_object *classRawDesc,
    biu_ptr constraint, biu_ptr selfSource);
```

- 两层环境：**函数自身特化环境**（`funcEnv` / `funcRawDesc`）优先，其次**外层类特化环境**（`classEnv` / `classRawDesc`）。
- 命名 `type_var` 按各自 raw 描述对象的 `spec_desc` 名字表查位置，从对应 env 最内层实参取值；因此占位符名不必等于被嵌套 `type_spec` 的参数名（例如类 `Box{E}` 的成员 `List{E}` 按 E 取，不要求 `List` 的参数名也是 E）。
- `Self`（无名字占位符）解析为 `selfSource` 的当前类型（`biu_self_type_of`）；`selfSource` 可为实例 / class / `type_spec`。
- 复合约束（`type_spec` / `type_exp` / 接口）递归消解；无占位符原样返回；失败置错返回 NULL。
- 类成员索引填充（`biu_new`）、`mixin` 实参、`biu_func_param`、调用装配（参数 / 默认值 / 返回值）统一使用该消解；`biu_fill_type_var` 保留给旧接口 / 测试，不改变其位置化语义。
- 类特化身份用 `biu_class_env_of` 保留 `type_spec`（不降为 raw class）；`biu_self_type_of` 仍按 §8.1 返回当前 class，供 `Self` 使用。
- 函数 / 类对象在声明点保存命名 type_var 占位符；函数体 / 方法体 / 预填充体入口通过 `biu_func_type_arg` / `biu_class_type_arg` 物化实际类型。类型参数名是 const 绑定，赋值在生成期被拒绝。
- 类型参数查找顺序为「方法自身类型参数 → 外层类类型参数」；同名时方法自身遮蔽类。嵌套函数捕获外层已物化的实际类型值，不按调用点重新特化。
- 类型参数限制：类型参数默认表达式仍由 `biu_type_spec` 的 `(ctx, 定义对象, emptyTuple)` 默认槽工厂补齐（不携带部分实参），因此同一声明的类型参数默认表达式不能引用该声明自身的类型参数；类型参数自身的约束也仍在定义点外层求值。外层声明的类型参数 / 方法的外层类类型参数可供默认表达式读取（见 [grammar/def.md](grammar/def.md) §6.1 / §7、[grammar/class.md](grammar/class.md) §5.3）。

## 9. 类型替代

### 9.1 定位

**一个类型的扩展类型的实例可以当作原类型的实例使用**（is-a 替换）。使用时应该构造一个 **`biu_iface`** 对象用于承载（结构见 [gc.md](runtime/gc.md) §2.2）：

- `data` 字段用于存储**实际的实例对象**；
- `vTable` 用于存储**字段映射表**，行为类似于虚表，用于描述成员的实际位置；`toType` 可以是 class / type_spec，也可以是接口对象（成员名表为接口描述表）；
- `interfaceType` 字段用于语言层接口约束视图：保存约束该值的接口类型对象。非 NULL 时 GC
  会遍历它，`biu_set` / `biu_set_fast` 用它查询接口成员的 `let` / `const` 标记。手工 / 旧视图
  （例如仅构造了 vTable 与 data 的内部测试对象）该字段为 NULL，按原有穿透语义处理。

### 9.2 vTable 数据格式

`vTable` 是一个 `biu_bytes`，`biu_bytes` 里的数据实际结构如下：

```c
struct {
    uintptr_t fromType, toType; // 指示是在哪两个类型间转换
    uint32_t refcount;          // 引用计数槽：头部后固定偏移 2*sizeof(uintptr_t)
                                //   bit 31 = cache-managed 标志；低 31 位 = 引用计数（活 iface 数）
    uint32_t field_index[];     // 成员实际索引
}
```

- 头部 `fromType` / `toType` 存储两个类型的指针值（**身份标识，不是 GC 引用**——GC 不遍历 vTable 字节内容）；`toType` 为 class / type_spec 时成员名表取其 class 成员索引表，为接口对象时取接口描述表（名字在偶数槽）；
- `field_index[]` 按 `toType` 成员索引表的成员顺序，存储每个成员在 `fromType` 实例中的实际索引；
- **引用计数槽 `uint32_t refcount`**（头部之后、`field_index[]` 之前，固定偏移 `2*sizeof(uintptr_t)`）：bit 31 = cache-managed 标志，低 31 位 = 引用计数（活 iface 数）。直接 `biu_vtable_create` 产物恒 0（未标记）；仅 `biu_vtable_get` 缓存前经 `biu_vtable_mark_cached` 置位（§9.4）。

### 9.3 成员索引示例

- 类型 B 是类型 A 的扩展；B 类型实例成员顺序是 `a\c\b`，A 类型实例成员顺序是 `a\b`。
- 那么将 B 类型实例当作 A 类型实例使用时：`fromType` 是 B，`toType` 是 A，数组内应该是 `[0, 2]`。

### 9.4 全局缓存与引用计数

**全局缓存已接线**：`runtime_ctx` 新增 `biu_object *vtableCache` 字段，指向一个 `biu_hash_map`（**pin=true** 保活，与 `ctx->builtins` 同一模式——runtime_ctx 是普通 C 结构体，GC 不扫描）；由 `biu_runtime_ctx_init` 在初始化时**立即分配**（无惰性创建，[call.md](runtime/call.md) §3）。`vtableCache == NULL` 只可能是「未调用 init / init 时 state 为 NULL / create OOM」——此时 `biu_vtable_get` **降级为不缓存直接创建**（缓存是优化而非必需）。

- **缓存键 = `biu_bytes`**，内容 = `(uintptr_t)fromType` + `(uintptr_t)toType` 的 memcpy 指针拼接（与 vTable 头部字节完全一致；key 是独立对象，先于 vTable 存在）。哈希/判等用 `biu_hash_map_hash_bytes` / `biu_hash_map_eq_bytes`（按内容，纯函数零分配）：相同指针对 → 恒命中同一条目；不同指针对 → 不同条目。
- **`biu_bytes *biu_vtable_get(runtime_ctx *ctx, biu_object *fromType, biu_object *toType)`**：命中 → 直接返回缓存 vt（**不做「rc==0 视为陈旧」的清理判断**——缓存条目 rc==0 只可能是「尚无 iface 引用的新鲜条目」；iface 死亡导致 rc 归 0 的条目已在**同一 sweep 的 IFACE 分支同步移除**，不存在陈旧 rc==0 条目残留）；未命中 → `biu_vtable_create` 生成并缓存，无效类型对 → NULL 且**不缓存失败**；set 失败仍返回 vt。
- **引用计数**（§9.2 编码）：`createGCIface` 末尾对 vTable `biu_vtable_retain`；`releaseGCItem` 的 IFACE 分支**按指针等值**匹配缓存条目（只做指针比较、不解引用——sweep 按分配序处理，死亡的非缓存 vTable 可能已先被释放；命中 = 缓存活条目，pin=true 必存活）→ `biu_vtable_release` → rc 归 0 → `biu_hash_map_remove` 移除条目（save/restore `callerFrame->value[BIU_FRAME_ARGS]` 保护在飞挂载）。**context 契约**：GCCollect/GCLoop 的 context 在「可能有 iface 被回收」时须为 `runtime_ctx *`；为 NULL / 非 runtime_ctx 时仅跳过引用计数维护（条目不删、rc 不减），正确性不受损。
- **接口视图生命周期**：语言层接口约束视图的 `interfaceType` 是 GC 引用，经 iface 遍历保活；`toType` 仍只是 vTable 头部身份值。视图存在时接口类型对象因此不会在缓存条目仍被引用期间消失；最后一个持有该 vTable 的视图死亡时按上述流程移除缓存条目。
- 4 个访问器（**size 守护** `size >= 2*sizeof(uintptr_t)+sizeof(uint32_t)` + **bit31 门控**，普通 bytes 恒安全 no-op）：

```c
uint32_t biu_vtable_refcount(const biu_bytes *vt); // 非 vTable 数据 / 未标记 → 0
void     biu_vtable_retain(biu_bytes *vt);         // 仅标记 vTable：+1（饱和 0x7FFFFFFF）
void     biu_vtable_release(biu_bytes *vt);        // 仅标记 vTable：-1（下限 0）
void     biu_vtable_mark_cached(biu_bytes *vt);    // 置 bit31
```

- 基础生成函数首参统一为 `runtime_ctx *ctx`（§16.1）：

```c
biu_bytes *biu_vtable_create(runtime_ctx *ctx, biu_object *fromType, biu_object *toType);
```

按 `toType` 成员索引表逐名在 `fromType` 成员索引表中定位，生成 `field_index[]`；成员缺失 → 返回 NULL（计数槽写 0，未标记 cache-managed）。

## 10. 枚举（enum）

- **枚举对象是类型**。
- 枚举对象是 `biu_object`：

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_ENUM_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.Enum` |
| `body[0]`（`BIU_ENUM_NAME_FIELD`，对应成员名 `__name`） | `biu_bytes`，**完整类型名**（§15 规则） |
| `body[1]`（`BIU_ENUM_SYMBOLS_FIELD`，对应成员名 `__symbols`） | `biu_tuple`，按顺序存储具体枚举值，每个元素是一个**符号量对象**（§11） |

- **枚举对象之间互相不是扩展**（除恒等外 `biu_type_is_type(枚举a, 枚举b)` 恒假）。
- `builtin.Enum` 是一个 class 对象，对象细节（成员名表等）见 [builtin.md](builtin.md) §3。

## 11. 符号量对象（symbol）

- **符号量对象是类型**。
- 符号量对象是 `biu_object`：

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_SYMBOL_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.Symbol` |
| `body[0]`（`BIU_SYMBOL_NAME_FIELD`，对应成员名 `__name`） | `biu_bytes`，**完整类型名**（§15 规则） |
| `body[1]`（`BIU_SYMBOL_ENUM_FIELD`，对应成员名 `__enum`） | 指向**包含符号量的枚举对象**（可为 NULL = 独立符号量，见下） |

判定规则：

- `biu_type_is_type(符号量对象, 包含符号量的枚举对象)` 结果为真。
- 一个符号量只会属于一个枚举对象。
- `biu_obj_is_type(符号量对象, builtin.Symbol)` 结果为真。
- `builtin.Symbol` 是一个 class 对象，对象细节（成员名表等）见 [builtin.md](builtin.md) §3。
- **用户 enum 的构造**：`enum E: A B` 经运行期原语 `biu_enum_new(name, symbol_names)`（`ops.h` §14，[grammar/enum.md](grammar/enum.md) §5）构造出 1 个枚举对象 + N 个符号对象，形状与 `builtin.Bool` / `builtin.Operator` **逐字段同构**：枚举对象 `type → builtin.Enum` + `extendType = BIU_ENUM_EXTEND_TYPE`，符号对象 `type → builtin.Symbol` + `extendType = BIU_SYMBOL_EXTEND_TYPE`、`body[1]` 指向该枚举。因此用户 enum 与 `builtin.Enum` 的关系是**实例 ↔ 元类型**，由 `biu_type_is_type` 的步骤 5b（`extendType != 0 && type == base`）判定；「符号量属于其枚举」由第 10 条判定。**本轮不新增或修改任何类型判定规则**。

**独立符号量**：符号量对象允许独立定义、不从属于任何枚举对象，此时 `body[1]` 是 NULL。

**同一性**：符号量创建时需要指定名字；但是即便名字相同，两个符号量也不认为是同一个符号（身份 = 指针同一性）；行为逻辑可以参考 JavaScript 的 `Symbol` 类型。

## 12. 接口（interface）

- **接口对象是类型**。
- 接口对象是 `biu_object`：

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_INTERFACE_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.Interface` |
| `body[0]`（`BIU_INTERFACE_NAME_FIELD`，对应成员名 `__name`） | `biu_bytes`，**完整类型名**（§15 规则） |
| `body[1]`（`BIU_INTERFACE_DESC_FIELD`，对应成员名 `__desc`） | **接口描述表**（见下） |
| `body[2]`（`BIU_INTERFACE_METHOD_SIGS_FIELD`，对应成员名 `__sigs`） | **方法参数签名表**（见下） |

**接口描述表**：

- 类型是 `biu_tuple`，数量是 **2 的整数倍**；
- `value[n*2]` 是 `biu_bytes` 类型，存储**成员名**；
- `value[n*2+1]` 是一个 **`biu_field`** 格式的指针（见 [gc.md](runtime/gc.md) §2.4）：**tag 部分描述这个成员的可读写性，指针部分指向成员的类型约束**（对方法成员该约束是**返回约束**）。支持这部分功能需要修改 `biu_tuple` 的 GC 遍历逻辑（见 [gc.md](runtime/gc.md) §3.4——tuple 槽位按「哨兵[原始值] → 墓碑 tag[原始值] → 掩码 → NULL[掩码后] → gc_gray」五步顺序处理，低 2 位 tag 被掩码掉；tag=2 已保留给 hash_map 墓碑，tag=1（CONST）掩码后正常标记，见 [hash_map.md](runtime/hash_map.md) §4）。

**方法参数签名表**：

- 类型是 `biu_tuple`，数量等于描述表的**成员数**（按成员索引对齐）；
- `value[i] == NULL` 表示属性成员；非 `NULL` 时是一个**参数描述表**（§4 的 `BIU_PARAM_STRIDE` 布局：参数名 / 类型约束 / 默认值槽），参数按源码顺序排列；
- 源码接口方法的默认值槽**恒为 NULL**（接口方法参数不接受默认值）。
- 方法成员的返回值约束仍留在描述表对应约束槽；实例方法判定据此比较完整签名。

- `builtin.Interface` 是一个 class 对象，成员名表为 `__name` / `__desc` / `__sigs`，对象细节见 [builtin.md](builtin.md) §3。

**描述表可读写性 tag 的语言层含义**：源码层 `interface` 定义的属性成员
（[grammar/interface.md](grammar/interface.md) §1.2 / §5.2）已落地其编码 —— `const` 成员
写 `FIELD_TAG_CONST`（1，只读）、`let` 成员写 `FIELD_TAG_COMMON`（0，可写）、方法成员恒写
`FIELD_TAG_CONST`。生成代码只传一个 `int64_t` 位掩码（第 i 位 = 成员 i 是否只读），tag 的
装配由原语 `biu_interface_new`（`src/biu_rt/ops.h` §15）完成，故 `$IR` 无需也无法构造
`biu_field`。注意 `biu_slot_ptr` 会掩掉 tag，因此 **tag 不参与 duck-type 判定**；它用于
语言层接口视图中 `biu_set` / `biu_set_fast` 的成员写入检查（[grammar/interface.md](grammar/interface.md) §5.5）。

**源码层构造路径**：`interface I: …` → `$IR/interface` → 代码生成调用
`biu_interface_new(ctx, name, desc, sigs, constMask)`，产物与本文件的
「`builtin.c` 的 `mkInterface` / `mkIfaceDesc` / `mkIfaceNoArgMethodSigs`」逐字段一致
（见 [grammar/interface.md](grammar/interface.md) §5.2）。`sigs` 为按成员索引对齐的签名表，
代码生成会把接口方法的参数名、参数约束和“无默认值”求值后传入。

**判定语义（duck-type）**：

- 接口的实际判断遵从 **duck-type** 原则：如果一个实例包含接口要求的**全部成员**，且属性成员满足类型约束、方法成员满足完整方法签名，就认为这个实例**满足这个接口的约束**。
- 实例方法签名比较：成员值必须是函数对象；参数数量与按序参数名一致；双方参数均无默认值；参数约束逆变；返回约束协变；`Self` 以被判定实例的类型解析后比较。方法成员不再把返回约束直接与函数对象值比较。
- 属性成员仍按成员值与类型约束判定；`let` / `const` tag 不参与判定。
- class/type 侧的接口检查（`biu_type_interface_check`）仍按类成员索引表的约束与描述表逐名比较，不切换到完整方法签名比较；内建 `Iterable` / `Iterator` 的类成员索引保持兼容。
- 语言层的接口类型约束会在运行期附加透明 **`biu_iface` 视图**：类型检查通过后保留接口上下文（`interfaceType` + vTable），非接口约束位置移除视图；类型判定、读取、调用和运算符仍按底层数据处理（[grammar/interface.md](grammar/interface.md) §5.5）。手工构造 `biu_iface` 仍用于较低层的类型替代验证（§9）。
- 可以通过 `biu_type_is_type` 来判断一个类型是否实现了一个接口，或者一个接口是否是另一个接口的扩展（§16 判定顺序）。

## 13. 类型表达式（type_exp）

- **允许定义类型表达式；类型表达式是类型**。
- 类型表达式是 `biu_object`：

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_TYPE_EXP_EXTEND_TYPE`（非 0） |
| `type` | 指向 `builtin.TypeExp` |
| `body[0]`（`BIU_TYPE_EXP_KIND_FIELD`） | 指向一个**枚举值**，可能是 union / intersection，表示联合类型 / 交叉类型，以下简记为 `|` 和 `&` |
| `body[1+]`（`BIU_TYPE_EXP_MEMBERS_BASE` 起） | 类型表达式的**组成**；类型表达式支持多个类型取联合 / 交叉 |

> **成员名**：`builtin.TypeExp` 的成员索引表为 NULL → 成员名**未定义**（[builtin.md](builtin.md) §3）。

**约束与扩展**：

- 对于 `A|B`（union）：要求类型满足 **A 的约束或 B 的约束**；只要是 **A 的扩展或者是 B 的扩展，就是 `A|B` 的扩展**。
- 对于 `A&B`（intersection）：要求类型**同时**满足 A 的约束和 B 的约束；**同时是 A 的扩展和是 B 的扩展时，才是 `A&B` 的扩展**。

两侧（类型侧 / 基类侧）的精确化规则见 §16 判定顺序（类型侧 union 按与、intersection 按或——充分条件，文档注明）。

## 14. 特殊类型

- **NULL 的类型是 NULL**（`builtin.None`）：**NULL 是所有类型的扩展**（类型判定语义：§16.1 步骤 1/2/3）；`builtin.None` 的对象细节（实际实现为 C NULL 等）见 [builtin.md](builtin.md) §3。
- **Any（顶类型）**：表示**任意类型都满足的约束**——**所有类型都是 Any 的扩展；只有 Any 是 Any 的扩展**（类型判定语义：§16.1 步骤 4/5）；`builtin.Any` 的对象细节见 [builtin.md](builtin.md) §3。
- **bool 是枚举**：bool 类型在 mobius 代码中表达为**枚举**，符号 `False` / `True`（`builtin.Bool.False` / `builtin.Bool.True`，对象细节见 [builtin.md](builtin.md) §3）。

> **无约束用 Any 表达**：类型判定函数中不再用 NULL 描述无约束；无约束显式写 `builtin.Any`（经 `ctx->builtins` 的 Any 锚点识别）。

## 15. 完整类型名规则

完整类型名（`biu_bytes`）由包名、模块名、作用域名、类型名构成，连接规则如下：

| 场景 | 示例 |
|---|---|
| `foo` 包，`bar` module，`fn` 函数名 | `foo.bar.fn` |
| `foo` 包，`bar` module，`fOuter` 函数内部定义的 `fInner` 函数 | `foo.bar.fOuter$fInner` |
| `foo` 包，`bar` module，`Outer` 类的内部类 `Inner` | `foo.bar.Outer.Inner` |
| `foo` 包，`bar` module，在函数 `fn` 中定义的类 `X` | `foo.bar.fn$X` |
| 临时匿名类型 | `<anonymous>` |

- 简单理解：作为包、module、class、enum、interface 的成员时，用 `.` 连接；作为**函数内定义对象**时，用 `$` 连接。
- 临时匿名类型直接记作 `<anonymous>`。

## 16. 实现状态与交叉引用

### 16.1 已实现（`src/biu_rt/type_sys.h` / `type_sys.c`）

| 能力 | 位置 | 说明 |
|---|---|---|
| 布局常量 | `type_sys.h` | 函数描述对象 / 参数描述对象 / 成员索引表 / class / type_spec / type_var / enum / symbol / interface / type_exp 的槽位与 extendType 常量 |
| `biu_is_type_object` | `type_sys.h`（内联声明） | 实参是否类型：NULL 或 `biu_object` 且 `extendType != 0` |
| `runtime_ctx.builtins`（biu_ptr） | `call.h` | builtin module 对象锚点（biu_ptr；**init 入口填充**，[builtin.md](builtin.md) §5.1）；消费点按规范变量名（Any / TypeVar / TypeSpec / TypeExp / Interface / Union / Intersection）经 module closure 变量环境解析（[builtin.md](builtin.md) §4）；`NULL` = 未注册 → 保守降级；其余元类型锚点由 extendType 分派取代 |
| extendType 分派识别 | `type_sys.h` | 8 个 `BIU_*_EXTEND_TYPE` 常量**互异**（FUNC=1 / CLASS=2 / TYPE_SPEC=3 / TYPE_VAR=4 / ENUM=5 / SYMBOL=6 / INTERFACE=7 / TYPE_EXP=8）；类型种类识别经 extendType 分派（`biu_is_class` 等 8 个辅助函数），与注册表无关 |
| `biu_type_is_type(ctx, type, base)` | `type_sys.c` | type 是否为 base 的扩展（判定顺序见下）；`ctx` 提供 `ctx->builtins` 锚点（NULL = builtin.None；无约束用 Any） |
| `biu_obj_is_type(ctx, obj, type)` | `type_sys.c` | obj 是否为 type 的实现（判定顺序见下）；`ctx` 提供 `ctx->builtins` 锚点 |
| `biu_resolve_param_constraint_envs(ctx, funcEnv, funcRawDesc, classEnv, classRawDesc, constraint, selfSource)` | `type_sys.c` | **两层**参数约束消解（§8.3）：函数自身 type_spec 环境 → 外层类 type_spec 环境；命名 type_var 按各自 raw 描述名的 `spec_desc` 查位置，复合约束递归消解，`Self` 解析为 `selfSource` 的当前类型；失败置错 |
| `biu_resolve_param_constraint(ctx, env, rawDesc, constraint)` | `type_sys.c` | 旧单环境兼容消解：type_var → 按名取 env 最内层实参（`biu_fill_named_var`）；复合 → 递归消去（`biu_fill_composite`）；其余 / 无占位 → 原样；等价于 `biu_resolve_param_constraint_self(..., selfSource = NULL)` |
| `biu_resolve_param_constraint_self(ctx, env, rawDesc, constraint, selfSource)` | `type_sys.c` | 旧单环境路径，另解析 `Self`（不带名字的 `type_var`）：`env == NULL` 时裸 `Self` → `biu_self_type_of(selfSource)`；`env != NULL` 时经 fill 流程递归解析复合约束中的 `Self`（§8.2） |
| `biu_is_self_type(type)` / `biu_self_type_of(source)` | `type_sys.c` | `Self` 判定与「当前类型对应的 class」求解（§8.1） |
| `biu_class_env_of(source)` | `type_sys.c` | 类特化身份：type_spec（raw 为 class）→ 自身；class → 自身；实例 → 其 type；其余 → NULL；不把 `type_spec` 降成 raw class |
| `biu_func_obj_derive_self_type(ctx, proto, selfType, pin)` | `type_sys.c` | 派生函数对象并把 Self 上下文槽设为指定类特化对象；共享原描述对象与 closure，self 槽置 NULL。只在承载侧是类型特化类（泛型类）时由类方法访问 / `@op` / Convert 分派使用，raw class 保持共享条目原样 |
| `biu_op_index_table` / `biu_op_index_of_enum_pos` / `biu_op_index_of_name` / `biu_op_index_of_symbol` / `biu_op_index_name` / `biu_op_arity_of_index` | `type_sys.c` | 可重载运算符 → 连续索引 `0..16` 的映射表与查询（§5.2.1；六个比较运算符无索引 → `-1`；`Hash` = 索引 15、`Convert` = 索引 16、arity 1，仅重载用） |
| `biu_op_table_check(ctx, opTable)` / `biu_op_impl_list(cls, index)` | `type_sys.c` | `__op_table` / `op_impl_list` 格式不变量校验与访问（§5.2.1） |
| `biu_call_op_at(ctx, opIndex, left, right)` | `type_sys.c` | 运算符重载分派与求值（§5.2.2）：查 `__op_table` → 逆序匹配 `op_impl_list` → 以类方法调用执行实现（操作数作位置实参、不改写 self / Self 上下文槽）；失败置错返回 NULL。**按索引入口**（`biu_op_index_table` 表序），生成代码用——索引是编译期常量，无符号量、无名字查找 |
| `biu_call_op(ctx, op, left, right)` | `type_sys.c` | 同上，以运算符**符号量**为入口：`biu_op_index_of_symbol` 解析后委托 `biu_call_op_at`；保留给测试 / 反射路径 |
| `biu_op_has_impl(ctx, opIndex, left, right, &error)` | `type_sys.c` | 只查询是否存在可匹配的 `__op_table` 实现（左表优先、二元反射右表，不调用实现）；无匹配不置错，结构错误置错并置 `*error`。查询不含 Bool LogicNot 特判 |
| `biu_compare(ctx, op, left, right)` | `ops.c` | **比较协议求值**（归属 ops 组件，`ops.h` §6 / [runtime.md](runtime/runtime.md) §2）：六个比较符号 → 分派 `Compare` → 取 `builtin.Int` 结果载荷 `size` 的符号 → 返回 `builtin.Bool.True` / `False` 符号量；`EQ`/`NEQ` 在无匹配 Compare 或操作数为 `None` 时按解包接口视图后的对象身份回退，排序四符仍要求 Compare；失败置错返回 NULL |
| `biu_type_spec(ctx, callee, args)` | `type_sys.c` | 类型特化（§7.3） |
| `biu_func_type_new(ctx, param_types, ret_type)` | `ops.c` | **无实现**函数描述对象的构造（§2.1；`FuncType` 表达式的落地原语，函数指针 / 泛型特化描述为 NULL） |
| `biu_self_type_var(ctx)` | `ops.c` | `Self` 占位符的构造（§8.1：名字槽 NULL 的 `type_var`）；声明点、模块 init、类预填充和默认值 thunk 使用 |
| `biu_self_type_value(ctx, callee)` | `ops.c` | 用户函数体内 `Self` 表达式的求值（§8.1）：callee 带 Self 上下文时返回当前原始 class，否则回退 `biu_self_type_var` 占位符；由 `resolveSelfExpr` 限定在用户 `def` 函数体 |
| `biu_named_type_var(ctx, name, pin)` | `ops.c` | 命名 `type_var` 占位符的构造（§8.1：名字槽 = 非空 `biu_bytes`）；声明点保存类型参数，pin 到绑定完成 |
| `biu_gc_unpin(ctx, value)` | `ops.c` | 解除 `biu_named_type_var` / 其他 pin 对象的 pin（`unpinGCItem` 宏的 IR 可调用包装）；返回 value，可忽略 |
| `biu_func_type_arg(ctx, callee, index)` | `ops.c` | 从当前函数对象 type_spec 读取函数自身类型实参（§8.1） |
| `biu_class_type_arg(ctx, context, index)` | `ops.c` | 从实例 / class / type_spec 读取类类型实参（§8.1） |
| `biu_callee_self_context(ctx, callee)` | `ops.c` | 当前函数对象的 Self / 类上下文来源：self_type 槽优先，否则 self 槽（§8.1 / §8.3） |
| `biu_func_obj_self_source(fn)` | `type_sys.h`（内联） | 函数对象的 Self 上下文来源：`body[1]` 非 NULL 优先，否则回退 `body[0]`；非函数对象 / 容量不足 → NULL（§8.2） |
| `biu_func_obj_bind_self_type(ctx, fn, self_source)` | `ops.c` | 写类方法函数对象的 Self 上下文槽 `body[1]`（tag = COMMON）；self 槽 `body[0]` 不变；允许 NULL 解绑（`ops.h` §13） |
| `biu_func_obj_derive(ctx, proto, self, pin)` | `ops.c` | 从**原型函数对象**派生函数对象：共享 `proto->type`（描述对象不复制）、`body[0] = self`、`body[1]` 留空；预填充派生 `__init__` 副本、`biu_super` 派生临时被调对象（[grammar/class.md](grammar/class.md) §7） |
| `biu_super(ctx, callee, cls, args)` | `ops.c` | 编译器特殊函数 `super(type, *initArgs)` 的运行期躯干：self 取自 `callee`、目标类的类成员 `__init__` 原型 → 派生 → `biu_call`（[grammar/class.md](grammar/class.md) §7.1） |
| `biu_op_impl_add(ctx, cls, index, fn)` | `type_sys.c` | 运算符实现登记（[grammar/class.md](grammar/class.md) §6.3）：按 `fn` 的声明参数约束组 `(左, 右, 实现)` 并懒建 / 追加 `class.__op_table[index]`；校验 class / 索引 / 函数对象 / arity / `Self`，失败置错且不写入 |
| `biu_invoke(ctx, callee, args, kwargs)` | `ops.c` | 语言层调用入口：`biu_class_of` 非 NULL → `biu_new`，否则 → `biu_call`（[call.md](runtime/call.md) §2.1） |
| `biu_bool_is_type(ctx, obj, type)` | `ops.c` | `is` 的求值：`biu_obj_is_type` 的判定结果映射为 `builtin.Bool.True` / `False` **符号量** |
| `biu_fill_type_var(ctx, env, target)` | `type_sys.c` | 占位符消去（§8.2；三参签名说明见 §8.2） |
| `biu_new(ctx, callee, args, kwargs)` | `type_sys.c` | 类实例化（§5.4-§5.6） |
| `runtime_ctx.vtableCache`（biu_object *） | `call.h` | 全局 vTable 缓存锚点（`biu_hash_map`，pin=true；`biu_runtime_ctx_init` 初始化时立即分配，无惰性创建；NULL = 未初始化/OOM → `biu_vtable_get` 降级不缓存，[call.md](runtime/call.md) §3） |
| `biu_vtable_create(ctx, fromType, toType)` | `type_sys.c` | vTable 生成（§9.2-§9.3；首参统一为 `runtime_ctx *`，计数槽写 0 未标记） |
| `biu_vtable_get(ctx, fromType, toType)` | `type_sys.c` | 全局缓存查询/生成（§9.4；键 = fromType+toType 指针拼接 `biu_bytes`；命中恒等 / 未命中缓存 / 无效对 NULL 不缓存 / 缓存 NULL 降级） |
| `biu_vtable_refcount / retain / release / mark_cached` | `type_sys.c` | 引用计数访问器（§9.4；size 守护 + bit31 门控，普通 bytes 恒 no-op） |

**`biu_type_is_type` 判定顺序**（type 是 base 的扩展）：

1. 恒等（`type == base`）→ 真；
2. `type == NULL` → 真（NULL = `builtin.None`，是所有类型的扩展，§14）；
3. `base == NULL` → 假（仅 NULL 是 NULL 的扩展——由步骤 2 覆盖恒等情形）；
4. `base == Any`（经 `ctx->builtins` 解析的 Any 锚点）→ 真（所有类型都是 Any 的扩展）；
5. `type == Any` → 假（只有 Any 是 Any 的扩展）；
5b. **元类型规则**：`type` 非 `biu_object`（`head.type != GC_TYPE_OBJECT`）→ 假（保守）；`type` 为 `biu_object` 且 `extendType != 0`、且其 `type` 字段 == `base` → 真——**类型对象是其元类型（metatype）的实例**：类对象 `type` 指向 `builtin.Class`，故 `biu_type_is_type(类对象, builtin.Class)` 为真；符号量对象 `type` 指向 `builtin.Symbol` 同理（§11）；函数描述对象 / type_spec / type_var / 枚举 / 接口 / type_exp 各自的 metatype 判定同理（经 `tobj->type` 与 `base` 直接比对，先于 6-12 各分派步骤）；
6. 类型侧为 type_spec（extendType 分派识别）→ 若 `base` 也是 type_spec，按 §7.2 的结构等价递归判定；否则按原始类型 `type_spec->body[1]` 递归判定（基类链上的特化条目按原始类型参与，见下）；但 `base` 为接口且原始类型是 class 时，保留 type_spec 身份调用接口检查（§12），让类成员约束按类特化环境消解，不能先降成 raw class 丢掉类型实参；原始类型是接口时仍按原始接口处理；
7. `base` 为 type_exp（extendType 分派识别）→ union：成员逐个 `biu_type_is_type(type, member)` 任一为真（或）；intersection：全部为真（与）；
8. `base` 为接口（extendType 分派识别）→ 接口扩展 / 类实现接口（§12 duck-type：成员名齐全 + 逐成员约束 `biu_type_is_type(成员约束_C, 成员约束_I)`——约束槽 NULL = `builtin.None` 严格：仅类侧约束同为 NULL（恒等）时满足）。类侧成员约束若含类型参数 / `Self`，按 `biu_class_env_of(type)` 的类特化环境与 `selfSource` 消解；`type` 为泛型类 type_spec 时按步骤 6 保留特化身份。这是 class/type 侧的既有兼容路径，不比较完整方法签名；
9. `base` 为 class（extendType 分派识别）→ 基类链遍历：`type` 沿其基类列表（含原始类型，特化条目按原始类型递归）是否可达 `base`（类是其任意基类的扩展，§5.7）；枚举互不扩展由本条排除（枚举无基类）；
10. `base` 为枚举（extendType 分派识别）→ 仅当 `type` 是符号量且 `type->body[1] == base`（§11）；
11. `base` 为函数描述对象（extendType 分派识别）→ 按 §3 规则（参数逆变 / 返回协变；双方须均为函数描述对象，否则假）；
12. type_var / 未知类型 → 保守：仅恒等（步骤 1）。

**`biu_obj_is_type` 判定顺序**（obj 是 type 的实现）。判定前先经 `biu_value_unwrap` 把
`biu_iface` 视图解释为底层数据（对象与类型实参都如此）；视图的接口上下文只影响写入检查，
不改变类型判定。以下顺序针对解包后的值：

1. `obj == NULL` → 真（NULL = `builtin.None`，是所有类型的扩展，§14）；
2. `type == NULL` → 仅 `obj == NULL`（严格）；
3. `type == Any`（经 `ctx->builtins` 解析的 Any 锚点）→ 真；
4. `type` 为 type_exp（extendType 分派识别）→ union：任一成员 `biu_obj_is_type(obj, member)` 为真；intersection：全部为真；
5. `type` 为接口（extendType 分派识别）→ duck-type 实例检查：经 class 成员索引表定位成员名 → 属性成员按 `biu_obj_is_type(成员值, 约束)` 判定（约束为 NULL = `builtin.None` 严格：仅成员值为 NULL 时满足；类侧成员约束为全 F → NULL → 底语义）；方法成员（`body[2]` 对应项非 NULL）要求成员为函数对象，并按参数数量/按序参数名、双方无默认值、参数约束逆变、返回约束协变、实例类型解析后的 `Self` 比较完整签名 → 全部满足为真；
6. `type` 为枚举（extendType 分派识别）→ `obj` 是其符号量（委托 `biu_type_is_type`）；
7. `obj` 本身是类型对象（`extendType != 0`）→ 委托 `biu_type_is_type(obj, type)`（类型对象间的实现关系）；
8. `obj` 为普通实例（`biu_object`）→ `biu_type_is_type(obj->type, type)`；
9. 其余 → 假。

### 16.2 依赖与接线

- **`biu_call` 参数 / 返回类型检查**：经 `biu_obj_is_type` 完成（[call.md](runtime/call.md) §4.2）；类型槽经 `biu_slot_ptr` 读取，**不再「NULL 跳过」**——槽位 NULL = `builtin.None`（严格：仅 NULL 值通过），无约束显式用 Any；特化调用与泛型类方法先用 `biu_resolve_param_constraint_envs` 按「函数自身 type_spec → 外层类 type_spec」两层消解约束。默认值工厂以 `(ctx, 当前函数对象, emptyTuple)` 调用，使值参数默认 thunk 能读取自身 / 类实际类型参数。
- **泛型声明作用域**：声明点用 `biu_named_type_var` 保存命名占位符（pin 到绑定完成，`biu_gc_unpin` 解除）；函数 / 方法 / 类预填充入口用 `biu_func_type_arg` / `biu_class_type_arg` 把实际类型物化为 const 局部（被内层函数引用时落 closure 槽），类上下文经 `biu_callee_self_context` 读取。类特化身份用 `biu_class_env_of` 保留；类方法访问 / `@op` / Convert 分派在承载侧是 `type_spec` 时经 `biu_func_obj_derive_self_type` 派生 `self_type` 上下文（raw class / 旧条目直接复用共享函数对象，不改写 self 槽）；方法自身类型参数优先于外层类类型参数。值参数默认 thunk 入口物化实际类型；类型参数默认槽仍按 `(callee, emptyTuple)` 协议补齐（不支持同一声明内部引用，见 §8.3）。
- **`biu_func_param`**：函数入口参数约束解析同用两层 `biu_resolve_param_constraint_envs`（自身函数 type_spec → 外层类 type_spec），与调用装配一致；`Self` 仍按当前函数对象的 Self 上下文解析。类成员写入 / 成员定义（`biu_set` / `biu_set_fast` / `biu_member_def`）、`biu_new` 的成员索引填充与 `mixin` 实参填充也走同一两层消解。
- **GC 对类型对象的标记**：类型对象均为 `biu_object`（`extendType != 0`），GC 统一遍历 `type` + `body[0..size)`，与 extendType 无关（[gc.md](runtime/gc.md) §3.4）；接口描述表在 tuple 槽位存放 `biu_field`，tuple 标记按「哨兵[原始值] → 墓碑 tag[原始值] → 掩码 → NULL[掩码后] → gc_gray」五步顺序处理（[gc.md](runtime/gc.md) §3.4）。
- **`biu_iface`**：结构见 [gc.md](runtime/gc.md) §2.2；vTable 数据格式见 §9.2。语言层视图的
  `interfaceType` 字段由 GC 遍历；`biu_value_unwrap` 在普通值操作入口按底层数据解释视图。
- **存储约束点**：`biu_apply_type_constraint` 统一完成“检查后附加 / 移除接口视图”，用于
  变量 / 常量定义（`biu_var_def` / `biu_closure_var_def` / `biu_scope_var_def`）、赋值
  （`ops_var_desc_write` / module 写入）、成员写入与成员定义（`biu_set` / `biu_set_fast` /
  `biu_member_def`）、函数参数装配与返回值校验（`biu_call`）。接口类型约束在检查通过后附加
  视图；非接口约束移除视图；同一接口视图幂等。
- **`runtime_ctx.builtins` 锚点**：`ctx->builtins` = builtin module 对象（biu_ptr，init 入口填充）；锚点按名解析（Any / TypeVar / TypeSpec / TypeExp / Interface / Union / Intersection，[builtin.md](builtin.md) §4）；`NULL` = 未注册 → 保守降级。`biu_named_type_var` / `biu_self_type_var` 都要求 `TypeVar` 锚点；`biu_self_type_value` 只在无上下文回退时要求 `TypeVar` 锚点。

### 16.3 留空项（后续工作）

> 以下留空项已统一收录于 [roadmap.md](roadmap.md)（总表）；此处保留原文便于就近查阅，随实现进度同步更新。

| 留空项 | 说明 |
|---|---|
| 可变参数表示 | 可变参数在参数描述对象中的表示未定义；§3 涉可变参数分支保守处理；[call.md](runtime/call.md) §6 可变参数功能仍留空 |
| 外层参数名表 | 旧 `biu_fill_type_var` 仍仅按位置对应（§8.2 规则 4）；声明作用域的类 / 函数约束改走 §8.3 的按名递归两层消解，不再受此限制 |
| 注册表迁移 | **已完成**：`runtime_ctx.builtins` = biu_ptr 指向 builtin module 对象（init 填充）；Union / Intersection 锚点变量尚未定义 → type_exp 分支保守（后续定义后自动生效，[builtin.md](builtin.md) §4） |
| 泛型函数描述对象未特化直接调用 | 报错「泛型函数描述对象未特化」（[call.md](runtime/call.md) §4.1 步骤 2）；**类型特化的函数描述对象已支持**（extendType 分派） |
| 特化调用参数约束惰性消解 | `biu_resolve_param_constraint_envs` 逐参数惰性两层消解（函数 → 外层类）；未来可整表预填充 + 缓存 |
| 接口描述表可读写性 tag 语义 | tag 字段定义见 [gc.md](runtime/gc.md) §2.4；语言层语义见 [grammar/interface.md](grammar/interface.md) §5.5（接口约束视图写入检查） |
| 成员预填充函数内容 | **已实现**：`src/biuc` 的 `irGenerateClass` 为每个类合成一个成员预填充函数（`BIU_FN`，`args[0]` = 实例、`args[1]` = 实例化中类的成员索引表），按源码顺序对每个实例成员求值并 `biu_member_def` 写入实例槽，见 [grammar/class.md](grammar/class.md) §5 |
| 运算符重载分派与求值 | **已实现**（§5.2.2 `biu_call_op`）：查 `__op_table` → 逆序匹配 `op_impl_list` → 类方法调用（self 槽 = 条目自身，不改写；全部操作数作位置实参——二元 2 个、一元 1 个）。剩余留空项见下两行 |
| `op_impl_list` 的构造 / 写入 | **已实现**：前端 `@op(Operator.<名>)` 声明运算符实现（[grammar/class.md](grammar/class.md) §6.3），生成端在把实现写进类成员槽后调用 **`biu_op_impl_add(cls, index, fn)`**——按 `fn` 的声明参数约束组三元组、懒建 / 追加 `__op_table[index]`，并校验 arity / `Self` / 索引范围。`__op_table` 不随 `mixin` 合并 |
| `Hash` 运算符 | **已实现**（枚举值 + 索引槽 + 协议）：`builtin.Operator.Hash`（位置 21）、`__op_table[15]`、`arity = 1`、`biu_call_op` 可分派；**无 `commonExp` 语法、不参与优先级排序**（[exp.md](grammar/exp.md) §5）。重载声明可用（`@op(Operator.Hash)`，一元）。返回值协议 = `[0, 2^32)` 的非负 `builtin.Int`（规范编码 + MurmurHash3 x86_32，固定 seed 0，与容量无关；无跨架构契约），`builtin.Int` 的实现已装配。留空：`hash_map` 消费方接线 |
| 比较协议结果推导 | **已实现**：ops 的 `biu_compare`（`src/biu_rt/ops.h` §6、[runtime.md](runtime/runtime.md) §2）承接六个比较符号 → `Compare` 分派 → `builtin.Int` 结果符号 → `builtin.Bool.True`/`False`；六个比较符号本身仍不占 `__op_table` 索引，`biu_call_op` 对它们置错（须经 `biu_compare`）。留空：`builtin.Int` 自身的 `Compare` 实现（`__op_table` 填充）与其算术（[exp.md](grammar/exp.md) §6.4） |
| `Self` 无当前类型上下文 | 不带名字的 `type_var` = 当前类型（§8.1）；**方法体表达式已实现**：用户 `def` 函数体内的 `Self` 经 `biu_self_type_value` 按当前函数对象的 Self 上下文解析为当前原始 class（`resolveSelfExpr` 仅对用户函数体开启；嵌套声明点求值临时关闭）。**类方法**的 `Self` 上下文槽（`body[1]`）= 所属 class，实例方法从 `body[0]` 的实例推导；参数 / 返回 / 成员约束仍由两层消解路径解析。无当前类型上下文时（普通函数 / 嵌套函数、`env == NULL` 且 `selfSource` 给不出 class）裸/复合 `Self` 约束保留原样，维持既有失败路径 |
| `builtin.None` / `builtin.Any` 对象 | 除 None（保持 C NULL 占位）外，builtin 内容对象（Any / Class / Func / TypeSpec / TypeVar / Enum / Symbol / Interface / TypeExp / Module 元类型实体 + Bool 枚举 + False/True 符号 + `builtin.Int` class）已由 `biu_module$init$builtin` 构造并经 module 对象 closure 变量环境访问（[builtin.md](builtin.md) §3/§5；`builtin.Int` 见 [runtime/bigint.md](runtime/bigint.md)）；Any 经 `ctx->builtins`（init 填充的 builtin module 对象）按名解析 |

### 16.4 交叉引用

- **函数对象布局**：[layout.md](runtime/layout.md) §5.1（函数对象不属于类型系统，保留在布局层）。
- **函数调用协议**：[call.md](runtime/call.md)——`biu_call` 按 `BIU_FUNC_ARG_DESC_FIELD` / `BIU_FUNC_PTR_FIELD` 读取参数描述与函数指针；类型检查经 `biu_obj_is_type`。
- **GC 底层结构与可达性**：[gc.md](runtime/gc.md) §3.4（tuple 槽位 biu_field 掩码五步顺序，含 hash_map 墓碑 tag=2 排除）、§2.2（六类型结构，`biu_iface`）。
- **运行时总览**：[runtime.md](runtime/runtime.md)（§2 当前功能清单、§3 规划范围）。
- **builtin 内置模块**：[builtin.md](builtin.md)（一般对象布局 §2、builtin 中的对象 §3——含已构造的元类型实体与 Bool 枚举、识别与访问机制 §4、两个标准接口 §5）。
- **测试基准**：`test/type_sys_test.cpp`（Catch2，oracle 本文档）覆盖布局常量、`biu_type_spec`、`biu_fill_type_var`、`biu_vtable_create` / `biu_vtable_get`（缓存恒等命中 / 降级不缓存 / 无效类型对不缓存 / 引用计数 retain-release-条目回收 / GC 跨周期存活）、`biu_new`、`biu_type_is_type` / `biu_obj_is_type` 各分支与注册表未设置时的保守行为；`TypeSys.NamedTypeVarAndEnvResolution` 覆盖命名 type_var 与函数 → 类两层环境、嵌套 type_spec 递归消解，`TypeSys.GenericClassTypeSpecImplementsInterface` 覆盖泛型类 type_spec 的接口关系；`TypeSys.TypeSpecStructuralEquivalence` 覆盖独立求值、嵌套、原始扩展与类身份；`JitRun.TypeSpecStructural*` 覆盖约束、`is` 与 Convert 目标匹配；`TypeSys.InterfaceSignaturePlaceholderFill` / `InterfaceSignatureGCSurvival` 覆盖接口方法签名表的占位符填充与 GC 保活；`TypeSys.InterfaceViewTypeChecks` 与 `Ops.InterfaceViewWriteChecks` 覆盖接口视图的类型判定、附加/移除和成员写入；`GC.InterfaceViewTypeTraversal` 覆盖视图接口类型的两轮 GC 存活；`test/def_test.cpp` 新增 `Def.JitGenericTypeParamScope` / `Def.GenericTypeParamReadOnly`，`test/class_test.cpp` 新增 `Class.GenericTypeParamMemberCodegen` / `Class.GenericTypeParamReadOnly`，`test/class_runtime_test.cpp` 新增 `ClassRuntime.JitGenericClassTypeParams` / `JitGenericInterfaceAndOperator`，`test/jit_run_test.cpp` 新增 `JitRun.GenericTypeParams`；`test/call_test.cpp` 新增 `Call.CtxInit`（`biu_runtime_ctx_init` 即分配 vtableCache）；`test/gc_test.cpp` 新增 tuple 槽位 biu_field 标记顺序回归（哨兵 / hash_map 墓碑 / tagged 指针 / tagged-NULL，见 [hash_map.md](runtime/hash_map.md) §10）。
