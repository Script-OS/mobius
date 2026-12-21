# 函数定义语句 `defStmt`

> 状态：**已实现**（文法 / 语义检查 / `$IR/def` / 代码生成 / 闭包捕获）。
> 本文只描述**仓库里真实生效**的行为；未实现的部分集中在 §7，已知缺陷见 §9。

## 1. 文法

三条辅助结构与一条语句（macro stmt 表示法，见 `docs/grammar/macro.md`）：

```
argItem     = Identifier() + (Symbol(":") + condExp)(1, 1) + (Symbol("=") + condExp)(0, 1)
typeArgList = Symbol("{") + (argItem + (Symbol(",") + argItem)(0, inf))(0, 1) + Symbol("}")
argList     = Symbol("(") + (argItem + (Symbol(",") + argItem)(0, inf))(0, 1) + Symbol(")")

macro stmt defStmt commonBlock Keyword("def") + Identifier() + typeArgList(0, 1)
                                + argList + Symbol("->") + condExp
```

* `argItem` —— 一个参数描述单元：参数名 + **必需的类型约束** + 可选默认值。
  **值参数与类型特化参数共用同一个节点**，因此**两处的类型约束都必须写**：
  * 值参数：`def f(a)` / `def f(a = 1)` / `def f(a: Int, b = 1)` → **解析期失败**；
  * 类型特化参数：`def f{T}(a: T) -> T` → **解析期失败**，须写成
    `def f{T: Any}(a: T) -> T`（或 `{T: Int}` 等具体约束）。
  报错形态与既有文法违规同一通路：`block parse failed.`（带 `文件:行:列`）。不想要约束时
  显式写 `Any`；默认值仍可选——类型特化参数的默认值由生成期写入 `spec_desc` 的默认槽，并由 `biu_type_spec` 在省略尾部参数时惰性求值（§4）。
* `typeArgList` —— 类型特化参数列表，**可为空组 `{}`**（等价于不写）——
  「约束必写」约束的是**每个参数项**，不是要求至少一项。
* `argList` —— 一般参数列表，`()` 表示无参数。
* **两个列表都不接受尾逗号**：载荷是 `SeqNode{ 首项, (',' 项)* }`（只有两个节点），
  故 `def f(a: Int,)` / `def f(a: Int, b: Any,)` / `def f{T,}(a: T)` / `def f{T: Any,}(a: T)`
  全部在解析期失败（`block parse failed.`）—— 与上面 §1.1 的形式文法
  `(argItem + (Symbol(",") + argItem)(0, inf))(0, 1)` 完全一致。
  （`commonExp` 自己的列表是另一套规则，尾逗号仍合法，见 [exp.md](exp.md) §6。）
* 第二栏 `commonBlock` 表示**缩进子块就是函数体**（与 `while` / `for` / `block` 同款：
  `StmtRule::parse` 在 rootNode 之后消费 `:` + 换行 + 子块）。
* `condExp` = `makeCondExp(commonExp)`（`control.hpp`）：`commonExp` 去掉二元 `Range`
  运算符——`def f() -> Int:` 末尾的 `:` 是**函数体引导符**，不是 Range。要写 Range 需加括号。

语句属性（`parser.hpp` 的 `StmtAttr`）：

| 字段 | 值 | 含义 |
|---|---|---|
| `category` | `1` | 独立分组编号（`1` = 函数定义） |
| `head` | `true` | 可作分组第一条 |
| `next` | `true` | 可接在同类语句之后 |
| `tail` | `true` | **封口**：每条 `def` 自成一组 |
| `tailable` | `true` | 可作为分组末条 |

`def` 是保留关键字（不能再作变量名 / 函数名）。

## 2. AST 与 `$IR`（两跳）

第一跳（`defStmt` 自身的 SyntaxConvert）：

```
$IR/def {
  $IR/def_name{ 名字 token },
  $IR/def_spec{ $IR/def_param(subId 0){ 名, $IR/def_param_type?, $IR/def_param_default? } … }?,
  $IR/def_param(subId 1){ 名, $IR/def_param_type?, $IR/def_param_default? } …,
  $IR/def_ret{ 返回值约束表达式 },
  $IR/def_body{ 语句… }
}
```

