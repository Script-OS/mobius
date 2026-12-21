# 类定义语法（class / mixin / classmethod）

> 本文描述 `class` 定义语句、`classBlock` 专用块、`mixin` 基类语句，以及内置标记
> `classmethod`。运行期侧的对象布局与实例化流程见 [type_sys.md](../type_sys.md) §5；
> 装饰器机制见 [decorator.md](decorator.md)。

## 1. 文法与块

```text
macro block classBlock
macro block classBlock + letStmt
macro block classBlock + constStmt
macro block classBlock + defStmt
macro block classBlock + enumStmt
macro block classBlock + interfaceStmt
macro block classBlock + mixinStmt
macro block classBlock + pass
macro block classBlock + classStmt

macro stmt  mixinStmt None Keyword("mixin") + Symbol('(')
                          + (namedValue + (Symbol(',') + namedValue)(0, inf))(0, 1)
                          + Symbol(')')
macro classStmt classBlock Keyword("class") + Identifier() + typeArgList(0, 1)
```

| 规则 | 属性 `{category, head, next, tail, tailable}` | 说明 |
|---|---|---|
| `classStmt` | `{1, true, true, true, true}` | 与 `defStmt` / `enumStmt` / `interfaceStmt` 同组号，靠 `tail` 各自收尾 |
| `mixinStmt` | `{0, true, true, false, true}` | **category 0**：不参与分组，故可待在类体首条 |

* **`classBlock` 是专用块**：它的 `subRules` **复用** `commonBlock` 里已注册的
  `letStmt` / `constStmt` / `defStmt` / `enumStmt` / `interfaceStmt` 规则对象（同一个
  `shared_ptr`），再追加 `mixinStmt`、`pass` 与 `classStmt`（自递归 → 类可嵌套）。
  类体成员的文法与模块级**完全一致**，两处不会漂移。
* 类体允许 `pass` 作为**无操作占位**：解析期它满足“类体至少一条语句”的要求；`SemanticCheck`
  的成员抽取（mixin 首条检查 / 重名检查）、`BlockCategory` 分组前的过滤和 IR 成员列表都
  忽略它。分组前移除 `pass` 保证它不会隔断装饰器与被装饰定义。只有 `pass` 的类等价于空类；
  `class C:` 这种完全没有语句的类体仍在解析期 `block parse failed.`。
* `classBlock` **不装配** expression-stmt ⇒ 类体里的普通表达式语句（`pass` 除外）在解析期即
  `block parse failed.`。
* 类体的 `BlockCategory` 分组与 `commonBlock` 共用同一实现，**分组节点仍产出
  `builtin/commonBlock`**（`subId` = 分组编号），因此 category 1 的出口
  （装饰器组装 / `$IR/def` / `$IR/enum` / `$IR/interface` / `$IR/class`）对类体一视同仁。
* 类体里可以写装饰器（`@classmethod` 等）：`decoratorStmt` 在 `initClassStmt` **之后**
  才注册（注册更晚 → `SyntaxConvert` 应用更早），故由装配方在 `initDecoratorStmt`
  之后把它追加进 `classBlock`（`classAttachDecoratorStmt`）。

### 1.1 `mixin` 的位置约束

`mixin(...)` 在类体中**至多出现一次，且必须是第一条**。该约束在 `SemanticCheck`
阶段检查（早于 `BlockCategory`，此时类体子节点还是原始语句）；违反 → 编译期报错。
`pass` 是无操作占位，不参与成员顺序：`pass` 排在 `mixin` 前不构成“mixin 之前已有其它语句”。

`mixin` 的实参必须是**位置式**表达式。产生式用的是 `namedValue`
（`Identifier '=' commonExp` / `commonExp`），因此 `mixin(a = 1)` 能解析，但语义层拒绝
（「mixin 只接受位置实参」）。

## 2. `$IR` 形状

```text
$IR/class
├─ $IR/class_name{名}
├─ $IR/class_spec{ $IR/def_param(subId 0)… }?     ← typeArgList（可省）
├─ $IR/class_mixin{ 表达式… }?                     ← mixinStmt（可省；位置式实参）
└─ 成员（源码顺序）：$IR/var_def / $IR/def / $IR/enum / $IR/interface / $IR/class / $IR/decorated
```

访问器（`src/biuc/class.hpp`）：

| 函数 | 作用 |
|---|---|
| `irIsClassNode` | 节点是否 `$IR/class` |
| `irClassPartOf` | 取指定载荷（`class_name` / `class_spec` / `class_mixin`） |
| `irClassNameOf` | 类名 |
| `irClassSpecParamsOf` | 类型特化参数（`$IR/def_param`，`subId 0`，源码顺序） |
| `irClassMixinArgsOf` | `mixin` 实参表达式（源码顺序） |
| `irClassMembersOf` | 类体成员（排除三个载荷节点与无操作 `pass`，源码顺序） |
| `irIsClassmethodMarked` | 成员是否带类方法标记（`$IR/decorated.subId >= 1`） |

