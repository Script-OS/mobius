# Mobius 内置模块参考（builtin）

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt` 的 builtin 内置模块）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biu_rt/builtin.c`（builtin 模块的两个标准入口）、`src/biu_rt/call.h`（`runtime_ctx.builtins` = biu_ptr 指向 builtin module 对象）、`src/biu_rt/layout.h`（module 对象布局与入口宏 `BIU_MODULE_*`）。
> 一般对象布局见本文档 §2；类型系统对象（函数描述对象 / class / type_spec / type_var / enum / symbol / interface / type_exp 的布局与判定）见 [type_sys.md](type_sys.md)；module 对象布局与编译产物入口约定见 [runtime/layout.md](runtime/layout.md) §6；GC 底层对象结构（六类型、三色标记）见 [runtime/gc.md](runtime/gc.md)；函数调用协议见 [runtime/call.md](runtime/call.md)。

---

## 1. 定位

**builtin** 是 mobius 语言的内置模块：

- **所有其他模块都会引入这个模块**——语言层隐式引入（无需显式 import 语句；前端 module 解析与运行时的打通见 [roadmap.md](roadmap.md) §6）。
- **builtin 的实际实现是 runtime 的一部分**——它不是由 `.biu` 源码编译而来，而是 `biu_rt` 动态库中的 C 实现（`src/biu_rt/builtin.c` 提供模块入口；builtin 中的对象由运行时构造/识别）。
- 作为**标准模块**，builtin 按标准（[runtime/layout.md](runtime/layout.md) §6.2）提供模块的两个接口：初始化入口 `biu_module$init$builtin` 与宏入口 `biu_module$macro$builtin`（§5）。

builtin 中定义的对象（元类型对象：`None` / `Any` / `Class` / `Func` / `TypeSpec` / `TypeVar` / `Enum` / `Symbol` / `Interface` / `TypeExp` / `Module` 等 + 枚举对象 `Bool` / `Operator` + 基础类型 `Int`）是类型系统的「类型的类型」——各类型对象的 `type` 字段指向它们（元类型规则见 §3 末尾与 [type_sys.md](type_sys.md) §16.1 步骤 5b）。这些 builtin 内容对象现由初始化入口 `biu_module$init$builtin` 构造（§5.1），并经 module 对象的 closure 变量环境（`body[1]`，§3 的变量表）访问。

## 2. 一般对象布局

builtin 中的对象（以及 mobius 程序中的一般对象）遵循如下布局：

| 项目 | 约定 |
|---|---|
| gc 类型 | `biu_object`（`head.type == GC_TYPE_OBJECT`，GC 六类型之一，见 [runtime/gc.md](runtime/gc.md) §2.2） |
| `type` | 指向对象的**具体类型**（类对象；经类成员索引表描述成员，见 [type_sys.md](type_sys.md) §5） |
| `extendType` | **0**（普通对象标记；非 0 = 类型对象 / module 对象等扩展形态，见 §3 与 [runtime/layout.md](runtime/layout.md) §6.1） |
| `body` | **按顺序存储成员**（顺序与类成员索引表对应；`body[0..size)` 为 `biu_field` 标记指针数组） |

- **GC 对 `extendType` 不做区分**：全部 `biu_object` 统一遍历 `type` + `body[0..size)`（[runtime/gc.md](runtime/gc.md) §3.4）——普通对象与扩展对象（module 等）的标记语义完全一致。
- **与类型对象的关系**：类型对象（函数描述对象 / class / type_spec / type_var / enum / symbol / interface / type_exp）也是 `biu_object`，但 `extendType != 0`（[type_sys.md](type_sys.md) §1）——一般对象布局是它们的基础形态（`extendType == 0`），builtin 的元类型对象自身也是 class（`extendType == BIU_CLASS_EXTEND_TYPE`）。

## 3. builtin 中的对象

builtin 中的对象按 §2 的一般对象布局承载（元类型对象自身也是 class 对象，`extendType != 0`）。各对象及其细节如下：