* 省略的部分**不伪造空节点**：无 `typeArgList` → 没有 `$IR/def_spec`；无默认值 →
  没有 `$IR/def_param_default`。**类型约束不可省**（`argItem` 的 `:` 组 `(1, 1)`，值参数与
  类型特化参数共用同一节点），因此**两类参数都恒有 `$IR/def_param_type`**；缺它的形态只
  可能来自宿主手写 `$IR`（此时生成期按 `builtin.Any` 兜底）。
* 参数名是 `$IR/def_param` 的**首个裸 token**（不另设子节点）。
* `$IR/def_body` 是**展平**的语句体（子块包装层被去掉，体语句保持原规则名，等待后续
  SyntaxConvert 轮次各自降级）。

第二跳（`builtin/commonBlock` 的 `subId == 1` 分组）：`irMakeDefFromGroup` 校验分组里
**恰有一个** `$IR/def` 后**展平**返回——因为 `tail = true` 保证分组只含一条语句，不引入
额外包装节点。

## 3. 语义检查与名字登记

`SemanticCheck` 阶段（`defSemanticCheck`）：

1. 结构校验（缺名字 / 缺参数表 / 缺返回值约束 / 缺体 → 报错）。
2. 参数名在同一表内唯一。
3. 类型特化参数名唯一；默认值不在此阶段拒绝。
4. **名字唯一性**（与本块先前的 `let` / `const` / `def` 比较）。

> 第 4 条为什么放在 SemanticCheck 而不是 VarRegister：`BlockCategory` 阶段会把连续同
> `category` 的语句打包成分组 block，而 `def` 是 `category = 1` + `tail = true` → 每条
> `def` **自成一组**；分组之后再扫描兄弟就只剩它自己，看不见相邻语句。

`VarRegister` 阶段（`defRegister`）：把函数名以 **`isConst = true`** 登记进
`ImportState::rootScope`（仅文件根 block），使**后续**语句（`let` / `const` / `import` /
`def`）能看见它。

**函数名是一个 const 变量**：模块根 → 模块 closure；嵌套 block → 本函数栈帧；若被内层
函数捕获 → 本函数 closure（都是 `isConst = true`）。

## 4. 代码生成

### 4.1 函数体 = module 级 `llvm.func`

MLIR 的 `func.func` 不能嵌套，且函数体需要**自己的栈帧**与**自己的 CFG 块**
（`break` / `continue` 不可跨函数）。故每个 `def` 生成一个**顶层** `llvm.func`：

```
llvm.func @biu_def$<mangle(模块全名)>$<mangle(函数名)>$<序号>(ptr, ptr, ptr) -> ptr
```

签名 = `BIU_FN`：`(ctx, callee, args) -> ptr`。默认值 thunk 的名字是
`…$dflt$<参数下标>`。序号由 `IrGenState::defSeq` 按生成顺序递增（确定性）。

**为什么用 `llvm.func` 而不是 `func.func`**：定义点需要函数**地址**填进 `biu_native`，
而 `llvm.mlir.addressof` 只引用 `llvm.func` / `llvm.mlir.global`。`func.constant` 也能
降级，但结果类型必须是**函数类型**、且会留下 `builtin.unrealized_conversion_cast`，需要
给每个消费者（JIT / `mlir-opt`）额外加 `reconcile-unrealized-casts`；实测两条通路都能
正确取址，选前者以保持模块干净（`llvm.func` 体内 `cf.br` / `cf.cond_br` / `llvm.call` 均正常，
已由 `[def]` 的 JIT 用例锁定）。

### 4.2 函数体入口

```
%caller = biu_frame_current(%ctx)
%frame  = biu_frame_enter(%ctx, peak + frameVars)
[若本函数有被内层捕获的变量]
  biu_frame_open_closure(%ctx, %frame, biu_callee_closure(%ctx, %callee), N)
; 每个参数 i：
;   值   = biu_arg_at(%ctx, %args, i)
;   约束 = biu_func_param(%ctx, %callee, i)      ← 声明约束 + Self 上下文解析
;   被捕获 → biu_closure_var_def(own closure, slot, 名, 约束, 值, false)
;   否则   → biu_var_def(%frame, base+slot, 名, 约束, 值, false)
<体语句：irDispatch>
biu_frame_leave(%ctx, %caller)
llvm.return <builtin.None>
```

