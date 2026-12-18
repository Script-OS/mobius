# Mobius 运行时调试检查接口（debug）

> 状态：阶段 2 已实现；阶段 3 的通用值树子值 ABI 已扩展（见 §6.2）。以源码为准。
> 实现位置：`src/biu_rt/debug.h` / `src/biu_rt/debug.c`；启动登记在 `src/biu_rt/startup.c`，帧出口弹栈在 `src/biu_rt/ops.c` 的 `biu_frame_leave`。
> 调试构建与 LLDB 插件的端到端说明见 [debugging.md](../debugging.md)；帧/closure/var_desc 布局见 [layout.md](layout.md)；类型对象布局见 [type_sys.md](../type_sys.md)。

---

## 1. 定位

调试检查接口把**运行期变量状态**暴露给 LLDB Python 插件。变量不是 DWARF local variable：它们以 `var_desc` 存在运行期帧（`biu_tuple`）和 closure 中（[layout.md](layout.md) §2-§4），编译期生成的 `biu build -g` 元数据只负责把「函数/源码作用域」映射到这些帧/closure 槽位。

本接口是只读检查路径：

- 读取当前/父帧、帧自身 closure、定义点 closure、closure 父链、变量槽与 `var_desc`；
- 读取用户 class 实例的数据成员、读取变量/成员原始值指针；
- 通过通用值子值 API 按需读取容器、字符串、迭代器、函数/closure、class 对象和类型特化对象；
- 格式化 `var_desc`/成员/子值的名字、类型与值；
- 不修改语言层状态、不设置 `ctx->exception`、不分配 GC 对象。

调试登记（当前上下文、debug 槽中的 callee、调试帧栈）是配套的运行期状态管理，只在调试构建的生成代码调用；默认构建不调用。

## 2. 当前 runtime_ctx 登记

`runtime_ctx` 是运行期传给每个生成函数的上下文。`src/biu_rt/startup.c` 在调用入口 module init 前登记：

- `biu_debug_set_current_ctx(&ctx)`：设置当前调试上下文（NULL 表示无活动上下文）；
- 入口调用返回后立即 `biu_debug_set_current_ctx(NULL)` 清除，避免留下悬垂栈指针。

`biu_debug_current_frame()` 返回当前上下文的 `ctx->callerFrame`；没有活动上下文时返回 NULL。该登记是进程级单上下文模型，与当前单线程运行期一致。

## 3. 调试帧栈与父帧

运行期虚拟帧链的方向是**调用方 → 更内层被调用方**：`biu_frame_enter` 将 `caller->value[0]` 指向新帧（[layout.md](layout.md) §2.3），因此当前帧自身不保存父帧指针。为了让插件能从当前帧（或被选中的外层帧）向外回溯，`debug.c` 维护一个调试帧栈：

- `biu_debug_frame_enter(ctx, frame, callee, debugSlot)` 在帧入口登记 `(ctx, frame)` 并把 callee 写入 debug 槽；
- `biu_debug_frame_leave(ctx)` 由 `biu_frame_leave` 在切换 `ctx->callerFrame` 前调用，弹出匹配的栈顶帧；
- 只有带帧生成函数会在调试构建中登记，底部启动帧不会进入该栈。

栈只保存帧指针，不承担 GC 根职责：活动帧仍经底部固定帧的 `value[0]` 链可达（[layout.md](layout.md) §2.4）。非调试构建没有任何登记，`biu_frame_leave` 中的弹出调用是空操作。

## 4. 定义点 closure 调试槽

函数不是总有「自己的 closure」：`frame[BIU_FRAME_CLOSURE]` 只在编译期判定本函数有被捕获变量时才创建，否则为空。没有自身 closure 的函数，其定义点 closure 只来自调用时的 `callee`，因此调试构建为每个带帧函数在帧变量区末尾追加一个隐藏的 **debug 槽**，保存 callee，由运行时据此解析当前定义点 closure：