`irGenTable` 因此 **48 → 52**：`$IR/class` → 生成器；
`class_name` / `class_spec` / `class_mixin` → no-op 载荷。

## 3. 成员模型：两张索引表

运行期布局见 [type_sys.md](../type_sys.md) §5.2。类对象有两张索引表，**各自的消费方
与槽位规则不同**：

| 表 | 位置 | 槽位 | 内容 | 消费方 |
|---|---|---|---|---|
| **成员索引表** | `body[3]` | **成员序数** | 实例成员（`let` / `const` / 实例方法） | `biu_new` 建实例；`biu_get` / `biu_set` 按名定位实例成员 |
| **类成员索引表** | `body[7]` | **`8 + 序数`** | 类方法 / 嵌套 `enum` / `interface` / `class` | `biu_get` / `biu_set` 在 class 对象上按名定位 |

两张表都是 `biu_tuple`，`stride = 2`（名称 + 类型约束）：

* 成员索引表**第 0 项恒为 `__init__`**（`type_sys.md` §5.3）；
* 约束槽：`let` / `const` 求值其声明的类型表达式；**方法写 NULL**（无约束 ——
  `biu_member_def` 对 NULL 约束跳过校验，与 `builtin.c` 的 `mkMemberIndex` 一致）；
* 类成员槽位 = `8 + 序数`，因此类对象容量 = `8 + 类成员数`。

### 3.1 实例成员索引表的合并（`mixin`）

`body[3]` 存的**不是**「类体里声明的成员表」，而是 `biu_class_new` 在定义点算出的
**合并表**：

```text
merged(D) = 归并( body[3](B1), body[3](B2), …, 自身成员表 )      // B1,B2 = mixin 列表
```

* **顺序 = 后根序**：各基类按 `mixin` 列表顺序在前、自身成员在最后；基类自己的表已在它的
  定义点合并过 ⇒ 递归 / 传递性自动成立；
* **同名字段只保留一项**：槽位取**首次出现**的位置，约束信息由**后出现者**覆盖
  （自身覆盖基类；基类之间后者覆盖前者）——即「不出现多个同名字段」；
* 实例容量 = 合并表项数，因此 `biu_get` / `biu_set` 在派生类实例上能按名找到基类成员。

无 `mixin` 时不合并，`body[3]` 就是传入表的原指针（指针同一性不变）。

**类成员索引表（`body[7]`）不合并**：类方法 / 嵌套 `enum` / `interface` / `class`
只属于声明它的类。

### 3.2 成员落点（**纯编译期**判定）

| 成员节点 | 落点 |
|---|---|
| `$IR/var_def`（`let` / `const`） | 实例成员 |
| `$IR/def` | 实例成员（方法） |
| `$IR/decorated(subId = 0)` 包着 `def` | 实例成员（方法，装饰链照常应用） |
| **`$IR/decorated(subId >= 1)`** | **类成员**（类方法） |
| **`$IR/decorated` 内含 `@op(...)`** | **类成员**（运算符实现，§6.3） |
| `$IR/enum` / `$IR/interface` / `$IR/class`（含被装饰的） | **类成员**（嵌套类型） |

`classmethod` 是 builtin 导出的**标记对象**（不是函数），编译器识别后把它从运行期
装饰链里摘掉、并把 `$IR/decorated` 的 `subId` 置 1 —— 因此落点无需任何运行期探测。

## 4. 运行期原语

本轮 `src/biu_rt` 新增三个原语（导出符号 153 → **156**）：

```c
// 构造 class 对象：type → builtin.Class、extendType = BIU_CLASS_EXTEND_TYPE；
// body[0..7] = 名 / closure / spec_desc / 成员索引表 / 基类列表 / 预填充函数 /
//              op_table / 类成员索引表；容量 = 8 + 类成员数。
biu_ptr biu_class_new(runtime_ctx *ctx, biu_ptr name, biu_ptr closure, biu_ptr spec_desc,
                      biu_ptr member_index, biu_ptr mixins, biu_ptr prefill,
                      biu_ptr op_table, biu_ptr class_member_index);

// 按名写成员槽并**显式打 tag**：普通实例走成员索引表（槽 = 序数），
// class 对象走类成员索引表（槽 = 8 + 序数），其它内部类型对象拒绝。
// isConst → 值槽打 FIELD_TAG_CONST。
bool biu_member_def(runtime_ctx *ctx, biu_ptr obj, biu_ptr name, biu_ptr value, bool isConst);

// 把**实例方法**函数对象的 self 槽（body[0]）置为正在填充的实例，tag = FIELD_TAG_COMMON。
// 生成代码在成员预填充函数里、把 `def` 成员写进实例槽时调用（§6 / §7）；
// 类方法与 `let f = someFunc` 这类函数**值**成员不调用 —— 它们的 self 保持 NULL。
// 允许 self = NULL（显式解绑）；fn 非函数对象 → 置错。
void biu_func_obj_bind_self(runtime_ctx *ctx, biu_ptr fn, biu_ptr self);

// 把**类方法**函数对象的 Self 上下文槽（body[1]）置为所属 class，tag = FIELD_TAG_COMMON。
// 生成代码在写类成员槽时调用；self 槽（body[0]）不受影响，类方法仍为 NULL。
// 允许 self_source = NULL（显式解绑）；fn 容量不足 / 非函数对象 → 置错。
void biu_func_obj_bind_self_type(runtime_ctx *ctx, biu_ptr fn, biu_ptr self_source);

// 运算符实现登记（§6.3）：按 fn 的**声明参数约束**组
// (左操作数类型, 右操作数类型, 实现) 三元组，懒建 / 追加到 class __op_table[index]；
// 一元运算符右槽 = NULL（builtin.None）。参数个数 != arity、约束里没有 Self、
// 索引越界、fn 非函数 → 置错且不写入。
void biu_op_impl_add(runtime_ctx *ctx, biu_ptr cls, size_t index, biu_ptr fn);
```

