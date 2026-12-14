# Mobius 类型布局参考（layout）

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt` 的布局约定层）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biu_rt/layout.h` / `layout.c`，动态库目标 `biu_rt`。本层为约定层：帧 / closure / var_desc 的创建原语在 layout.h / layout.c；函数对象的 body[] 槽位约定由 call.c / 测试按本节实现；函数描述对象 / 参数描述对象的布局已迁入类型系统（见 [type_sys.md](../type_sys.md) §2/§4）。
> 运行时整体定位见 [runtime.md](runtime.md)；GC 底层对象结构（六类型、三色标记、pin/unpin）见 [gc.md](gc.md)；函数调用协议（基于本布局的特殊类型对象的使用方式）见 [call.md](call.md)；builtin 内置模块（一般对象布局、builtin 中的对象、两个标准接口）见 [builtin.md](../builtin.md)。

---

## 1. 定位与设计约束

**类型布局**（layout）是运行时**位于 GC 六类型之上的约定层**：不新增任何底层类型，而是规定**特殊类型对象**如何用 GC 的 `biu_tuple` / `biu_object` 等既有结构组织内部槽位。本层解决「对象内部怎么看、怎么建、怎么链接」，GC 的可达性语义（tuple 全元素标记、object body 字段标记，见 [gc.md](gc.md) §3.4）原样生效；GC 对 `extendType` 不做区分——全部 `biu_object` 统一遍历 `type` + `body[0..size)`（module 对象即依赖此语义，见 §6 与 [gc.md](gc.md) §3.4）。

本层覆盖的**特殊类型对象**：

| 对象 | 底层结构 | 说明 |
|---|---|---|
| 虚拟栈帧（virtual stack frame） | `biu_tuple` | 函数运行时的临时对象存储，固定大小（编译期规划），见 §2 |
| closure 对象 | `biu_tuple` | 闭包捕获环境，`value` 每个元素均为 var_desc 对象，见 §3 |
| var_desc 对象 | `biu_tuple` | 变量描述（具体定义细节暂时保留），见 §4 |
| 函数对象 | `biu_object` | 可调用对象：`type` 指向函数描述对象，`body[0]` 存 self（成员方法有效），见 §5.1 |

> 函数描述对象与参数描述对象属**类型系统**（`extendType != 0` 的类型对象），布局见 [type_sys.md](../type_sys.md) §2 / §4，不在本层定义。
| module 对象 | `biu_object` | 模块运行时表示：`extendType = BIU_MODULE_EXTEND_TYPE`（非 0）、`type` 指向 `builtin.Module`、`body[0]`=biu_bytes 完整 module 名、`body[1]`=closure 变量环境，见 §6 |

设计约束：

- **固定大小**：虚拟栈帧在编译期预先规划合理大小，运行时不做动态调整（不扩容、不收缩）。
- **零初始化**：帧 / closure / var_desc 均经 `createGCTuple` 创建，`value[]` 槽位创建时清零（全部为 NULL，见 [gc.md](gc.md) §2.2）。
- **「释放」= 断链后不可达**：本层对象没有显式释放 API；帧链断链、closure/var_desc 失去引用后由 GC 按可达性回收（GC 语义下的释放，见 [gc.md](gc.md) §3）。
- **头部常量**：槽位编号以 `layout.h` 的 `BIU_FRAME_*` 宏为准，任何代码不得直接写数字槽位。
- **body 字段经 `object_set_field` 写入**：函数对象等 `biu_object` 布局的 `body[]` 槽位经 `object_set_field(..., FIELD_TAG_COMMON)` 写入，GC 自动标记（见 [gc.md](gc.md) §3.4）。类型系统对象（函数描述对象等）的 `body[]` 槽位同样按此写入（[type_sys.md](../type_sys.md) §2）。

## 2. 虚拟栈帧

### 2.1 槽位表

虚拟栈帧是一个 `biu_tuple`，`value` 长度即帧容量（`size >= BIU_FRAME_VAR_BASE` 才合法）。槽位约定：