| 对象 | 定位 | 细节 |
|---|---|---|
| `builtin.None` | 底类型 | **实际实现为 C NULL**：判定函数参数中的 NULL 即语言层 `builtin.None`——NULL 是所有类型的扩展（[type_sys.md](type_sys.md) §16.1 步骤 1/2）；本阶段无独立实体对象（[roadmap.md](roadmap.md) §3） |
| `builtin.Any` | 顶类型 | 表示**任意类型都满足的约束**：所有类型都是 Any 的扩展，只有 Any 是 Any 的扩展；经 `ctx->builtins`（init 填充的 builtin module 对象）按名解析的 Any 锚点识别（§4）；无约束不用 NULL 表达，显式写 `builtin.Any` |
| `builtin.Class` | class 的元类型 | 是一个 class 对象，且**自指**：`type` 指向它自身；成员索引表需要描述一般 class body 0-7 的名称：`'__name', '__closure', '__spec_desc', '__member_index', '__mixins', '__ast', '__op_table', '__class_member_index'`（共 8 名，对应 [type_sys.md](type_sys.md) §5.2 的 class 布局；`__op_table` 为运算符重载表，见该文档 §5.2.1） |
| `builtin.Func` | 函数描述对象的元类型 | 是一个 class 对象，所有函数描述对象的 `type` 指向它；成员名：`'__name', '__closure', '__spec_desc', '__ptr', '__ret', '__arg_desc'`（对应函数描述对象 body 0-5，见 [type_sys.md](type_sys.md) §2） |
| `builtin.TypeSpec` | type_spec 的元类型 | 类型特化对象的 `type` 指向它（[type_sys.md](type_sys.md) §7.2） |
| `builtin.TypeVar` | type_var 的元类型 | 类型占位符的 `type` 指向它（[type_sys.md](type_sys.md) §8.1） |
| `builtin.Enum` | 枚举的元类型 | 是一个 class 对象，成员名：`'__name', '__symbols'`（对应枚举 body 0-1，[type_sys.md](type_sys.md) §10） |
| `builtin.Symbol` | 符号量的元类型 | 是一个 class 对象，成员名：`'__name', '__enum'`（对应符号量 body 0-1，[type_sys.md](type_sys.md) §11） |
| `builtin.Interface` | 接口的元类型 | 是一个 class 对象，成员名：`'__name', '__desc', '__sigs'`（对应接口 body 0-2，[type_sys.md](type_sys.md) §12） |
| `builtin.TypeExp` | 类型表达式的元类型 | 类型表达式的 `type` 指向它（[type_sys.md](type_sys.md) §13） |
| `builtin.Module` | module 对象的类型 | module 对象（`extendType != 0`）的 `type` 指向它（[runtime/layout.md](runtime/layout.md) §6.1）；成员名未定义（成员索引表 NULL，待后续定义，[roadmap.md](roadmap.md) §4） |
| `builtin.Bool` | bool 类型 | 在 mobius 代码中表达为**枚举**：`false` / `true` 是 bool 枚举的符号，记作 `False` / `True` 或 `builtin.Bool.False` / `builtin.Bool.True`；`not` 在 `biu_call_op_at` 分派前对 True/False 做身份特判并直接互换（不写入 Bool 的类成员或 `__op_table`）；Bool 的比较与 `Hash` 仍留空 |
| `builtin.Operator` | 可重载运算符枚举 | 表达「可重载运算符」的运算符名符号（`Index` / `Neg` / `LogicNot` / `BitNot` / `Mul` / `Div` / `Mod` / `Add` / `Sub` / `ShiftLeft` / `ShiftRight` / `BitAnd` / `BitXor` / `BitOr` / `LT` / `LE` / `GT` / `GE` / `EQ` / `NEQ` / `Compare` / `Hash` / `Convert`，共 23 个，序与符号全名见 [grammar/exp.md](grammar/exp.md) §5）；其中 **17 项映射到连续重载索引 `0..16`**（`Index`..`BitOr` → `BIU_OP_IDX_INDEX`..`BIU_OP_IDX_BIT_OR`、`Compare` → `BIU_OP_IDX_COMPARE`、`Hash` → `BIU_OP_IDX_HASH`、`Convert` → `BIU_OP_IDX_CONVERT`，表见 `src/biu_rt/type_sys.c` 的 `biu_op_index_table`，[type_sys.md](type_sys.md) §5.2.1）；**成员顺序与两套编号的唯一来源是 `src/biu_rt/op_enum.h`**（`biu_op_pos` / `biu_op_index`，零依赖头、运行时与前端共用，见 [exp.md](grammar/exp.md) §9.4），`builtin.c` 的名表用 `BIU_OP_POS_COUNT` 定长并按 `BIU_OP_POS_*` 设计指示器逐项初始化；六个比较符号 `LT`/`LE`/`GT`/`GE`/`EQ`/`NEQ` 无索引（统一经 `Compare` 协议，映射返回 `-1`；其求值入口是 ops 的 `biu_compare`——分派 `Compare` 后由 `builtin.Int` 结果的符号推导 `True`/`False`，见 [runtime.md](runtime/runtime.md) §2）。**`Hash`（`BIU_OP_POS_HASH` / `BIU_OP_IDX_HASH`、`arity = 1`）与 `Convert`（`BIU_OP_POS_CONVERT` / `BIU_OP_IDX_CONVERT`、`arity = 1`）仅用于运算符重载**：没有 `commonExp` 语法形式、不参与运算优先级排序；`Hash` 经 `biu_call_op` 显式分派，`Convert` 需要目标类型、经 `biu_call_convert` / `builtin.convert` 求值（[exp.md](grammar/exp.md) §5.3）。**分派与求值已实现**（`biu_call_op`，[type_sys.md](type_sys.md) §5.2.2）：成员符号量作为其 `op` 实参查 `__op_table` → 逆序匹配 → 类方法调用（操作数作位置实参）；六个比较符号不可直接分派（置错），其协议求值由 `biu_compare` 承接（`builtin.Int` 自身的 14 个原生运算符实现与 Convert→Float 已由 builtin init 装配 `__op_table`，见 [runtime/bigint.md](runtime/bigint.md) §2.1；`Hash` 返回值协议已定义、`hash_map` 消费方仍留后续，[roadmap.md](roadmap.md) §3；`convert` 函数见 §3） |
| `builtin.Int` | 基础大整数类型 | **普通 class 对象**（`extendType == BIU_CLASS_EXTEND_TYPE`、`type` → builtin.Class），唯一成员 `$impl`：其值为 `biu_bytes`，内容为「带符号 limb 数 + 内联 `mp_limb_t` 数组」（符号 + 幅值，与 `mpz_t` 布局对齐）。`$` 前缀使其在语言源码中不可书写（`IdentifierRE` 要求字母/下划线开头）。class `body[5]` 装有成员预填充函数，`biu_new(builtin.Int)` 产出零值实例（`Int()` = 0）。**已实现表示、构造与全部数值运算符**：libgmp `mpn` 算术 / 比较 / 位运算 / 移位 / 32 位 Hash，`__op_table`（`body[6]`）装配 14 个原生实现 + Convert→`builtin.Float`（`Index` / `LogicNot` 除外）；十进制**输出**仍留空。规格见 [runtime/bigint.md](runtime/bigint.md) |