```text
biu_frame_enter(ctx, baseExtraSlots + 1, ...)
biu_debug_frame_enter(ctx, frame, callee, debugClosureSlot)
  └─ frame[BIU_FRAME_VAR_BASE + debugClosureSlot] = callee（函数/类/模块等 GC 对象）
     biu_debug_frame_definition_closure(frame, debugClosureSlot)
       └─ 取 biu_callee_closure(ctx, callee) → 当前定义点 closure
```

**为什么保存 callee 而不是 closure 快照**：module init 帧的 callee 是 module 对象；编译器生成的 module init 入口会先为模块作用域预分配完整 closure（`biu_scope_reserve`），后续 `let` / `const` / `import` 优先填空槽，因此正常编译路径中的模块环境是稳定的。但无预分配或槽满的直接运行期追加路径仍可能重建并替换 `module.body[1]`，入口时缓存 closure 会看不到之后定义的模块变量（`target.biu` 这类程序就是典型场景）。函数 / 类 / 函数描述对象的 closure 在定义点后稳定，因此每帧保存 callee 并对所有帧统一实时解析即可；对 module init 得到的是当前模块 closure，对普通函数得到的是稳定的定义点 closure。

该槽位于 frame tuple 内，参与 GC 标记；但调试读取时仍按 metadata 的 `debugClosureSlot` 访问，不能把它和 `frame[BIU_FRAME_CLOSURE]` 混为同一层。插件构造 closure 链的规则：

- 当前帧自身 closure 非空 → 先读它，再沿父链；
- 自身 closure 为空 → 从定义点 closure 正式开始；
- 当前函数 closure 链继续到它的父（上一层函数/模块 closure）。

默认构建不追加该槽，也不生成登记调用。

## 5. 只读 C ABI

接口声明于 `src/biu_rt/debug.h`：

| 函数 | 语义 |
|---|---|
| `biu_debug_set_current_ctx(ctx)` | 登记/清除当前 runtime_ctx（运行期/测试用，非插件读取） |
| `biu_debug_frame_enter(ctx, frame, callee, debugSlot)` | 调试帧入口登记：压调试帧栈并把 callee 写入 debug 槽；不改变 exception、不分配 GC 对象 |
| `biu_debug_frame_leave(ctx)` | 帧出口弹出调试帧栈（由 `biu_frame_leave` 调用） |
| `biu_debug_current_frame()` | 当前 `ctx->callerFrame` |
| `biu_debug_parent_frame(frame)` | 调试帧栈中该帧的父（外层）帧；首帧/未登记返回 NULL |
| `biu_debug_frame_closure(frame)` | 帧自身 closure（`frame[BIU_FRAME_CLOSURE]`） |
| `biu_debug_frame_definition_closure(frame, debugSlot)` | 从 debug 槽 callee 实时解析定义点 closure（module 帧读取当前模块 closure） |
| `biu_debug_closure_parent(closure)` | closure 父链；链根返回 NULL |
| `biu_debug_closure_var_count(closure)` | closure 变量槽数（不含父槽） |
| `biu_debug_closure_var_desc(closure, index)` | closure 第 `index` 个槽的 var_desc（未填充/非法 → NULL） |
| `biu_debug_frame_var_desc(frame, slot)` | 帧变量区槽 `slot` 的 var_desc |
| `biu_debug_var_name(var_desc)` | 变量名文本 |
| `biu_debug_var_type(var_desc)` | 类型约束的显示文本 |
| `biu_debug_var_value(var_desc)` | 值显示文本 |
| `biu_debug_var_value_ptr(var_desc)` | `var_desc` 第 3 槽归一化后的值指针；None/非法 → NULL |
| `biu_debug_member_supported(value)` | 值是否为可查看数据成员的用户 class 实例（1/0） |
| `biu_debug_member_count(value)` | 数据成员数量；非支持值返回 0 |
| `biu_debug_member_name(value, index)` | 第 `index` 个数据成员名文本 |
| `biu_debug_member_type(value, index)` | 第 `index` 个数据成员类型约束文本 |
| `biu_debug_member_value(value, index)` | 第 `index` 个数据成员值文本 |
| `biu_debug_member_value_ptr(value, index)` | 第 `index` 个数据成员归一化后的原始值指针；None/非法/越界/不支持 → NULL |
| `biu_debug_value_has_children(value)` | 通用值树是否存在子值（1/0）；低成本提示，语义见 §6.2 |
| `biu_debug_value_child_count(value)` | 通用值树的子值数量；不支持/畸形 → 0 |
| `biu_debug_value_child_name(value, index)` | 第 `index` 个子值名文本 |
| `biu_debug_value_child_type(value, index)` | 第 `index` 个子值类型文本 |
| `biu_debug_value_child_value(value, index)` | 第 `index` 个子值值文本 |
| `biu_debug_value_child_value_ptr(value, index)` | 子值归一化后的真实指针；合成展示叶子 → NULL |