| 槽位 | 宏 | 内容 | 何时有效 |
|---|---|---|---|
| `value[0]` | `BIU_FRAME_NEXT` | **下一个栈帧**（更深的帧） | 函数调用期间有效：入口由被调用方挂链，函数结束复位为 NULL |
| `value[1]` | `BIU_FRAME_CLOSURE` | 本函数作用域的 closure（§3） | 编译期判定有 closure 变量时才按需创建（`biu_frame_open_closure`），否则 NULL |
| `value[2]` | `BIU_FRAME_ARGS` | 用于调用功能的 args 临时对象 | 自装配开始由 `biu_call` 挂载（见 [call.md](call.md) §4），不用时保持 NULL |
| `value[3]` 起 | `BIU_FRAME_VAR_BASE` | 求值栈临时槽（§2.5）：**裸值** | 函数运行期按需使用 |
| `value[3 + peak]` 起 | `frameVarBase` | **帧局部变量区**（`let` / `const`）：槽内是 **var_desc**（§4），按槽号直取（`biu_frame_var_value(frame, frameVarBase + i)`） | 槽数 = 本函数 `$IR/var_def` 语句数（编译期常量） |

### 2.2 固定大小

- 帧的容量在编译期预先规划（如变量数量 + 临时对象峰值 + 3 个固定头槽位），运行时**不做动态调整**。
- 最小合法帧为 `size == BIU_FRAME_VAR_BASE`（3 槽，仅含三个头槽位）；`size < BIU_FRAME_VAR_BASE` 为非法，创建返回 NULL。
- **「临时对象峰值」= 该函数体内单条语句的求值栈峰值**（§2.5）：代码生成先对承载 block 的 `$IR/exp` / `$IR/var_def` 语句做峰值预扫描，再以 `BIU_FRAME_VAR_BASE + peak + 帧局部变量数` 建帧（`biu_frame_enter` 收的是**额外槽数** `peak + 帧变量数`，内部再加 `BIU_FRAME_VAR_BASE`）。因此「栈指针」是编译期常量，运行期只做边界校验。
- **两段的分界是 `frameVarBase`（= `peak`）**：`[0, peak)` 是求值暂存（裸值，用完即弹），`[peak, peak + 帧变量数)` 是变量（var_desc，存活到函数返回）。两者共用同一次槽号编码——运行期原语 `biu_frame_push/read/pop/var_value` 收的都是「帧内偏移」（`ops.c` 的 `ops_frame_slot` 内部再加 `BIU_FRAME_VAR_BASE`）。
- **分区**：`[3, 3+peak)` 是求值栈临时槽（每次求值都可复用），`[3+peak, …)` 是帧局部变量区
  （变量各占一个固定槽、跨语句存活）。两者不重叠，所以表达式求值不会踩到局部变量。帧局部
  变量数当前恒为 0（文法还没有变量定义语句，[roadmap.md](../roadmap.md)），故建帧尺寸与引入
  该分区前一致。

### 2.3 链接语义（调用期间）

帧链从**固定底部帧**起单向链接：`F0 → F1 → F2 → …`（`F0.value[0] == F1`、`F1.value[0] == F2`）。规则：

- **入口挂链**：由**被调用方**（BIU_FN，见 [call.md](call.md) §2）执行——被调用方创建自己的帧后，经 `ctx->callerFrame` 找到调用方帧，将 `caller->value[0]` 指向自己的新帧。
- **出口复位**：由被调用方在函数结束前将 `caller->value[0]` 复位为 NULL。
- 链接方向「指向下一个栈帧」= 指向**更深**（更内层）的帧。

### 2.4 GC 可达性

- 帧是 `biu_tuple`，其 `value[0..size)` **全部元素**在 MARK 阶段按子引用遍历（[gc.md](gc.md) §3.4）——只要底部帧是 pinned（固定）根，整条帧链（含帧内挂载的 closure、args 与各 var_desc 变量）每轮收集都被标记存活。
- **底部帧固定责任**：帧链的底部帧必须由持有者（运行时启动/解释器/代码生成产物）以 `pin=true` 创建并保持固定；链上其余帧可不 pin，靠引用关系存活。断链后的帧在后续周期被回收（两周期语义，见 [gc.md](gc.md) §3.5）。

### 2.5 求值栈（帧内临时槽）

帧自 `value[BIU_FRAME_VAR_BASE]`（= 3）起的槽位既是变量存储，也是**表达式求值的操作数栈**：`commonExp` 的求值 lowering（[grammar/exp.md](../grammar/exp.md) §9）把每个中间结果 `biu_frame_push` 进槽、消费后 `biu_frame_pop` 出槽——这正是栈帧的原始含义（函数调用期间的临时对象存储）。