参数**约束**不能在体内重算（那是定义点的表达式），故新增 `biu_func_param` 从 `callee`
自己的描述对象读第 `i` 个参数的声明约束，并按 callee 的 Self 上下文（类方法 = 所属
class、实例方法 = 实例）解析其中的裸 `Self`（其它约束原样返回）。

### 4.3 定义点装配（外层函数当前块）

```
%name   = biu_bytes_new("f")
%spec   = 类型特化参数表（无则 NULL）
%args   = 参数表：每组 3 槽 = 名 / 约束 / 默认值工厂
%ret    = 返回值约束
%native = biu_native_new(%ctx, llvm.mlir.addressof @biu_def$…)
%closure = <外层拥有自己的 closure ? biu_frame_closure(%frame) : biu_callee_closure(%callee)>
%fnObj  = biu_func_new(%name, %spec, %args, %native, %ret, %closure)
<定义 const 变量：被捕获 → biu_closure_var_def；模块作用域 → biu_scope_var_def；否则 biu_var_def>
```

模块 init 入口在生成任何顶层定义前先调用 `biu_scope_reserve` 预分配完整模块 closure；因此
顶层 `def` 的 `%closure`（无自己 closure 时取 `biu_callee_closure(%callee)`）指向稳定的模块
环境。后续模块级 `let` / `const` / `import` / 定义名优先填入该 closure 的空槽，提前创建的
函数对象仍能在之后读到这些绑定。

**默认值**：`biu_call` 的默认值机制是「调用 native 工厂」（`call.c` 步骤 7）。故每个带
默认值的参数生成一个**无参 thunk** `llvm.func`，包成 `biu_native` 填进参数表的
`BIU_PARAM_DEFAULT_OFF`；类型特化参数的默认值同样生成 thunk 写入 `%spec`（供 `biu_type_spec` 尾部填充）。thunk 与函数体一样是**嵌套函数边界**，因此也可捕获外层变量；
`call.c` 以 `factory(ctx, **callee**, emptyTuple)` 调用它，thunk 遂能经
`biu_callee_closure` 拿到定义处 closure。

**容量规划**（必须与生成顺序逐项吻合，否则运行期原语立刻置错）：

* 求值栈峰值 `irDefPeak` = `max(6, 5 + max(各约束 / 默认值 / 返回约束的峰值))`
  （槽 0 名字、1 spec 表、2 参数表、3 返回约束、4 native，表达式从槽 5 起复用）。
* 帧槽 = 未被捕获的声明（`$IR/var_def`、`$IR/def`、`for` 迭代变量、参数）各 1 槽；
  **被捕获的声明不占帧槽**，改为占 closure 槽（`IrGenState::nextClosureSlot`）。
* `irBindModuleScope` 预扫描增 `$IR/def` 的函数名（`isConst = true`）。

### 4.4 规则表

`irGenTable` 27 → **35** 项：`$IR/def` 用真 handler，另 7 个载荷节点
（`def_name` / `def_spec` / `def_param` / `def_param_type` / `def_param_default` /
`def_ret` / `def_body`）为 no-op。

## 5. 闭包捕获

> 审批要求：「当一个变量被内层函数访问时，这个变量应当被注册在 closure 中」。

### 5.1 为什么必须捕获

内层函数运行期只拿到三个入口值（`ctx` / `callee` / `args`），唯一通向外层的桥是
**callee 的 `__closure`**（`biu_callee_closure`）。外层栈帧随外层返回即失效，所以
「被内层访问的外层变量」必须搬进外层**自己的 closure**（随函数对象存活）。

### 5.2 层模型（编译期与运行期逐层对齐）

* 一个函数开自己的 closure **当且仅当**它有 ≥ 1 个被捕获的变量
  （`IrGenState::hasOwnClosure`、`IrClosurePlan::ownsClosure`）。
* 编译期 `LexicalScope` 的 closure 层栈：模块层恒在底（模块级变量 / import 绑定），
  **每个开 closure 的函数体压入一层**（`pushFunctionClosureScope` / `pop`），不开的不压。
* `VarBinding.depth` = 在「拥有 closure 的层」栈中的距离；`irResolveClosure` 起点 =
  拥有自己的层 → `biu_frame_closure(frame)`，否则 → `biu_callee_closure(callee)`；
  **hops = depth**（不做任何偏移修正）。