**枚举项访问**：枚举对象（`Bool` / `Operator` 与用户 `enum`）经 `biu_get` 按名读取时先查元字段（`__name` / `__symbols`），未命中时在 `body[1]` 符号表中按完整名 `"<枚举名>.<项名>"` 的项名后缀匹配并返回符号。`Bool.True`、`Operator.Add` 因此可读；元字段同名时优先；未知项与写入仍置运行期异常。

**实体构造状态**：除 `builtin.None`（保持 C NULL，无独立实体）外，上表全部对象已由 `biu_module$init$builtin` 构造（§5.1）——Any / Class / Func / TypeSpec / TypeVar / Enum / Symbol / Interface / TypeExp / Module 为 class 对象（`extendType == BIU_CLASS_EXTEND_TYPE`、`type` → builtin.Class、body 容量 8，成员索引表按上表逐名填充或 NULL）；`builtin.Int` 同为 class 对象（成员索引表恰 1 项 `$impl`，`body[6]` 由 builtin init 装配 14 个原生运算符实现 + Convert→Float，见 [runtime/bigint.md](runtime/bigint.md) §2.1）；`builtin.Str` 为普通 class（5 个实例成员：`$impl` / `dup` / `length` / `size` / `iter`，6 个公开类成员 + 隐藏迭代器 class，见 [runtime/string.md](runtime/string.md)）；`builtin.Float` 为普通 class（唯一成员 `$impl` = 8 字节 binary64；`body[5]` 零值 prefill + 7 个运算符 / Convert 条目，见 [runtime/float.md](runtime/float.md)）；`builtin.List` 为泛型 class（`$impl` 元素 tuple + `$size`；`body[2]` spec_desc `Elem`，见 [runtime/list.md](runtime/list.md)）；`builtin.Dict` 为泛型 class（`$impl` hash map；`body[2]` spec_desc `Key` / `Value`，见 [runtime/dict.md](runtime/dict.md)）；`builtin.Exception` 为普通 class（`message` / `trace` 两成员，见 [runtime/exception.md](runtime/exception.md)）；Bool 与 Operator 为枚举对象（`extendType == BIU_ENUM_EXTEND_TYPE`、`type` → builtin.Enum——Bool 符号表 `[False, True]`、Operator 符号表 23 个运算符成员符号，见 [grammar/exp.md](grammar/exp.md) §5）；False / True 为符号量对象（`extendType == BIU_SYMBOL_EXTEND_TYPE`、`type` → builtin.Symbol、`body[1]` = Bool）。