**槽号是编译期常量**：`slot` 是「帧内偏移」（0 = `value[3]`），由表达式树的形状确定（父节点用 `d`，左子树用 `d`、右子树用 `d+1`……），生成代码里就是 `llvm` 的 i64 立即量。帧容量按语句峰值规划（§2.2），运行期只校验 `slot < size - BIU_FRAME_VAR_BASE`（越界 = 生成代码与规划不一致 → 置错）。

**为什么必须落进帧，而不是留在 SSA 值里**：MLIR/LLVM 的 SSA 值不是 GC 根。`createGC*` 产生的中途对象（`builtin.Int` 实例、成员读取结果、运算符结果）若只被寄存器持有，一次显式 `GCCollect` 就能回收它；写进帧槽后它随「pin 的底部帧 → 帧链」（§2.4）可达，与变量存储享受同一条可达性保证。

**元组与类型对象同样占槽**：函数调用（`biu_invoke`）、类型特化（`biu_type_spec`）、函数类型表达式（`biu_func_type_new`）都需要先把实参 / 类型实参求值出来、再装进 `biu_tuple`。装配用的元组本身也占**一个**临时槽，且 `biu_tuple_new` 之后**立即** `biu_frame_push`——之后再创建名字 `biu_bytes` 或求值嵌套调用，元组已可由帧追踪。峰值公式因此按「求出来的值留在栈上直到装进元组」累加（`FuncCall` / `TypeSpec` = `peak(callee) + Σpeak(实参) + 1 (+1 具名)`，`FuncType` = `Σpeak(参数) + 1 + peak(返回)`，见 [grammar/exp.md](../grammar/exp.md) §9.3）。

**接口**（`ops.h` §8 / §9）：`biu_frame_push` / `biu_frame_read`（非破坏）/ `biu_frame_pop`（读取并清槽，槽可复用、引用交 GC）；元组装配用 §9 的 `biu_tuple_new` / `biu_tuple_set`。`ctx->callerFrame` 的切换与还原由 `biu_frame_enter` / `biu_frame_leave` 一并完成（§2.1 的「入口建帧 / 出口断链」由代码生成真正执行，不再只是协议约定）；生成的 `func.func` 形态为：

```
%prev  = call @biu_frame_current(ctx)          ; 存下调用方帧
%frame = call @biu_frame_enter(ctx, <peak>)    ; 建帧 + 挂链 + 切 ctx->callerFrame
...    (语句降级：push / read / pop)
call @biu_frame_leave(ctx, %prev)              ; 断链 + 还原 ctx->callerFrame
func.return %callee
```

**测试基准**：`test/exp_lowering_test.cpp`（`ExpLowering.FrameLifecycle` / `.SlotStack` / `.SlotStackGCSurvival` / `.PrimitiveTuple`，以及 `[ExpLowering]` 的 MLIR 结构与 JIT 用例——后者验证执行后 `ctx->callerFrame` 复原、`value[BIU_FRAME_NEXT]` 断链）。

## 3. closure 对象

closure 对象是一个 `biu_tuple`，是**作用域链的一节**（词法作用域的运行期形态，
[grammar/exp.md](../grammar/exp.md) §9.8）：

| 槽 | 常量 | 内容 |
|---|---|---|
| `value[0]` | `BIU_CLOSURE_PARENT_FIELD` | **上层（父）closure**；NULL = 链根（模块作用域 / builtin 全局作用域） |
| `value[1 + i]` | `BIU_CLOSURE_VAR_BASE + i` | 第 i 个变量的 var_desc（§4），下标即编译期分配的 closure 槽 |

- **查找顺序**：当前帧变量区 → 当前 closure → 沿 `value[0]` 逐层上行 → builtin 导出变量 →
  编译错误。运行期不做名字比较——名字只在编译期用于解析（§4 的 var_desc 名槽是调试/按名
  API 用的）。
- **谁指向谁**：任意函数内，`callee` 的 `__closure` 成员就是上层作用域的 closure
  （模块对象为 `body[BIU_MODULE_VARS_FIELD]`）。函数自身的 closure 在**编译期判定有变量
  需要分配到 closure 时**才于入口按需创建（`ops.h` §8 `biu_frame_open_closure`），其
  `value[0]` 指向 `callee.__closure`，并写入 `frame[BIU_FRAME_CLOSURE]`。