函数对象因此固定为 **2 槽**（`BIU_FUNC_OBJ_SIZE`）：`body[0]` = self、`body[1]` = Self
上下文来源，二者独立。`Self` 的解析来源选择 `body[1]` 优先、否则 `body[0]`（见
[layout.md](../runtime/layout.md) §5.1）。

### 4.1 为什么需要 `biu_member_def`

既有的 `biu_set` 无法承担成员定义：

1. 它拒绝覆盖 `FIELD_TAG_CONST` 槽（`ops.c` 的只读分支）；
2. 它把 `extendType != 0` 的内部类型对象**整体**视为只读 —— **类对象正是这一类**，
   因此类成员根本无法用 `biu_set` 填充。

`biu_member_def` 只对**普通实例**与 **class 对象**开放，且只在定义期由生成代码调用；
用户代码路径仍走 `biu_set`（class 对象保持只读）。

### 4.2 运行期 `const` 成员限制

成员索引表没有可读写 tag 槽，`const` 语义只能落在**值槽 tag** 上：

* 定义期：`const` 成员（以及方法 / 类成员）以 `FIELD_TAG_CONST` 写入；
* 此后用户代码对它的 `biu_set` 一律被 `ops.c` 的 CONST 拒绝分支拒绝。

`let` 成员以 `FIELD_TAG_COMMON` 写入，仍可写。

## 5. 代码生成

`irGenerateClass`（`src/biuc/mlir_gen.hpp`）在**定义点**构造类对象，分八步：

1. 求值类名、`spec_desc`（`$IR/class_spec` 的 `$IR/def_param` 表：名 / 约束 / 默认 thunk，无则 NULL；写入 class `body[2]`）；
   随后把本类类型参数名绑定为命名 `type_var` 占位符。
2. 求值 `mixins`（逐实参求值 → 元组，无则 NULL；实参里的类型参数占位符按类环境消解）。
3. 组装**成员索引表**：第 0 项 `__init__`，其后按源码顺序为 `let` / `const` / 实例方法；成员约束保存类类型参数占位符。
4. 组装**类成员索引表**：类方法 + 嵌套 `enum` / `interface` / `class`。
5. 合成**成员预填充函数** `BIU_FN (ctx, callee, args)`：`inst = biu_arg_at(ctx, args, 0)`，
   按源码顺序对每个实例成员求值并 `biu_member_def(ctx, inst, 名, 值, isConst)`；预填充体入口物化实际类类型参数。
6. `biu_class_new(...)` → 类对象。
7. 写类成员：类方法经装饰链后、嵌套类型直接写入类对象（`isConst = true`）；类成员的声明点 / 方法体按实际类类型参数生成。
8. 以**类名**把类对象绑为 **const**（模块 closure / 函数 closure / 栈帧三落点），
   接入既有 `DeferredBind` ⇒ `@dec class C` 自动可用。绑定前先弹出类类型参数占位符块，
   函数作用域内的类名因此落在外层作用域。类定义本身被装饰时，类成员生成
   期间临时清空外层 `DeferredBind`，成员在定义点写入当前类，类名在成员完成后按装饰链
   结果绑定；因此 class 装饰器与类体成员装饰器可以同时存在。

### 5.1 帧槽规划

| 槽 | 内容 |
|---|---|
| 0 | 类名 `biu_bytes` |
| 1 | 成员索引表 |
| 2 | 类成员索引表 |
| 3 | `mixins` 元组 |
| 4 | 类对象 |
| 5 | 类型特化参数表 |
| 6 | 成员约束 / `mixin` 实参的**求值基址**（也复用为成员名暂存槽） |

成员名暂存复用槽 6 的求值栈槽（`state.memberScratch = kBase`），**不是**额外帧变量。
类定义帧的帧变量容量按 `irDecoratorTempCountOfBlock` 计入类成员（含嵌套 class）的运行期
装饰链临时槽；实例成员的装饰链在独立预填充函数帧中统计。