这些对象作为**模块变量**填充进 builtin module 对象的 closure 变量环境（`body[1]`，见 [runtime/layout.md](runtime/layout.md) §3/§4；模块变量按名访问的 var_desc 约定见该文档 §4）。closure 布局为「`value[0]` = 父 closure（builtin 是模块作用域之外的**全局作用域** → 链根，父 = NULL）、`value[1 + i]` = 第 i 个导出变量」；**名字与顺序的唯一来源是 `src/biu_rt/builtin_var_enum.h`**（`biu_builtin_var_index` / `biu_builtin_var_name`，零依赖头、运行时与前端共用，`static_assert(BIU_BUILTIN_COUNT == 27)` 兜住数量）。closure 中的 27 个变量（按表序 = `BIU_BUILTIN_*` 顺序 = closure 槽 1..27）：

| `biu_builtin_var_index` | 变量名 | 值 | 说明 |
|---|---|---|---|
| `BIU_BUILTIN_NONE` (0) | `None` | NULL | `builtin.None` 无实体对象（C NULL） |
| `BIU_BUILTIN_ANY` (1) | `Any` | builtin.Any | 顶类型 class 对象 |
| `BIU_BUILTIN_CLASS` (2) | `Class` | builtin.Class | 自指 class 对象（`type` → 自身） |
| `BIU_BUILTIN_FUNC` (3) | `Func` | builtin.Func | 函数描述对象元类型 |
| `BIU_BUILTIN_TYPE_SPEC` (4) | `TypeSpec` | builtin.TypeSpec | type_spec 元类型 |
| `BIU_BUILTIN_TYPE_VAR` (5) | `TypeVar` | builtin.TypeVar | type_var 元类型 |
| `BIU_BUILTIN_ENUM` (6) | `Enum` | builtin.Enum | 枚举元类型 |
| `BIU_BUILTIN_SYMBOL` (7) | `Symbol` | builtin.Symbol | 符号量元类型 |
| `BIU_BUILTIN_INTERFACE` (8) | `Interface` | builtin.Interface | 接口元类型 |
| `BIU_BUILTIN_TYPE_EXP` (9) | `TypeExp` | builtin.TypeExp | 类型表达式元类型 |
| `BIU_BUILTIN_MODULE` (10) | `Module` | builtin.Module | module 对象类型 |
| `BIU_BUILTIN_BOOL` (11) | `Bool` | builtin.Bool | bool 枚举对象 |
| `BIU_BUILTIN_FALSE` (12) | `False` | builtin.Bool.False | bool 枚举符号 |
| `BIU_BUILTIN_TRUE` (13) | `True` | builtin.Bool.True | bool 枚举符号 |
| `BIU_BUILTIN_OPERATOR` (14) | `Operator` | builtin.Operator | 可重载运算符枚举对象（23 个成员符号仅存于枚举符号表 `body[1]`、**不进 closure**，见 [grammar/exp.md](grammar/exp.md) §5；末尾 `Hash` / `Convert` 仅重载用） |
| `BIU_BUILTIN_INT` (15) | `Int` | builtin.Int | 基础大整数 class 对象（唯一成员 `$impl`；见 [runtime/bigint.md](runtime/bigint.md)） |
| `BIU_BUILTIN_ITERABLE` (16) | `Iterable` | builtin.Iterable | 可迭代对象接口：成员 `iter`（约束槽 = 返回值类型 `builtin.Iterator`，签名表为零参数方法；见 [grammar/iter.md](grammar/iter.md) §1） |
| `BIU_BUILTIN_ITERATOR` (17) | `Iterator` | builtin.Iterator | 迭代器接口：成员 `next`（→ `Any`）、`done`（→ `Bool`），均为零参数方法；同上 |
| `BIU_BUILTIN_CLASSMETHOD` (18) | `classmethod` | builtin.Symbol | 类方法标记：**符号量对象、不是函数**。编译器识别裸标识符 `@classmethod` 后把它从运行期装饰链里摘掉，并据此在编译期判定成员落点（见 [grammar/class.md](grammar/class.md) §6） |
| `BIU_BUILTIN_OP` (19) | `op` | builtin.Func（函数对象） | 运算符实现装饰器：**真实函数对象**（`type` → 函数描述对象、`extendType = BIU_FUNC_EXTEND_TYPE`，参数 1 项 `operator: builtin.Operator`）。编译器识别 `@op(Operator.<名>)` 后从运行期装饰链摘除、在编译期定位 `__op_table` 槽位（见 [grammar/class.md](grammar/class.md) §6.3）；直接调用时 `biu_op_marker` 校验实参是可重载运算符枚举成员并原样返回 |
| `BIU_BUILTIN_CONVERT` (20) | `convert` | builtin.Func（函数对象） | 类型转换入口：**真实函数对象**（`type` → 函数描述对象、2 项参数 `(obj: Any, type: Any)`、返回 `Any`）。调用 `biu_call_convert` 按目标类型分派（[grammar/exp.md](grammar/exp.md) §5.3、[type_sys.md](type_sys.md) §5.2.3）；默认可见 |
| `BIU_BUILTIN_STR` (21) | `Str` | builtin.Str class | UTF-8 字符串类型（`extendType = BIU_CLASS_EXTEND_TYPE`、`type` → builtin.Class）；`$impl` 为 `biu_bytes` UTF-8 载荷；含 `char` / `order` 类方法、`dup` / `length` / `size` / `iter` 成员方法、Add/Compare/Hash 与只读迭代器（[runtime/string.md](runtime/string.md)） |
| `BIU_BUILTIN_FLOAT` (22) | `Float` | builtin.Float class | 64 位 IEEE 754 binary64 类型（`$impl` 8 字节）；Neg/Add/Sub/Mul/Div、Compare、Int↔Float Convert（[runtime/float.md](runtime/float.md)） |
| `BIU_BUILTIN_LIST` (23) | `List` | builtin.List class | 泛型可变顺序容器 `List{Elem}`；`$impl` 元素 tuple + `$size`、容量增长/收缩、push/pop/insert/remove/splice/find/size、Index ref 与只读迭代器（[runtime/list.md](runtime/list.md)） |
| `BIU_BUILTIN_DICT` (24) | `Dict` | builtin.Dict class | 泛型键值容器 `Dict{Key, Value}`（Key / Value 默认均 Any，`Dict{}` ≡ `Dict{Any, Any}`）；`$impl` 保序 hash map、Hashable 运行期协议、insert/remove/size/has/find/iter、Index ref 与只读 key 迭代器（[runtime/dict.md](runtime/dict.md)） |
| `BIU_BUILTIN_EXCEPTION` (25) | `Exception` | builtin.Exception class | 内部异常基类；实例成员 `message: Str`（默认 `""`）与 `trace: Any`（默认 None）；用户类可 `mixin(builtin.Exception)`（[runtime/exception.md](runtime/exception.md)） |
| `BIU_BUILTIN_SET` (26) | `Set` | builtin.Set class | 泛型唯一元素容器 `Set{Elem}`（Elem 默认 Any、Hashable 运行期协议）；`$impl` 保序 hash map（key=value=元素）、insert/remove/size/has/find/iter 与只读迭代器（[runtime/set.md](runtime/set.md)） |