* 定义点按同一判据取 closure（§4.3），因此**跳过没有 closure 的函数层**，两侧对齐。
* 模块层 closure 由 module init 入口用 `biu_scope_reserve` 预分配完整槽位；后续模块绑定优先
  填空槽。顶层函数/类保存的模块 closure 因此保持稳定，后置 `let` / `const` / `import` 对
  之后调用可见；未初始化槽仍保持 NULL 并在读取时报错。

### 5.3 被捕获变量的落点

`let` / `const` / `def` 的函数名 / `for` 迭代变量 / 参数，若被捕获 → 用
`biu_closure_var_def` 写 **closure 槽**（不再占帧槽），读写走
`biu_closure_var_at` / `biu_closure_var_set`。编译期绑定：

* 块层：`bindBlockClosureVar(name, slot, isConst)`（`VarPlace::Closure`，depth 0），
  保持块作用域遮蔽语义；
* 函数 closure 层：`bindClosureVar(name, slot, isConst)`，供内层函数按名解析 → depth ≥ 1。

### 5.4 捕获分析 `closure.hpp`

`irClosurePlanOf(函数体, 参数名, 外层已声明名)` → `IrClosurePlan{captured, ownsClosure}`：

* 按**块作用域栈**遍历 `$IR`：`commonBlock` / `if_body` / `loop_body` 是块；
  `$IR/def` 的**函数体、值参数默认值与类型参数默认值**是嵌套函数边界，**参数约束**属外层（定义点求值）。
* `$IR/class` 的**类体**同样是一次嵌套边界：成员初始化 / 装饰器表达式在**成员预填充函数**
  里求值（不是定义点），因此外层函数的局部变量被类体引用时必须计入捕获；`mixin` 实参与
  类型特化实参仍在**定义点（外层）**求值（[class.md](class.md) §7）。
* 声明点：`$IR/var_def` 的名字、`$IR/def` 的函数名、`for` 的迭代变量、参数，以及函数声明自身的**类型参数名**（函数体内作为只读绑定；被内层函数引用时按普通局部捕获）。类类型参数由类预填充 / 方法入口物化，见 [class.md](class.md) §5.3。
* `$IR/return` 的取值表达式按普通表达式遍历：直接 `return captured`、`return ref(captured)`，以及 `if` / 循环块内的 `return` 都产生引用；裸 `return` 没有表达式子节点，不产生引用。引用解析仍遵循块作用域与嵌套函数边界规则。
* 在嵌套边界内引用的**本函数声明** → 标记捕获（递归下探，两级以上同样成立）。
* closure 槽号按**声明出现顺序**分配（与生成器逐条发射声明的顺序一致）。
* `outerNames`（模块级变量 / import 绑定）视为「更外层声明」——它们活在 closure 链根，
  内层函数按深度自然可达，**不重复捕获**。

## 6. 运行期语义

* 函数对象：2 槽（`body[0]` = self、`body[1]` = Self 上下文来源，普通函数均为 `NULL`）；`type` → 6 槽函数描述对象
  `[名, closure, spec_desc, fn_ptr, ret_type, arg_desc]`，`extendType = BIU_FUNC_EXTEND_TYPE`。
* 小写 `self` 关键字读取当前函数对象的 `body[0]`（`biu_callee_self`）；它不是参数表的隐式参数，也不读取 `body[1]` 的 Self 上下文。普通函数和未绑定实例的方法函数该槽为 NULL，求值为 `None`；只有实例方法与 `__init__` 在实例预填充/构造时绑定实例。
* 大写 `Self` 表达式在用户函数体内按同一 Self 上下文槽解析为当前原始 class（`biu_self_type_value`）；声明点的参数 / 返回约束仍保存无名占位符；普通函数和无自身 Self 上下文的嵌套函数回退为无名 `type_var` 占位符。
* `biu_callee_closure` 认识函数对象：读描述对象的 `BIU_FUNC_CLOSURE_FIELD`；
  `NULL` = 定义处无 closure（合法，**不置错**）。
* 调用：`biu_call` 按参数表做位置 / 命名填充、约束校验、默认值补齐，然后
  `fn(ctx, callee, args)`。
* 返回值：函数体内的 `return` 就地断链并 `llvm.return`（[return.md](return.md) §4）；
  没写 `return`、执行到函数体结束 → 返回 `builtin.None`。**返回值对 `-> T` 的类型校验
  不在函数体**，而在调用协议第 9 步（先按特化实参消解约束，再 `biu_obj_is_type` 判定，
  见 [../runtime/call.md](../runtime/call.md) §4）。