- 创建原语：`biu_closure_create(state, pin, slots)`（父槽 NULL）/
  `biu_closure_create_with_parent(state, pin, slots, parent)`；`slots` = **变量槽个数**，
  实际尺寸 `slots + BIU_CLOSURE_VAR_BASE`，其余槽清零。
- 闭包通常挂载于虚拟栈帧的 `value[1]`（`BIU_FRAME_CLOSURE`），随帧被 GC 追踪；模块作用域
  的 closure 挂载于 `module.body[1]`。
- **模块变量环境**：module 对象 `body[1]`（`BIU_MODULE_VARS_FIELD`）的 closure 即模块的
  变量环境（链根，父槽 NULL），元素同样为 var_desc（§4）——builtin module 的 init 入口已
  按此填充 26 个模块变量（`None` … `Exception` 于 `BIU_CLOSURE_VAR_BASE + 0..25`，见
  [builtin.md](../builtin.md) §3 变量表）。
- **谁住在这里**：模块 closure 同时承载 **import 绑定**（`biu_scope_define`）与
  **模块级 `let` / `const`**（`biu_scope_var_def`）——两者都是「模块根 scope 的名字」，共用
  同一条追加序（[grammar/var.md](../grammar/var.md) §2）。嵌套 block 内的变量**不在这里**，
  它们落函数栈帧的变量区（§2.4）。
- **变量追加**：两条原语都整体替换 `body[1]` 为新元组（旧元组作废），
  旧元素原样搬运（含 `value[0]` 的父槽），新变量恒追加在 `BIU_CLOSURE_VAR_BASE + 已有变量数`
  ——所以「编译期槽号 == 运行期追加顺序」由同一次追加语义保证。也正因为该替换，
  **不要把 `callee.__closure` 缓存进寄存器后跨 import 复用**：变量访问每次重新取
  （`biu_callee_closure` 是 O(1)）。
- **已知约束（当前不可达）**：`biu_frame_open_closure` 的 `parent` 在函数入口取一次。
  若某天出现「同一个 module init 函数既有自己的 closure 变量、又在 import 之后再读
  模块作用域变量」的组合，入口取到的父会是 import 之前的旧元组（`biu_scope_define`
  会整体替换 `body[1]`）。`let` / `const` 定义的变量落的是**帧**（不是函数级 closure），
  故今天这条路径仍不可达（`needsClosure()` 恒 false）；实现「嵌套函数 / 变量捕获」时需要
  把父改为**在使用点重新取**（[roadmap.md](../roadmap.md) §1「变量定义与初始化语句」留空项）。

## 4. var_desc 对象

- var_desc 对象是一个 `biu_tuple` 类型对象。
- **具体定义细节暂时保留**（变量名、类型、值、读写语义等留待类型系统/变量语义相关文档补全后另行实现；见 [roadmap.md](../roadmap.md) §4）。
- **部分定义（模块变量环境专用）**：作 closure 元素（模块变量 / 函数级 closure 变量）时，var_desc 采用最小约定——size 2，`value[0]` = `biu_bytes` 变量名、`value[1]` = 变量值（可为 NULL = `builtin.None`）。builtin module 的 init 入口已按此填充 26 个模块变量（[builtin.md](../builtin.md) §3 变量表）。
- **值槽可带 field tag**：`value[1]` 允许带 `FIELD_TAG_CONST`（import 绑定即 const，见 [grammar/import.md](../grammar/import.md) §4）——`biu_get` 读时经 `biu_slot_ptr` 归一化，`biu_set` 遇 CONST 拒绝覆盖；GC 对 tuple 槽位本就按 tag 掩码（[gc.md](gc.md) §3.4）。新增模块变量只能经 `biu_scope_define`（`ops.h` §7），`biu_set` 仅可覆盖既有变量。
- 本阶段仅提供创建原语（`biu_var_create`，槽位清零），并约定其作为 closure 的元素类型。
  帧变量区（`value[3]` 起）**直接存值**，不套 var_desc：局部变量按槽号直取
  （`ops.h` §8 `biu_frame_read`），不需要名字。
- **按位置直取**：`biu_closure_var_at(ctx, closure, i)` = `closure[1+i]` 的 `value[1]`
  （`biu_slot_ptr` 归一化 tag）；越界 / 非 var_desc → NULL + error。`biu_closure_parent`
  返回父槽（NULL 合法）。