每个导出变量都是一个 **var_desc**（恒 3 槽：变量名 / 类型约束 / 值，见
[runtime/layout.md](runtime/layout.md) §4）。类型约束槽由 builtin init 入口**显式填
`builtin.Any` 对象**——builtin 的导出变量没有源码级约束声明，这是构造器自己声明的默认值；
**不是**把类型槽的 `NULL` 重解释成 `Any`（`NULL` 在 var_desc 的类型槽里恒为 `builtin.None`）。

**这 27 个变量默认可见**：源码里**无需 `import builtin`** 就能直接写 `Int` / `True` / `Operator` 等——编译器把它们解析成 `BIU_BUILTIN_*` 下标，生成 `biu_builtin_var_at(ctx, 下标)`（O(1) 索引，无名字比较）；模块作用域的同名绑定会遮蔽它们（[grammar/exp.md](grammar/exp.md) §9.8）。表序即代码生成用的下标序。

**元类型规则**：类型对象是其实例元类型（metatype）的实例——类对象 `type` 指向 `builtin.Class`，故 `biu_type_is_type(类对象, builtin.Class)` 为真；符号量对象 `type` 指向 `builtin.Symbol` 同理；函数描述对象 / type_spec / type_var / 枚举 / 接口 / type_exp 各自的 metatype 判定同理（[type_sys.md](type_sys.md) §16.1 步骤 5b）。