预填充函数是**独立合成的 `llvm.func`**，有自己的帧；其求值栈峰值按实例成员的变量类型 /
初始化表达式、方法定义与装饰器表达式的峰值估算，帧变量额外区域按实例成员运行期装饰链
临时槽数（至少保留 1 个成员名暂存槽）分配。

### 5.2 定向模式

定义生成器共用两个「定向模式」字段，避免复制多份生成逻辑：

```cpp
mlir::Value prefillInst;   // 非空 → 实例成员写 biu_member_def(ctx, prefillInst, …)
mlir::Value memberOwner;   // 非空 → 类成员写  biu_member_def(ctx, memberOwner, …, true)
```

`irGenerateDef` / `irGenerateVarDef` / `irGenerateEnum` / `irGenerateInterface` /
`irGenerateDecorated` 在模式非空时改为「产出对象 + `biu_member_def`」，**不做名字绑定**
（成员名不是外层作用域的变量），因此也不会污染外层编译期作用域。
默认皆空 ⇒ 既有行为逐字不变。

### 5.3 类型参数环境

* **声明点占位符**：类定义点在 `spec_desc` 求值后，把本类类型参数名绑定为命名
  `type_var` 占位符（`biu_named_type_var`），供成员索引表约束、方法签名、类成员约束与
  `mixin` 实参保存。占位符 pin 到类对象完成成员 / 类名绑定；占位符块在绑定类名或类成员
  落点**之前**弹出，类名因此在外层作用域可见。
* **实例侧取值**：预填充体、实例方法与 `__init__` 是独立函数边界；入口从当前实例 / 类
  上下文经 `biu_class_type_arg` 读取实际类类型实参，绑定为 const 局部变量。字段 / 成员
  约束、方法参数 / 返回约束与函数体内的 `T` 因此都指向实际类型。
* **类方法 / `@op` 侧取值**：类方法 / `@op` 实现的函数对象由 `self_type` 槽携带所属类
  特化（`biu_get` 访问 `C{Int}.m` 时派生函数对象并把 `self_type` 设为 `C{Int}`，不会退成
  raw class）。调用时经 `biu_callee_self_context`（`self_type` 优先，否则 `self`）取当前
  类上下文，再读实际类型实参。`@op` / Convert 分派同样按承载类的特化身份派生上下文；
  只有承载侧是 `type_spec` 时才派生，raw class / 旧条目直接复用共享函数对象（不改写
  self 槽）。
* **查找顺序与只读**：方法自身类型参数优先于外层类类型参数，同名时遮蔽；方法体 /
  类方法 / `@op` / 实例方法内的嵌套函数按普通 closure 捕获实际类类型参数，不按调用点
  重新特化。类型参数名在类体 / 方法体中只读，赋值是生成期错误（`不能给 const 变量赋值`）。
  `mixin` 实参和成员约束中的占位符按「函数自身 → 外层类」两层环境消解
  （[def.md](def.md) §6.1 与 [type_sys.md](../type_sys.md) §8.3）。
* **默认值**：类类型参数默认表达式继续走既有 `spec_desc` 默认槽惰性求值，可捕获定义点
  外层局部；方法类型参数默认表达式还可读取外层类类型参数。同一类声明的类型参数默认
  表达式仍不能引用该声明自身的类型参数（§9）。

## 6. `classmethod`

* `builtin.classmethod` 是 builtin 导出的**符号量对象**（`type → builtin.Symbol`），
  **不可调用**；`biu_builtin_var_at` 能取到它，`import from builtin import classmethod`
  也以它为名。
* 判别：装饰器表达式是**裸标识符** `classmethod`（子树只有 1 个 token 且文本为
  `classmethod`）。`@a.b` / `@f(x)` 不受影响。
* 处理（`irMakeDecoratedFromGroup`）：
  1. 从运行期装饰链里**摘除**（它不是可调用值，绝不能出现在 `biu_invoke` 里）；
  2. `$IR/decorated` 的 `subId` 置 **1**，表示「本定义带类方法标记」。
* 若摘除后**一个装饰器都不剩**，仍产出 `$IR/decorated`（`subId = 1`、0 个装饰器子节点）；
  `irGenerateDecorated` 对 `subId >= 1 && decorators.empty()` 不报错，直接产出定义对象并绑定。
* 类方法：写入**类成员**部分与类成员索引表；**不**进成员索引表、**不**被预填充函数处理。
* **类方法没有绑定的实例 self 槽（小写 self 读取得到 `None`）、但有 Self 上下文**：它不经过实例预填充，函数对象的
  `BIU_FUNC_OBJ_SELF_FIELD` 保持 NULL；写类成员时把
  `BIU_FUNC_OBJ_SELF_TYPE_FIELD` 绑为所属 class（`biu_func_obj_bind_self_type`）。
  因此类方法的参数 / 返回约束中的 `Self` 仍解析为所在类。实例方法则在预填充时挂上
  实例（`body[0]`），`Self` 从实例推导（§7）。方法体内的 `Self` 表达式通过同一 Self
  上下文解析为当前原始 class；声明点约束仍保存占位符。