## 5. 函数对象布局

### 5.1 函数对象

函数对象是一个 `biu_object`（**不属于类型系统**——它是可调用对象而非类型对象；其 `type` 指向的函数描述对象属类型系统）：

| 字段 | 内容 |
|---|---|
| `type` | 指向**函数描述对象**（[type_sys.md](../type_sys.md) §2） |
| `body[0]`（`BIU_FUNC_OBJ_SELF_FIELD`） | 存储 `self`：**实例方法** = 实例；类方法 / 普通函数 = NULL |
| `body[1]`（`BIU_FUNC_OBJ_SELF_TYPE_FIELD`） | **Self 上下文来源**：类方法 = 所属 class；实例方法 / 普通函数 = NULL（实例方法从 `body[0]` 的实例推导），见下 |

**Self 上下文与 self 分离**：`body[0]` 只表示实例 self；`body[1]` 专门承载 `Self`
的解析来源。`biu_func_obj_self_source(fn)` 的选择顺序是 **`body[1]` 非 NULL 优先，
否则回退 `body[0]`**；`biu_call` 与 `biu_func_param` 都用它求“当前类型”。

**实例方法的 self 在成员预填充期写入**：生成代码把 `def` 成员写进实例槽的同时调用
`biu_func_obj_bind_self`（[grammar/class.md](../grammar/class.md) §7），因此实例上取到的每个
实例方法都带正确 self（不限于 `__init__`）；`body[1]` 保持 NULL。类方法不经过预填充，
self 保持 NULL，但写类成员时调用 `biu_func_obj_bind_self_type` 把 `body[1]` 绑为所属
class，因此 `Self` 仍可解析。`let f = someFunc` 这类函数**值**成员两槽均保持 NULL。
`biu_call` / `biu_func_param` 只**读**这两个槽，从不写。

- 函数对象 body 容量为 `BIU_FUNC_OBJ_SIZE`（2：self / Self 上下文）；槽位常量定义于 `layout.h`（§7）。
- `body[]` 槽位经 `object_set_field(..., FIELD_TAG_COMMON)` 写入（§1 设计约束），GC 自动标记。
- 函数对象供调用协议装配使用：`biu_call` 经其 `type` 读取函数描述对象、完成参数装配（见 [call.md](call.md) §4）。
- **`self` / Self 上下文在初始化时填充，调用过程不修改它们**：函数对象因此**从不被复制**（[grammar/def.md](../grammar/def.md) §6）。
- **定义处 closure 存在描述对象上，不在函数对象上**：`biu_func_new` 在**定义点**把
  「外层拥有自己的 closure → `biu_frame_closure(frame)`；否则 → `biu_callee_closure(callee)`」
  写进函数描述对象的 `body[1]`（`BIU_FUNC_CLOSURE_FIELD`）。`biu_callee_closure` 对函数对象
  读的就是这一槽——注意它**跳过没有 closure 的函数层**，与编译期层栈逐层对齐
  （[grammar/def.md](../grammar/def.md) §5）。

### 5.2 函数描述对象 / 参数描述对象（已迁入类型系统）

函数描述对象与参数描述对象的布局定义已自本层**迁入类型系统**，本层不再定义：

- **函数描述对象**（`biu_object`，`extendType != 0`，`type` → `builtin.Func`）：body[0..5] = 完整类型名 / 定义时 closure / 类型特化参数描述 / 函数指针（biu_native）/ 返回值类型 / 参数描述对象，见 [type_sys.md](../type_sys.md) §2；槽位常量 `BIU_FUNC_*` 定义于 `src/biu_rt/type_sys.h`；
- **参数描述对象**（`biu_tuple`，`value` 长度 3 的倍数：参数名 / 类型约束 / 默认值工厂）：见 [type_sys.md](../type_sys.md) §4；常量 `BIU_PARAM_*` 定义于 `type_sys.h`。

函数对象 `type` 指向函数描述对象（§5.1）；函数描述对象的 `type` 指向 `builtin.Func`（[type_sys.md](../type_sys.md) §6）。

## 6. module 对象与编译产物

### 6.1 运行时 module 对象布局

module 对象是一个 `biu_object`（§1 表格），布局如下：