## 4. 识别与访问机制

- **类型种类的识别全面改用 extendType 分派**：8 个 `BIU_*_EXTEND_TYPE` 常量互异（FUNC=1 / CLASS=2 / TYPE_SPEC=3 / TYPE_VAR=4 / ENUM=5 / SYMBOL=6 / INTERFACE=7 / TYPE_EXP=8，定义于 `src/biu_rt/type_sys.h`），不依赖注册表。
- **builtin 锚点**：余下需要按对象识别的锚点——`Any` / `TypeSpec` / `TypeExp` / `Interface` 为种类锚点，`Union` / `Intersection` 为 type_exp 的 kind 标记符号量——经 **`runtime_ctx.builtins`**（biu_ptr = 本 ctx 的 canonical builtin module 对象，**由 init 入口填充**，§5.1；根 `builtin` import 只复用该对象，不创建或重新初始化第二个 builtin）在消费点解析（§3 变量表；var_desc 约定见 [runtime/layout.md](runtime/layout.md) §4）。两条解析路径（`type_sys.h`）：`biu_builtin_var_at(ctx, index)` 按 §3 的下标**直取**（生成代码用，O(1)）；`biu_builtin_var(ctx, name)` 按名解析（C 侧用：先查 `builtin_var_enum.h` 名字表得下标并核对该槽确实是这个名字，未命中再按名扫描 closure——因此锚点集可以比 27 个导出变量更宽）。`ctx->builtins == NULL` = 未注册 → 两条路径都返回 NULL、对应分支保守降级（[type_sys.md](type_sys.md) §16.1/§16.2、[runtime/call.md](runtime/call.md) §3）。
- **Union / Intersection 为扩展点**：本模块当前**未定义** `Union` / `Intersection` 变量（§3 变量表无此对象）→ 解析为 NULL → type_exp 的 union / intersection 分支保守降级；未来定义后自动生效（测试经合成 module closure 同名变量覆盖该分支）。
- **`biu_type_sys_builtins` 结构体已删除**：锚点迁移完成；解析辅助为 `biu_builtin_var`（§5.3；`type_sys.h` 公开声明，供类型系统内部与 `bigint.c` 的 `builtin.Int` 解析共用）。

## 5. 作为标准模块的两个接口

builtin 按标准（[runtime/layout.md](runtime/layout.md) §6.2/§6.3）提供两个标准 `BIU_FN` 入口（宏 `BIU_MODULE_INIT_FN` / `BIU_MODULE_MACRO_FN` 展开为普通 C 标识符，导出符号经**前置声明上的 asm 标签**绑定——定义不可携带 asm）：

### 5.1 初始化入口 `biu_module$init$builtin`

| 参数 | 约定 |
|---|---|
| `callee` | 不完全的 module 对象（`extendType = BIU_MODULE_EXTEND_TYPE`、body 2 槽；`body[1]` 与 `type` 尚未填充） |
| `args` | 空的 `biu_tuple` 对象 |
| 返回值 | 构造好的 module 对象（即 callee 本身） |