### 6.1 语义约束

| 规则 | 处理 |
|---|---|
| `@classmethod` 只能修饰 `def` | 修饰 `enum` / `interface` / `class` → 编译期报错 |
| `@classmethod` **直接**修饰 `__init__` | 编译期报错 |

`__init__` 必须留在成员索引表第 0 项、由 `biu_new` 从**实例槽**按名取函数对象；
类方法不进成员索引表，两者互斥。

### 6.2 与其它装饰器的叠加

`@classmethod @dec def m()`：`classmethod` 被摘除，`dec` 照常参与运行期装饰链，
结果仍按「类成员」落点写入（装饰链在定义点求值，落点由编译期标记决定）。
`@dec @classmethod def m()` 同样可用：标记不管出现在链的哪一层都会被摘除，剩余运行期链
顺序不变；装饰后的函数对象仍绑定为类成员，参数 / 返回约束中的 `Self` 仍解析为所属类。

`@op(...)` 同理：它同样不参与运行期链，可与 `@classmethod` 叠加（标记幂等），
落点恒为类成员（§6.3）。

### 6.3 运算符实现装饰器 `op(operator: Operator)`

`builtin.op` 是 builtin 导出的**真实函数对象**（`type` → 函数描述对象、
`extendType = BIU_FUNC_EXTEND_TYPE`，参数 1 项 `operator: builtin.Operator`）——
与 `classmethod`（符号量、不可调用）不同，`@op(...)` 在文法上就是一次合法函数调用。
编译器在**装饰器位置**识别 `op(Operator.<名>)` 后：

1. 从**运行期装饰链**摘除（不产生 `biu_invoke`），但保留 `$IR/decorator` 子节点
   （生成阶段据此定位槽位）；
2. 按实参里的成员名在**编译期**定位 `__op_table` 槽位（`op_enum.h` 的 `biu_op_index`；
   前端名字表与运行时 `biu_op_index_table` 逐项一致，由 `[type_sys]` 的
   `OpDecorator.NameTable` 交叉校验）；
3. 落点按**类成员**处理，`self` 槽保持 NULL、`Self` 上下文槽 = 所属 class
   （`biu_func_obj_bind_self_type`）；**不要求**另写 `@classmethod`（写了也接受）。

生成阶段在该成员写进类成员槽之后调用
`biu_op_impl_add(ctx, cls, index, fn)`：按 `fn` 的**声明参数约束**组
`(左操作数类型, 右操作数类型, 实现)` 三元组、懒建 / 追加到 `class.__op_table[index]`
（一元运算符右槽 = `builtin.None`）。此后 `a + b` / `-a` / `a < b` 经既有
`biu_call_op` / `biu_compare` 分派到该实现（[type_sys.md](../type_sys.md) §5.2.2）。

**`@op(Operator.Convert)` 的特例**（[type_sys.md](../type_sys.md) §5.2.3）：声明仍要求
恰好 1 个参数且约束为 `Self`，但**声明的返回类型即目标类型**；`biu_op_impl_add` 读取函数
描述的返回约束，写入 `(目标类型, NULL, 实现)`（左槽不是操作数）。`convert(obj, target)`
经 `biu_call_convert` 在源类的 Convert 表中按目标类型精确匹配；**没有隐式恒等回退**。
示例：

```
class A:
    @op(Operator.Convert)
    def to_b(x: Self) -> B:
        ...
```

| 规则 | 处理 |
|---|---|
| `@op` 只能修饰 `def` | 修饰 `enum` / `interface` / `class` → 编译期报错 |
| `@op` **直接**修饰 `__init__` | 编译期报错 |
| 同一 `def` 上 `@op` 至多一次 | 编译期报错 |
| 实参个数必须为 1 且为位置式 | `op()` / `op(a, b)` / `op(operator = ...)` → 编译期报错 |
| 实参必须是 `Operator.<名>` | 非 `builtin.Operator` 成员 / 未知名 → 编译期报错 |
| 实参必须占 `__op_table` 槽位 | **六比较符**（`LT`/`LE`/`GT`/`GE`/`EQ`/`NEQ`）经 `Compare` 协议统一实现、不占槽位 → 报错并提示改用 `Operator.Compare` |
| 参数个数 = arity | 一元 1、二元 2；不符 → 编译期报错 |
| **至少一个参数的约束是 `Self`** | 无 → 编译期报错（括号包裹的 `(Self)` 也算）；Convert arity 1，因此唯一参数必须为 `Self` |
| Convert 的返回类型 | 运行期注册要求非 `None` 的类型对象；不是类型对象 → 类初始化置错、不写入表 |
| 只能用于**类方法**（类体中的 `def`） | 模块级 / 函数内使用 → 生成期报错（`irGenerateDecorated`） |