| 字段 | 内容 |
|---|---|
| `extendType` | `BIU_MODULE_EXTEND_TYPE`（**非 0**；GC 标记与 `extendType == 0` 的对象**完全一致**——GC 对全部对象统一遍历 `type` + `body[0..size)`，与 extendType 无关，见 [gc.md](gc.md) §3.4） |
| `type` | 指向 `builtin.Module` 类型对象 |
| `body[0]`（`BIU_MODULE_NAME_FIELD`） | `biu_bytes` 类型对象，存储**含包名在内的完整 module 名**（如 `foo.bar`） |
| `body[1]`（`BIU_MODULE_VARS_FIELD`） | closure 对象（§3），存储模块的**实际变量** |

- `body[]` 槽位经 `object_set_field(..., FIELD_TAG_COMMON)` 写入，GC 自动标记（见 [gc.md](gc.md) §3.4）。
- module 对象可被 `runtime_ctx.moduleCache`（模块实例缓存）引用：缓存键 = `body[0]` 的完整 module 名（逐段 trie），`value[0]` = module 实例本身（导入后），见 [call.md](call.md) §3.1。
- **构造期不完全**：一般 module 的 init 入口构造 module 对象时 `body[1]` 尚未填充（init 契约见 §6.2，callee 传入不完全对象、返回构造好的对象）；**builtin module 例外**——其 init 入口（`biu_module$init$builtin`，见 [builtin.md](../builtin.md) §5）在构造期同时填充 `body[1]`（26 个模块变量 var_desc）与 `type`（= `builtin.Module`，随 builtin.Module 实体构造完成，「构造 builtin module 时 type 可能尚未填充」的旧约定已解除；`extendType != 0` 仍始终是区分 module 对象与普通对象的可靠标记）。

### 6.2 编译产物入口函数

编译后的 module 产生**两个**标准 `BIU_FN`（见 [call.md](call.md) §2）入口函数。符号名 = `biu_module$init$`/`biu_module$macro$` + **规范模块全名**（[module.md](../module.md) §5.4：`package.name + "." + parts…`，与模块对象 `body[0]`、`moduleCache` 路径同一字符串）；模块名**逐段**转换、段间 `.` 保留：段内字符全属 `[A-Za-z0-9_$]` 才原样（如 `foo.bar` → `biu_module$init$foo.bar`，`.` 为 MLIR/LLVM 裸标识符合法字符、不再转下划线），否则**该段整体** base64（RFC 4648 无填充、`+`→`_`、`/`→`$`、`b64$` 前缀，如 `测试` 段 → `b64$5rWL6K_V`、package 名 `my-lib` → `b64$bXktbGli`——`-` 不在裸标识符安全集内；转换由代码生成阶段完成，见 §6.3 与 `mlir_gen.hpp` 的 `irMangleModuleName`）。

**初始化入口**（宏 `BIU_MODULE_INIT_FN(name)` + `asm(BIU_MODULE_INIT_SYMBOL(name))` → 导出符号 `biu_module$init$foo.bar`）：

| 参数 | 约定 |
|---|---|
| `callee` | **不完全的 module 对象**：`body[1]` 未填充（构造 `builtin` module 时 `type` 可能也未填充） |
| `args` | 保持为一个**空的 `biu_tuple`** 对象 |
| 返回值 | **构造好的 module 对象**（即 callee 本身） |

**宏入口**（宏 `BIU_MODULE_MACRO_FN(name)` + `asm(BIU_MODULE_MACRO_SYMBOL(name))` → 导出符号 `biu_module$macro$foo.bar`）：

| 参数 | 约定 |
|---|---|
| `callee` | **已经初始化好的 module 对象** |
| `args` | 一个 `biu_tuple`，**包含一个 `biu_native`**；该 `biu_native` 实际指向一个**编译器上下文** |
| 返回值 | 由宏实现决定（本规格不限定） |

- **编译器上下文的结构不在运行时环境中定义**：宏入口是编译期宏机制与运行时之间的桥，`biu_native` 只承载编译器传入的不透明指针；其内容与运行时无关。`args` 中的 `biu_native` 是宏入口访问编译器上下文的**唯一通道**。
- **builtin 模块的两个入口已由 runtime 提供**（`src/biu_rt/builtin.c`），作为标准模块接口的参考实现：init 构造 module 对象、宏入口无操作（见 [builtin.md](../builtin.md) §5）。