**槽偏移约定**：帧相关 `slot` / `debugSlot` 参数都是「帧变量区偏移」（不含 `BIU_FRAME_VAR_BASE`）；函数内部再加固定头槽位。closure `index` 是变量区下标（不含父槽）。非法 frame/slot/closure 的读取返回 NULL，不置错；`biu_debug_frame_var_desc` 遇到未初始化槽返回 NULL。

读取函数不依赖调用栈上的生成函数局部变量，可以直接从 LLDB 表达式按导出符号调用。`biu_debug_var_value`、`biu_debug_member_value` 与通用 `child_value` 在识别 `builtin.Int` / `builtin.Str` 时需要当前上下文；没有上下文时回退到地址摘要，不崩溃。通用 API 对 `builtin.List` 的长度/元素校验也需要当前上下文；没有上下文时安全返回无子值。

## 6. 格式化约定

`var_desc` 的字段布局见 [layout.md](layout.md) §4；读取时统一经 `biu_slot_ptr` 归一化 GC/字段标签（含 `BIU_PTR_UNFILLED` 哨兵）：

- **名字**：`BIU_VAR_NAME_FIELD` 的 `biu_bytes` 内容（UTF-8）。
- **类型**：`BIU_VAR_TYPE_FIELD` 为 NULL 显示 `None`；可解析的类型对象显示名字（class / func_desc / enum / symbol / interface / type_var）；type_spec 显示 raw 名与实际泛型实参（`raw<layer0 args><layer1 args>...`，嵌套实参递归显示）；type_exp 显示 `TypeExp`；其余安全显示 `?`。类型显示有深度上限与已访问对象保护，畸形/过深/循环类型安全回退为 `...` 或 `TypeSpec`。
- **值**：NULL 显示 `None`；`builtin.Int` 用 GMP 转任意精度十进制；`builtin.Str` 显示双引号包裹、对引号/反斜杠/换行/回车/制表/控制字节转义的 UTF-8 文本；其他值显示 `<类型名 @ 0x地址>`（类型名不可得时退化为 `object` 等 GC 类型名）。

返回字符串由三个进程级静态缓冲（name/type/value 各一）持有，调用方必须在读取同类文本前立即消费，不能把指针跨下一次格式化调用保存。文本缓冲使用普通 C 堆临时区，不属于 GC 堆。

**无副作用约束**：格式化路径可能调用运行期类型查询函数；这些函数在畸形输入上会置 `ctx->exception`，因此调试接口会在调用前保存、返回前恢复 exception。读取路径不调用任何 `createGC*`，也不写帧/closure/var_desc。

### 6.1 实例数据成员

`biu_debug_member_*` 读取**用户 class 实例**的数据成员：