`biu_op_impl_add` 在运行期**再次**校验参数个数 / `Self` 约束 / 索引范围（防宿主或装配
缺陷），失败置错且**不写入** `__op_table`（无半成品）。Convert 另要求返回约束是非 NULL
类型对象，并把它存为目标类型（[type_sys.md](../type_sys.md) §5.2.1 / §5.2.3）。
`__op_table` 与类成员索引表一样**不随 `mixin` 合并**：实现只属于声明它的类（Convert
同样只查源对象所属类，基类的 Convert 表不继承给子类）。

## 7. 实例化流程

`biu_new`（[type_sys.md](../type_sys.md) §5.4 / §5.6）：

1. 按**合并后成员索引表长度**建空实例，`type` = 该类；
2. **后根序**执行成员预填充函数：
   `postorder(D) = postorder(各基类，按 mixin 列表顺序) ++ [D]`，每个类**恰好执行一次**
   （菱形继承的共同基类只跑一次）。基类的预填充同样传**派生类的（合并后）**索引表，
   因此基类成员能按名落到正确槽位；基类是类型特化的类时先解算消占位。
   「已访问」集合用 **pinned `biu_tuple`**（一般 GC 对象）承载、按需翻倍扩容（不用裸堆
   内存）—— 其中的 class 指针因此在整段预填充期间对 GC **可达**，而预填充会执行用户代码、
   触发大量分配；
3. 写入序即「基类 → … → 最派生类」⇒ 同名成员的**最后写者是最派生类**，与 §3.1 的
   「同名字段后增加覆盖」一致；
4. 调用 `__init__`：**按名**在合并表定位，函数对象取自实例槽，先挂 self 再调用。
   派生类未定义 `__init__` 时**继承基类的 `__init__`**（合并表里保留基类那一项）；
   派生类自己定义了则同名项被覆盖（槽位仍是第 0 项），调用的是派生类的。

**`__init__` 只生成一份函数体（类成员原型 + 派生）**：`__init__` 在类定义处按**类成员**
生成（一份函数体 + 一个描述对象 + 一个函数对象，写入类成员槽 `8 + 序数`、const），
即 **`__init__` 原型**（self = NULL、Self 上下文 = 所属 class）；成员预填充函数**不重复生成**
它，而是：

```
cls        = biu_arg_at(args, 2)                  // 预填充入参第 3 项 = 所属 class
proto      = biu_get(cls, "__init__")             // 类成员槽里的原型
initFn     = biu_func_obj_derive(proto, inst)     // **派生**：共享描述对象，body[0] = 本实例
biu_member_def(inst, "__init__", initFn)          // 写实例槽（非 const，见下）
```

* `biu_func_obj_derive` 只复制**描述对象指针**并写 `body[0]`，不产生函数体 / 新描述对象；
* 实例槽的写入是**非 const**：后根序下基类先写、派生类后写（「最后写者胜」）——
  `__init__` 是唯一会被同一实例写多次的成员（每个类都有自己的副本），写 const 会让派生类的
  副本被 `biu_member_def` 的 CONST 保护拒掉；
* 因此 `C.__init__` 也是可读的类成员（原型，类方法形态），`super(...)` 正是从它取描述对象。

**预填充函数的 closure**：成员预填充函数对象在**类定义点**按与嵌套 `def` 完全同款的规则
取得定义处 closure —— 本帧拥有自己的 closure → `biu_frame_closure(frame)`，否则 →
`biu_callee_closure(callee)`；同一个值也写进类对象的 `body[1]`。预填充体自身不拥有 closure，
它读外层名字时沿 `biu_callee_closure(自己)` 得到的就是这条链，因此类体内的初始化 /
装饰器表达式**可以**引用外层名字（模块级变量、外层函数的局部变量）。相应地，捕获分析把
**类体**当作一次嵌套边界：外层函数的局部变量被类体引用时会计入该函数的 closure
（[def.md](def.md) §5）。

**实例方法的 self**：预填充函数把 `def` 成员写进实例槽的**同时**调用
`biu_func_obj_bind_self`，把该函数对象的 `body[0]` 置为该实例 —— 因此实例上取到的每个
实例方法都带正确 self（不只 `__init__`）；`body[1]`（Self 上下文）保持 NULL，`Self`
从实例推导。类方法不经预填充，`body[0]` 保持 NULL，但写类成员时调用
`biu_func_obj_bind_self_type` 把 `body[1]` 绑为所属 class，因此参数 / 返回约束中的
`Self` 解析为所在类。
注意这是「self 绑定在**函数对象**上」而非调用期绑定：`let f = p.m` 之后 `f()` 仍带 `p` 的
self；方法体通过小写关键字 `self` 读取该槽，而不是通过隐式形参接收。`p.m()` 仍**不会**把实例作为隐式实参传给方法体，调用约定和参数表不变。类方法、`@op` 实现、普通函数和嵌套函数的该槽为 NULL，因此这些函数体中的 `self` 读取为 `None`。