### 6.3 宏（layout.h）

```c
#define BIU_MODULE_NAME_FIELD  0   // body[0]: biu_bytes 完整 module 名
#define BIU_MODULE_VARS_FIELD  1   // body[1]: closure 变量环境
#define BIU_MODULE_EXTEND_TYPE 1   // 非 0 extendType（GC 不读取该值，见 6.1）

#define BIU_MODULE_INIT_SYMBOL(name)  "biu_module$init$" #name
#define BIU_MODULE_INIT_FN(name)      biu_module_init_fn_##name
#define BIU_MODULE_MACRO_SYMBOL(name) "biu_module$macro$" #name
#define BIU_MODULE_MACRO_FN(name)     biu_module_macro_fn_##name
```

- 宏定义于 `layout.h`（布局层约定集中存放于布局头文件；`biu_runtime_create_module` 为运行时工厂 API，声明于 `runtime.h`，见 [runtime.md](runtime.md) §2）。
- `BIU_MODULE_INIT_FN` / `BIU_MODULE_MACRO_FN` 的 `name` 参数须为 **C 标识符形态段名**（`##` 拼接需要，如 `builtin` / `foo_bar`；C 预处理不做字符串处理）——展开的 asm 符号为 `biu_module$init$foo_bar`；**codegen 侧符号名约定见 §6.2**（模块名逐段 mangle：ASCII 段原样保留点号 `foo.bar` → `biu_module$init$foo.bar`、非 ASCII 段整体 base64），C 侧手写模块如需与点号/非 ASCII 符号一致，须**自行书写 asm 字符串标签**（如下例），宏仅适用于单段标识符形态名（如 builtin）。
- `BIU_MODULE_*_FN(name)` 展开为**普通 C 标识符**（`biu_module_init_fn_##name` / `biu_module_macro_fn_##name`），导出符号名由 **asm 标签**（GNU 扩展）`asm(BIU_MODULE_*_SYMBOL(name))` 强制命名为 `biu_module$init$name` / `biu_module$macro$name`——与 `runtime.h` 的 `biu_runtime$create_module` 同机制（见 [gc.md](gc.md) §6.4）；`$` 仅出现在汇编符号串中，不依赖 GNU 标识符扩展。asm 标签须置于**前置声明**的完整声明符/参数表之后；**定义不可携带**（GCC 禁止 asm 规格出现在函数定义上），符号绑定经前置声明完成（GCC 实测，C 与 C++ 一致）。C++ 翻译单元须以 `extern "C"` 声明/定义（无 C++ 名称修饰）：

```c
// 使用示例（C 侧实现模块 foo.bar）：C 标识符用下划线形态（foo_bar），
// asm 标签手写点号符号以与 codegen 约定（§6.2）一致；定义不可携带
biu_ptr BIU_MODULE_INIT_FN(foo_bar)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm("biu_module$init$foo.bar");   // 前置声明：导出符号 biu_module$init$foo.bar
biu_ptr BIU_MODULE_INIT_FN(foo_bar)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
{
    return callee;                          // 定义：经前置声明绑定 asm 符号
}
```

## 7. 辅助函数（layout.h）