- 值必须是普通实例（`GC_TYPE_OBJECT`、`extendType == 0`），其 `type` 经 `biu_class_of` 可解析为 class；`class.body[3]` 是合并后的实例成员索引表。class 名以 `builtin.` 开头的内建 class 实例不开放（它们的内部槽不是语言层字段）。
- 字段判定：类型约束非 NULL 的项都是数据成员；约束为 NULL 时，值为 NULL 且名字不是 `"__init__"` 的项是 `None` 类型字段。实例方法（`def`，约束 NULL 且槽值为函数对象）和隐式空 `__init__` 不计入。
- 枚举顺序遵循合并后的成员索引表；mixin/继承字段按该表合并，同名约束由后出现者覆盖。
- 成员名/类型/值的文本格式化复用 `biu_debug_var_*` 的规则（类型为 NULL 显示 `None`，值为 NULL 显示 `None`，其余值使用类型/地址 fallback）。
- 非法/越界 index 返回空名、`?` 类型或 `<invalid member>`；不改变 `ctx->exception`、不分配 GC。`biu_debug_member_supported` 区分“用户 class 实例但无数据成员”（`count == 0`）与其他不支持值。
- `biu_debug_member_value_ptr(value, index)` 复用同类成员过滤/解析并返回字段经 `biu_slot_ptr` 归一化后的原始值指针；字段值为 None、非法/越界 index 或非用户 class 实例返回 NULL。该接口用于在插件中递归展开嵌套 class 字段，不分配 GC、不改变 `ctx->exception`。

### 6.2 通用值子值

`biu_debug_value_*` 是 `biu_debug_member_*` 的超集。user class 实例继续复用数据成员过滤/顺序；其他运行时值按固定顺序给出只读子值。旧 `biu_debug_member_*` 的 class-only 语义不变。

| 值种类 | 子值（顺序） | 说明 |
|---|---|---|
| 用户 class 实例 | 数据成员 | 与 `biu_debug_member_*` 相同：数据字段，排除方法、隐式 `__init__` 与内建实例内部槽 |
| `builtin.List` | `[0]`、`[1]`… | `$impl[0..$size)`，按索引顺序；长度/元素校验需要当前上下文 |
| `builtin.Dict` | `[i].key`、`[i].value` | 按 hash map 插入顺序；不暴露 map 内部字段 |
| `builtin.Set` | `[0]`、`[1]`… | 按 hash map 插入顺序 |
| `builtin.Str` | `[0]`、`[1]`… | 按 Unicode scalar 解码；空串无子值 |
| 内建 List/Dict/Set/Str 迭代器 | `container`、`position` | 读取不推进迭代器；容器可继续展开 |
| 函数对象 | `closure`、`self` | 顺序固定；对应指针为空时跳过该项 |
| closure | 捕获绑定名、`<parent>` | 有名字的 var_desc 槽按槽顺序；空槽跳过；父 closure 最后 |
| class 对象 | `mixin[i]` | 仅 mixin 类型结构；不暴露成员索引表 |
| `type_spec` | `raw`、`typeArg[layer][i]` | raw 后按层、按实参顺序展平 |
| 其他 / 标量 / 畸形值 | 无 | 安全降级，不返回内部槽伪数据 |

子值文本与指针约定：

- 真实值（List/Dict/Set 元素、迭代器容器/位置、函数 `closure`/`self`、closure 绑定与父 closure、用户 class 字段）的 `child_value_ptr` 返回归一化后的真实指针；类型文本使用实际运行时类型，closure 绑定/用户 class 字段沿用 var_desc 的声明约束。
- 合成展示叶子（`builtin.Str` 字符、class `mixin[i]`、type_spec `raw`/`typeArg`）的 `child_value_ptr` 为 NULL。Str 字符以 `builtin.Str` 类型和带引号转义的单字符值展示；类型显示叶子的类型标签为 `type`，值文本为类型显示。
- 函数 `closure` 与 closure `<parent>` 的类型标签为 `closure`，值文本为 `<closure @ 0x地址>`；它们对应真实 closure 指针，可继续展开。
- `has_children` 是低成本提示，不是完整结构校验：非空 Str 的载荷通常会返回 1（即使 UTF-8 畸形导致 `child_count()` 返回 0）；`builtin.List` 的展开依赖当前上下文，无上下文时返回 0；其他畸形/越界/标量值安全返回 0 或无子值。
- 非法/越界 index 返回空名、`?` 类型或 `<invalid child>`，`child_value_ptr` 返回 NULL；所有接口保持只读，不分配 GC、不改变 `ctx->exception`。
- 不把 hash map/`$impl`/frame/var_desc/成员索引表、函数签名/默认值、class 成员索引表等内部或未建模元数据伪装成值子值。