**未定义 `__init__` 时**：成员索引表第 0 项仍是 `__init__`（满足 §5.3 的格式要求），
但预填充函数不写该槽 ⇒ 实例槽为 NULL ⇒ `biu_new` 读到 NULL 即跳过，
行为等价于一个空的 `__init__`。

### 7.1 `super(type, *initArgs)`：编译器特殊函数

在**实例方法**体里显式调用某个 mixin 类型的 `__init__`：

```biu
class Derived:
    mixin(Base)
    def __init__(p: Any) -> Any:
        seen = super(Base, p)   # 以本实例为 self 调用 Base.__init__(p)
        return seen
```

**定位**：`super` **不是** builtin 导出变量、**不是**关键字，也没有运行期函数对象 ——
它是**编译器特殊函数**。判据（`irIsSuperCall`）：

* 调用表达式的 callee 是**裸 `Var` 原子**且文本为 `super`；
* 且该名在编译期作用域里**未定义**（因此本来会走「未定义标识符」）。

满足时直接降级为一次 `biu_super(ctx, calleeArg, typeValue, 位置实参元组)`：

* `calleeArg` 是 `BIU_FN` 的 **callee 参数** = *正在执行的函数对象* ⇒ `self` 从它身上取，
  **不需要任何额外的捕获状态**（`ctx` 无新字段、帧无新槽、参数表无可变参数约定）；
* 第 0 个实参是目标类型；其余实参按源码顺序装进一个 `biu_tuple`（零个 = 零长元组）；
* 具名实参 / 零实参 → **编译期错误**。

**运行期**（`biu_super`）：

1. `self = biu_func_obj_self_source(callee)`，且必须是**普通实例**（其 `type` 是 class）——
   模块级 / `@classmethod` / 嵌套函数里没有实例接收者（小写 `self` 读取为 `None`），直接置错；
2. 目标类型须为 class 或 raw 为 class 的 type_spec；
3. 在目标类的**类成员索引表**（`body[7]`）按名 `__init__` 取**原型**函数对象；
4. **临时派生**：`biu_func_obj_derive(proto, self)` —— 共享描述对象、只写 `body[0]`，
   因此 `biu_call` 的 `Self` 约束解析为**当前实例的 class**；原型与实例槽中的共享对象
   **一律不改写**；
5. `biu_call(temp, 实参元组)` 后 unpin，返回被调 `__init__` 的结果。

**边界（本轮）**：只查**指定类型自身**的 `__init__`（类成员索引不随 `mixin` 合并，
不遍历 MRO）；零参形式 `super()` 不支持；仅位置实参；`@classmethod` / 模块级 / 嵌套函数内
调用因无实例 self 而报错；用户可用同名变量遮蔽（`let super = ...` 后回到普通调用）。

## 8. 语义检查一览

| 规则 | 阶段 |
|---|---|
| `class` 缺名 / 结构非法 | `SemanticCheck` |
| `mixin` 至多一次且必须是类体第一条 | `SemanticCheck` |
| `mixin(...)` 只接受位置实参 | `SemanticCheck` |
| 类体成员重名 | `SemanticCheck` |
| 类名与同块 `def` / `enum` / `interface` / `let` / `const` / `class` 查重 | `SemanticCheck` |
| 类体出现非成员语句（`pass` 除外） | 解析期（`block parse failed.`） |
| `@classmethod` 误用（非 `def` / `__init__`） | `SyntaxConvert`（分组出口） |
| `@op` 误用（非 `def` / `__init__` / 实参非法 / arity / 无 `Self` 约束 / 重复） | `SyntaxConvert`（分组出口） |
| `@op` 用在类体之外 | 生成期（`irGenerateDecorated`） |

类名以 **const** 登记进模块根 `scope`（`VarRegister`），与 `def` / `enum` / `interface` 同款。

## 9. 非目标与已知限制

* **类型参数在声明体内的位置**：类类型参数已可用于成员约束、方法 / 类方法 / `@op` 的参数与返回约束、类体 / 方法体 / 嵌套函数；类定义点的 `mixin` 实参与成员约束按两层环境消解。仍不支持的是**类型参数自身的约束**引用该声明 / 类的类型参数，以及**同一类声明的类型参数默认表达式**引用该类自身的类型参数（默认值 thunk 在声明点生成，`spec_desc` 默认槽没有部分实参协议）。
* **类型参数默认值**：`class C{T: Any = Int}` 的默认值 thunk 在特化时求值；`C{Int}` / `C{}` 与尾部省略语义保持既有规则，裸 `C()` 被 `biu_new` 拒绝，无类型参数列表的普通 class `C()` 保持合法。方法类型参数默认表达式可读取外层类类型参数。
* **`__op_table` 的继承**：`@op` 把实现登记到**声明它的类**（`body[6]`），不随 `mixin`
  合并（与类成员索引表同款）；`builtin.Int` 自身的 `Compare` / 算术实现仍留空。
* **第三方装饰器复用 `classmethod`**：`classmethod` 是**标记对象**、由编译器静态识别，
  因此「某个装饰器内部返回 / 产生 classmethod 标记」无法被识别 —— 这是本轮刻意的取舍。