```c
#define BIU_FRAME_NEXT     0   // value[0]: 下一个栈帧（调用期间有效，由被调用方挂链/复位）
#define BIU_FRAME_CLOSURE  1   // value[1]: closure 对象（函数作用域，按需创建）
#define BIU_FRAME_ARGS     2   // value[2]: 调用 args 临时对象（不用时保持 NULL）
#define BIU_FRAME_VAR_BASE 3   // value[3] 起：求值栈暂存槽（裸值）+ 帧局部变量区（var_desc）
#define BIU_FUNC_OBJ_SELF_FIELD 0      // 函数对象 body[0]: self（实例方法 = 实例，否则 NULL，见 §5.1）
#define BIU_FUNC_OBJ_SELF_TYPE_FIELD 1 // body[1]: Self 上下文来源（类方法 = 所属 class，否则 NULL）
#define BIU_FUNC_OBJ_SIZE 2            // 函数对象 body 容量

biu_tuple *biu_frame_create(GCState *state, bool pin, size_t size); // 创建虚拟栈帧（size >= BIU_FRAME_VAR_BASE，否则 NULL）
void biu_frame_link(biu_tuple *caller, biu_tuple *callee);          // 挂链：caller->value[0] = callee（调用期间由被调用方执行）
void biu_frame_unlink(biu_tuple *caller);                           // 断链：caller->value[0] = NULL（函数结束后由被调用方执行）
#define BIU_CLOSURE_PARENT_FIELD 0  // value[0]: 上层（父）closure（NULL = 链根）
#define BIU_CLOSURE_VAR_BASE     1  // value[1..]: var_desc（下标 = 编译期 closure 槽）
biu_tuple *biu_closure_create(GCState *state, bool pin, size_t slots); // slots = 变量槽数 → 尺寸 slots + 1
biu_tuple *biu_closure_create_with_parent(GCState *state, bool pin, size_t slots, biu_ptr parent);
#define BIU_VAR_NAME_FIELD  0  // value[0]: biu_bytes 变量名（非 NULL；仅诊断 / 内省）
#define BIU_VAR_TYPE_FIELD  1  // value[1]: 类型约束（NULL = builtin.None，不是 Any，见 §4）
#define BIU_VAR_VALUE_FIELD 2  // value[2]: 值（NULL = builtin.None；可带 FIELD_TAG_CONST）
#define BIU_VAR_SIZE        3
biu_tuple *biu_var_create(GCState *state, bool pin);                  // 恒 3 槽（名 / 类型约束 / 值）
bool  biu_var_def(runtime_ctx *ctx, biu_ptr frame, size_t slot,
                  biu_ptr name, biu_ptr type, biu_ptr value, bool isConst); // §4 / ops.h §7.2
biu_ptr biu_frame_var_value(runtime_ctx *ctx, biu_ptr frame, size_t slot);  // 帧变量槽 → 值
```

- 全部经 `createGCTuple` 分配（不触碰 mm 层）；`pin` 参数语义与 GC 构造协议一致（[gc.md](gc.md) §4.3）。
- `biu_frame_link` / `biu_frame_unlink` 只写 `caller->value[BIU_FRAME_NEXT]` 一个槽位，其余槽位不受影响。

## 8. 交叉引用与测试基准

- **函数调用协议**：[call.md](call.md)——帧的创建/挂链/复位由被调用方 BIU_FN 实现；`value[2]`（args）自装配开始由 `biu_call` 挂载；临时 callee/self 由调用方挂载于调用方帧的空闲 var 槽。
- **函数对象布局的使用**：`biu_call` 的参数装配（[call.md](call.md) §4）经函数对象 `type` 读取函数描述对象 / 参数描述对象（布局见 [type_sys.md](../type_sys.md) §2 / §4，函数对象见本节 §5.1）；`test/call_test.cpp` 的布局导航用例以本节与 type_sys.md §2/§4 为 oracle。
- **module 对象与编译产物入口**：§6——module 的 init / 宏入口函数均为标准 `BIU_FN`（符号 `biu_module$init$*` / `biu_module$macro$*`，宏定义于 `layout.h`）；builtin 模块的两个入口已由 runtime 实现（[builtin.md](../builtin.md) §5）。
- **builtin 内置模块**：[builtin.md](../builtin.md)（一般对象布局 §2、builtin 中的对象 §3、两个标准接口 §5）。
- **GC 可达性**：[gc.md](gc.md) §3.4（tuple 全元素标记；`GC_TYPE_OBJECT` 统一遍历 `type` + `body[0..size)`，与 extendType 无关）与 §3.5（两周期回收）是本层 GC 语义的依据。
- **测试基准**：`test/layout_test.cpp`（Catch2，6 用例，oracle 本节）覆盖帧创建/槽位清零/非法尺寸、帧链接与断链、closure/var_desc 创建、帧链从 pin 底部帧两周期存活与断链后回收（`heap->used` 记账断言）、module 布局宏与入口符号宏（字段索引 / extendType 常量 / `biu_module$init$*`、`biu_module$macro$*` 符号编译链接）；`test/builtin_test.cpp`（10 用例，oracle [builtin.md](../builtin.md)）覆盖 builtin module 的 init 构造（含 26 个模块变量 closure 与 `type` = builtin.Module）、closure 变量、元类型对象细节、Operator 枚举符号表（23 符号含 `Hash` / `Convert`、成员不进 closure）、类型系统集成与宏入口。