构造内容（`src/biu_rt/builtin.c`，静态辅助 mkBytes / mkMemberIndex / mkClass / mkSymbol / mkVarDesc）：

- `body[0]`（`BIU_MODULE_NAME_FIELD`）= `biu_bytes`，完整 module 名「builtin」；
- **builtin 内容对象**（§3 实体构造状态）：Class 自指（`type` → 自身）后，Any / Func / TypeSpec / TypeVar / Enum / Symbol / Interface / TypeExp / Module 共 9 个 class 对象（`type` → builtin.Class，成员索引表逐名填充或 NULL）；`builtin.Int` 为普通 class（唯一成员 `$impl`，成员索引表 1 项；`body[5]` 装零值预填充函数，见 [runtime/bigint.md](runtime/bigint.md)）；`builtin.Str` 为普通 class（5 个实例成员、6 个公开类成员 + 隐藏迭代器 class，见 [runtime/string.md](runtime/string.md)）；`builtin.Float` 为普通 class（唯一成员 `$impl` 8 字节；7 个运算符 / Convert 条目，见 [runtime/float.md](runtime/float.md)）；Bool 与 Operator 枚举对象（`type` → builtin.Enum——Bool 符号表 `[False, True]`；Operator 符号表 23 个运算符成员符号，序见 [grammar/exp.md](grammar/exp.md) §5）+ False / True 符号（`type` → builtin.Symbol，`body[1]` = Bool）；None 无实体对象（C NULL）；
- `body[1]`（`BIU_MODULE_VARS_FIELD`）= closure 对象（模块实际变量环境）：`value[0]` = 父 closure（NULL = 链根）+ **27 个 var_desc 模块变量**（§3 变量表表序 None … Set，落在 `BIU_CLOSURE_VAR_BASE + 0..26`；var_desc 最小约定 `[name, value]` 见 [runtime/layout.md](runtime/layout.md) §4）；
- `type` = **builtin.Module** 类型对象（§3 变量表中的 Module；[runtime/layout.md](runtime/layout.md) §6.1 旧约定「构造 builtin module 时 `type` 可能尚未填充」已随 builtin.Module 实体构造完成而解除）；
- `ctx->builtins` = 本 module 对象（`(biu_ptr)mod`；builtin 锚点迁移，§4——runtime_ctx 构造时清零（默认 NULL），由本入口填充；同一 ctx 中该锚点一旦建立，后续根 builtin import 复用，不再构造/初始化第二个 builtin）。

> **运行期装配**：标准方式为经 `biu_import(ctx, NULL, "builtin", biu_module$init$builtin)` 根模块 import。已有合法 `ctx->builtins` 锚点时直接返回该 canonical 实例（不建 module shell、不执行 init；缓存可用时把根 `builtin` 条目对齐到该锚点）；尚无锚点时首次 import 构造并初始化一次，init 填入锚点，后续 import 复用；非空但非法锚点报错。契约见 `src/biu_rt/ops.h` 与 [runtime/runtime.md](runtime/runtime.md) §2 ops 组件。

### 5.2 宏入口 `biu_module$macro$builtin`

**无操作**（不需要做任何工作）：builtin 由 runtime 实现，不存在需经编译期宏机制处理的源码；按标准返回 callee（已初始化 module 对象）。宏入口为无操作（编译器经 `args` 的 `biu_native` 传入编译器上下文，见 [runtime/layout.md](runtime/layout.md) §6.2；当前不消费）。

### 5.3 相关代码描述