* 参数、返回值与类型特化实参的约束比较统一经 `biu_type_is_type` / `biu_obj_is_type`；
  原始类型相同、层结构和实参结构等价的 `type_spec` 视为同一类型（[type_sys.md](../type_sys.md)
  §7.2），不按对象身份拒绝。

### 6.1 类型参数的作用域与运行期取值

* **声明点**：函数自身的类型参数名在定义点以**命名 `type_var` 占位符**
  （`biu_named_type_var`）绑定在临时声明作用域中，值参数约束 / 返回约束保存这些占位符；
  占位符保持 pin，直到函数对象创建并完成名字 / 类成员绑定（被装饰器延迟绑定时移交
  `DeferredBind`）。临时占位符块在绑定函数名**之前**弹出，函数名因此落在外层作用域。
* **函数体**：入口从当前函数对象的 `type_spec` 经
  `biu_func_type_arg(ctx, callee, i)` 读取实际类型实参，绑定为 **const** 局部变量
  （被内层函数引用时落 closure 槽）。函数体内 `T` 是实际类型对象，因此可以 `return T`、
  在返回值约束中写 `T`、在值参数默认表达式中写 `T`；给 `T` 赋值是生成期错误
  （`不能给 const 变量赋值`）。
* **类类型参数**：泛型类的成员约束 / 方法签名保存类声明点的命名占位符。预填充体、实例
  方法与 `__init__` 从当前上下文（实例 / 类）经 `biu_class_type_arg` 读取实际实参；
  类方法与 `@op` 实现用 `biu_callee_self_context` 取得所属类上下文。方法自身的类型参数
  优先于外层类类型参数，同名时遮蔽；值参数名与类型参数名不得重名。
* **嵌套函数**：外层入口已把实际类型值物化为局部（或 closure 槽），内层函数按普通闭包
  捕获，不按自己的函数特化环境重新解释外层名字。嵌套函数的类型参数默认表达式也可以捕获
  外层实际类型值。
* **默认值与调用装配**：值参数默认值 thunk 与函数体一样在入口物化自身 / 外层类的实际
  类型参数；类型参数默认值 thunk 保持既有 `spec_desc` 默认槽求值规则（可捕获定义点外层
  名字；方法可读取外层类类型参数）。参数与返回值约束统一经
  `biu_resolve_param_constraint_envs` 按「函数自身 `type_spec` → 外层类 `type_spec`」
  两层消解（[type_sys.md](../type_sys.md) §8.3）。
* **参数约束中的类型参数**：`biu_func_param` 在函数入口从当前函数 / 类上下文解析约束；
  调用装配在调用点以同一套两层环境解析。因此 `def same{T: Any}(x: T) -> T`、
  `class Box{T: Any}: let value: T` 与泛型方法 / 类方法 / 运算符实现都能在声明体内使用
  `T`。

## 7. 非目标（本版不实现）

> 注：`def` **可以被装饰器装饰**（`@dec` + `def …`）。装饰器的文法、求值/应用顺序与
> 三落点 const 绑定见 [decorator.md](decorator.md)。

* 同一函数声明的类型参数默认表达式引用该声明自身的类型参数（例如
  `def f{T: Any = Int, U: Any = T}`）：类型参数默认值 thunk 在声明点生成，`biu_type_spec`
  的默认槽协议在求值时只传 `(callee, emptyTuple)`，没有部分类型实参可供补齐；默认表达式
  只能引用定义点外层名字（方法还可读外层类类型参数）。类型参数自身的约束也继续在定义点
  外层求值，不能引用该声明的类型参数。调用点的尾部省略、显式特化与既有默认值语义不变。
* 同一函数内不同作用域被捕获的**同名**变量（closure 层按名唯一 → 明确拒绝）。
* 重载 / 同名签名分派、`async` / `await` 与函数体的关系；不给函数增加隐式参数（小写 `self` 只是读取现有函数对象 self 槽的关键字）。
* 函数体常量折叠 / 内联 / 尾调用优化；`def` 名的导出（`publics` 不涉及）。

## 8. 测试与示例