* **`mixin` 与 `__init__`**：`super(type, ...)` 可按名调用**指定类型自身**的 `__init__`
  （§7.1）；但类成员索引不随 `mixin` 合并，因此**不遍历 MRO**、零参 `super()` 不支持。
* **抽象类 / 接口实现的静态校验**：未实现。
* **类成员可读写性分级**：只有 `let` 可写，`const` / 方法 / 类成员一律只读；
  「只写」「读写」等分级未实现。
* **类成员索引表（`body[7]`）不随 `mixin` 继承**：类方法 / 嵌套 `enum` / `interface` /
  `class` 只属于声明它的类（本轮只合并实例成员索引表 `body[3]`，见 §3.1）。
* **`self` 是值关键字，不是隐式形参**：`self` 读取函数对象自身的 self 槽；实例方法与 `__init__` 得到实例，类方法 / `@op` 实现 / 普通函数 / 嵌套函数得到 `None`。它不进入函数参数表或接口方法签名，也不从外层方法捕获实例；模块初始化、类预填充和默认值 thunk 等没有用户 `def` 函数体的生成上下文拒绝 `self`。`Self` 作为独立表达式在具有当前类型上下文的方法体（实例方法、`__init__`、类方法、`@op` 实现）中通过函数对象的 Self 上下文解析为当前原始 class；`let x: Self`、`x is Self` 等局部用法在方法体内可用。普通函数和无自身 Self 上下文的嵌套函数仍求值为无名 `type_var` 占位符；声明点约束仍保存占位符。

## 10. 测试与示例索引

| 位置 | 内容 |
|---|---|
| `grammar_test/class/demo_class.biu` | 示例：实例成员 / 实例方法 / 类方法 / `mixin` / 嵌套 `enum`、`interface`、`class` / 无 `__init__`；末尾含一段 `@op` 片段（成员落点） |
| `grammar_test/op/demo_op.biu` | 示例（`@op` 的可执行 oracle）：`Operator.Add`（二元）/ `Operator.Neg`（一元）/ `Operator.Compare`，以及 `a + a` / `-a` / `a < a`（→ `False`）/ `a <= a`（→ `True`）四条使用语句；由 `ClassRuntime.JitOpDemo` 读取并 JIT 执行 |
| `grammar_test/class/demo_super.biu` | 示例（`super` 的可执行 oracle）：`Derived(mixin(Base))` 的 `__init__` 里 `super(Base, p)` 转交 `Base.__init__`，返回值写回模块级变量；由 `ClassRuntime.JitSuperDemo` 读取并 JIT 执行 |
| `test/class_test.cpp` | `[class]` 标签（编译期 / MLIR 产物级）：文法、属性、`$IR`、语义检查、**类体 `pass` / 空类（`Class.BodyPass`）**、`biu_member_def` 调用与 `biu_invoke` 计数、实例方法 `biu_func_obj_bind_self` / 类方法 `biu_func_obj_bind_self_type` 的生成、`@op` 的摘链 / 落点 / `biu_op_impl_add` 生成与全部拒绝路径；泛型类代码生成与只读（`Class.GenericTypeParamMemberCodegen` / `Class.GenericTypeParamReadOnly`） |
| `test/class_runtime_test.cpp` | `[class-runtime]` 标签（**执行级**）：`biu_class_new` / `biu_member_def` 的形状与错误路径、运行期 `const` 只读、`classmethod` 是对象不是函数；JIT 端到端（实例成员预填充、**类体 `pass` / 空类实例化（`ClassRuntime.JitBodyPass`）**、无 `__init__`、mixin、类方法落点、**类方法 self=NULL 且 Self 上下文=所属类**、**`@op` 经 `__op_table` 分派 `+` / `-` / `<`**、嵌套类型、const 写被拒）；泛型类类型参数（`ClassRuntime.JitGenericClassTypeParams` / `JitGenericInterfaceAndOperator`：字段 / 实例方法 / 类方法 / `@op` / 嵌套函数 / 接口约束与只读写入） |
| `test/compile_test.cpp` | `classStmt` / `mixinStmt` 的 `TransformRule` 形态与计数 |
| `test/builtin_test.cpp` | `classmethod` 作为第 19 个 builtin 导出变量（符号量）；`op` 作为第 20 个、`convert` 作为第 21 个（**函数对象**，`Builtin.OpDecorator` / `Builtin.ConvertFunction`） |

## 11. 交叉引用

* [type_sys.md](../type_sys.md) §5 —— 类对象布局、成员索引表格式、实例化流程
* [decorator.md](decorator.md) —— 装饰器文法与 `$IR/decorated`
* [def.md](def.md) / [enum.md](enum.md) / [interface.md](interface.md) —— 类体可用的成员定义
* [var.md](var.md) —— `let` / `const` 的约束与初始化语义
* [compile.md](../compile.md) —— `irGenTable` 与转换阶段