| 位置 | 内容 |
|---|---|
| `src/biu_rt/builtin.c` | 两个入口的实现（头部注释含 builtin 定位与一般对象布局说明） |
| `src/biu_rt/bigint.h` / `bigint.c` | `builtin.Int` 的 `$impl` 载荷、构造原语与 `biu_new` 零值预填充（[runtime/bigint.md](runtime/bigint.md)） |
| `src/biu_rt/str.h` / `str.c` / `utf8.h` | `builtin.Str` class、UTF-8 编解码、方法、Add/Compare/Hash 与只读迭代器（[runtime/string.md](runtime/string.md)） |
| `src/biu_rt/flt.h` / `flt.c` | `builtin.Float` class、binary64 算术 / Compare / 双向 Convert（[runtime/float.md](runtime/float.md)） |
| `src/biu_rt/list.h` / `list.c` | `builtin.List` 泛型 class、存储 / 容量 / 方法 / Index ref / 迭代器（[runtime/list.md](runtime/list.md)） |
| `src/biu_rt/dict.h` / `dict.c` | `builtin.Dict` 泛型 class、Hashable 协议、方法 / Index ref / key 迭代器（[runtime/dict.md](runtime/dict.md)） |
| `src/biu_rt/exception.h` / `exception.c` | 运行期异常状态 / trace / `builtin.Exception`（[runtime/exception.md](runtime/exception.md)） |
| `src/biu_rt/layout.h` | module 对象布局与入口宏（`BIU_MODULE_*`）；builtin 入口引用注释 |
| `CMakeLists.txt` | `biu_rt` 目标源列表含 `src/biu_rt/builtin.c` / `src/biu_rt/bigint.c`；链接 `gmp` |
| `test/builtin_test.cpp` | 10 用例：入口符号链接、init 构造（含 GC 两周期存活）、closure 27 变量（None…Set，含 Operator / Int / Str / Float / List / Dict / Exception / 迭代接口 / 装饰器标记 / convert 函数）、元类型对象细节、Operator 枚举符号表（23 符号含 `Hash` / `Convert`、成员不进 closure、索引表 17 项）、类型系统集成（init 自动填充 `ctx->builtins` 锚点）、宏入口无操作、**导出下标契约**（`Builtin.VarIndexContract`：`BIU_CLOSURE_VAR_BASE + i` 的名字 == 名字表 == 顺序表、`biu_builtin_var_at(i)` == `biu_builtin_var(name)`、越界与未注册 → NULL） |
| `src/biu_rt/type_sys.c` | 锚点解析（§4）：`biu_builtin_var_at` 按下标直取（生成代码路径）、`biu_builtin_var` 按名解析（先名字表后按名扫描；消费方含 `builtin.Int` 的 class 解析） |

## 6. 状态与交叉引用

- **已实现**：builtin 模块的两个标准入口（`biu_module$init$builtin` 构造 module 对象与全部 builtin 内容对象并填充 closure、`biu_module$macro$builtin` 无操作）；builtin 内容对象经 module 对象 closure 变量环境访问（§3）；`builtin.Int` 的类型定义、`$impl` 载荷、构造原语、14 个原生数值运算符与 Convert→Float（[runtime/bigint.md](runtime/bigint.md)）；`convert(obj, type)` 类型转换入口（[grammar/exp.md](grammar/exp.md) §5.3）；`builtin.Str` 的 UTF-8 字符串、方法与只读迭代器（[runtime/string.md](runtime/string.md)）；`builtin.Float` 的 binary64 算术 / Compare / 双向 Convert（[runtime/float.md](runtime/float.md)）；`builtin.List` 的泛型容器、Index ref 与迭代器（[runtime/list.md](runtime/list.md)）；`builtin.Dict` 的键值容器、Hashable 协议、Index ref 与 key 迭代器（[runtime/dict.md](runtime/dict.md)）；`builtin.Set` 的唯一元素容器、Hashable、方法与迭代器（[runtime/set.md](runtime/set.md)）。
- **留空（后续工作，见 [roadmap.md](roadmap.md) §3/§4）**：None 实体对象（保持 C NULL）；`Union` / `Intersection` 标记符号量（锚点变量未定义 → type_exp 分支保守）；builtin.Module 成员名定义；`builtin.Int` 的十进制输出 / `to_i64`、`Index` / `LogicNot` 重载与 `hash_map` 以 Int 为键的接线；Float 的浮点字面量 / 格式化 / `Hash` / `Mod`；List 的排序 / 切片 / 深拷贝；Dict / Set 的排序；Set 的集合代数。
- **交叉引用**：类型系统对象布局与判定见 [type_sys.md](type_sys.md)；module 对象布局与编译产物入口标准见 [runtime/layout.md](runtime/layout.md) §6；一般对象布局的 GC 标记视角见 [runtime/gc.md](runtime/gc.md) §2.2.1 / §3.4；`runtime_ctx.builtins` 见 [runtime/call.md](runtime/call.md) §3；前端 module 解析（与运行时打通）见 [module.md](module.md)。