| 位置 | 内容 |
|---|---|
| `test/def_test.cpp`（`[def]`） | 文法形状 / 5 属性 / **参数约束必写（值参数与类型特化参数都是）**（`def f(a)` / `def f(a = 1)` / `def f(a: Int, b = 1)` / `def f{T}(a: T) -> T` / `def f{T, U}(…)` → 解析失败；`def f()` / `def f{T: Any}(a: T) -> T` / `def f{T: Int}(…)` / `def f{}` / `def f(a: Int = 1)` 仍合法）/ `$IR` 形状（两类参数恒有 `$IR/def_param_type`）/ 分组展平 / 语义错误（类型参数重名；类型参数默认值接受）/ MLIR 结构（含类型参数默认 thunk） / JIT（位置实参、默认值、约束失败、缺参、返回 None、嵌套读、两级嵌套）；泛型声明作用域（`Def.JitGenericTypeParamScope` / `Def.GenericTypeParamReadOnly`：值参数 / 返回约束、函数体返回 `T`、只读、默认值、嵌套捕获、局部泛型 `def`）；`[return]` 段：返回语句的 17 条 JIT 行为（见 [return.md](return.md) §7） |
| `test/closure_test.cpp`（`[closure]`） | `irClosurePlanOf` 纯 AST 单测：不捕获 / 捕获局部·参数·嵌套函数名 / 两级嵌套 / 内层自有声明不捕获 / `for` 变量 / 默认值 thunk / 块作用域 / 外层名不重复捕获 / 遮蔽 |
| `test/func_test.cpp`（`[func]`） | §13 五原语：`biu_native_new` / `biu_func_new`（6 槽布局、closure 槽、self 为空、非法入参）/ `biu_arg_at` / `biu_func_param` / `biu_closure_var_def`（const tag、槽占用、越界、约束校验）/ `biu_callee_closure` 对函数对象 |

## 9. 易错点：模块作用域不是「可捕获层」

实现期出现过一次真实缺陷，记录在此以免回归：

**症状**：模块级变量在 `def` 函数体内被引用时，报
`generateIR：模块级变量「g」未在预扫描（irBindModuleScope）中登记`。

**成因**：捕获分析把「正在分析的容器自己声明的变量」一律记为层号 0（可被内层捕获）。
模块承载 block（`$IR/func` subId 0）的 `let` / `const` / `def` 名其实活在**模块 closure**
（closure 链的根），嵌套 `def` 里的引用只是沿链访问，无需捕获。误判后生成器改走 closure
槽通路，与 `irBindModuleScope` 的模块 closure 登记冲突，遂在预扫描校验处报错。

**修复**：`irClosurePlanOf` 增加 `bodyIsOuterScope`（模块承载 block 时为 true）——
该容器在层号 0 声明的名字按「更外层声明」（哨兵层号）记账，嵌套 `def` 内的引用因此
不触发捕获。判据只有一条：**只有活在栈帧里的声明才需要搬进 closure；活在模块 closure
（链根）里的声明不需要**。

**回归覆盖**（`[def]`）：

| 用例 | 覆盖点 |
|---|---|
| `JitInnerReadsOuterLocalCaptured` | 内层读外层局部（捕获生效） |
| `JitInnerWritesOuterLocal` | 内层**写**外层局部 → 外层读到新值（断言 `seen == 42`） |
| `JitClosureSurvivesFrame` | `outer` 返回、栈帧销毁后经模块变量调用内层 → 仍读到 `7` |
| `JitInnerReadsModuleVar` | 内层读模块级变量 → `9`（经模块 closure，不重复捕获） |
| `JitReadsLaterModuleBinding` | 顶层函数早于模块变量定义创建，初始化后多次调用读到 `42` |
| `JitNestedClosureReadsLaterModuleBinding` | 嵌套闭包在模块绑定初始化前创建并保存，初始化后调用读到 `43` |
| `JitUninitializedLaterModuleBindingErrors` | 模块绑定初始化前调用报运行期错误；初始化后清除错误再调用成功 |
| `JitDefaultThunkCapturesOuter` | 默认值 thunk 捕获外层局部 |
| `CapturedConstWriteRejected` | 被捕获的 `const` 在内层赋值 → `generateIR` 阶段报错 |

注意 `CapturedConstWriteRejected` 必须跑 `generateIR`：左值只读性属**代码生成期**检查
（`assign.md` §3.1），只跑前端 `compileText` 不会触发。