## 7. 测试

`test/debug_inspection_test.cpp` 覆盖：

- `DebugInspection.StartupRegistersCurrentContext`：启动器登记当前上下文、入口可读取当前帧、退出后清除；
- `DebugInspection.FrameClosureAndVarReads`：当前/父帧、debug 槽、自身 closure、closure 父链、变量槽、非法输入及无上下文路径，异常/GC 状态保持；
- `DebugInspection.ModuleClosureIsLive`：module init 的 callee 保存后，无预分配的直接追加替换 `module.body[1]` 时仍读取到新 closure，不返回入口快照；
- `DebugInspection.PreallocatedModuleClosure`：预分配的空槽保持未填、逐槽原位填入后定义点 closure 指针稳定，空槽不伪造 var_desc；
- `DebugInspection.InstanceMemberReads`：用户 class 实例字段、mixin/继承合并、`None` 字段、函数值字段、方法/隐式 `__init__` 排除、内建 class 实例与 class/module/函数等非实例值、越界索引、原始值指针、无 GC 分配和异常保持；
- `DebugInspection.MemberValuePtr`：嵌套用户 class 字段、`None` 字段、带 tag 的归一化值指针、越界/非法索引、非用户 class/class/module/内建值、无 GC 分配和异常保持；
- `DebugInspection.ValueTreeContainersAndStrings`：List/Dict/Set/Str/迭代器的子值顺序、Dict key/value、Unicode 字符、嵌套展开、空/畸形/越界值、异常保持与 GC 堆用量不增长；
- `DebugInspection.ValueTreeFunctionsTypes`：函数 closure/self、closure 捕获绑定与父链、class mixin、type_spec raw/type args、泛型实参/多层/嵌套显示、循环/过深层级/畸形类型的有限回退，以及查询的异常与 GC 约束；
- `DebugInspection.VarDescFormatting`：大整数、Unicode 转义字符串、`None`、const 标签、未填哨兵、类型对象和 bytes fallback，并断言 GC 堆用量不增长。

## 8. 限制

- 当前运行期是单线程模型；当前上下文指针是进程级静态值。多线程运行期需要改为线程局部状态并补并发测试。
- 调试帧栈只包含调试构建中登记的生成函数帧；运行期 C 帧不在其中。
- 不提供 DWARF 变量/类型 DI、原生 `frame variable` 或表达式求值；这些是后续阶段的独立能力。
- 成员视图（`biu_debug_member_*` / `biu members`）仅覆盖用户 class 实例的数据成员（字段）；不提供实例方法、class 成员索引表、module 成员、多级成员路径或表达式求值。
- 通用值树按 §6.2 覆盖内建 List/Dict/Set/Str/迭代器、函数/closure、class mixin 和 type_spec；不把函数签名/默认值、class 成员索引表等未建模元数据变成值子值，也不提供表达式求值。
- 内建 class 实例不开放 `biu_debug_member_*` 成员读取；其内部存储不属于语言层字段接口。List/Dict/Set/Str/迭代器只能经 §6.2 的通用值树按固定规则读取。
- 叶子值摘要只专门格式化 `None`、`builtin.Int`、`builtin.Str`；其他类型使用类型/地址回退。通用值树只返回结构子值，不改变该回退文本规则。
