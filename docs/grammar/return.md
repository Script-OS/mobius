# 返回语句 `returnStmt`

> 源码：`src/biuc/return.hpp`（文法 / 语义检查 / `$IR` 转换）、
> `src/biuc/mlir_gen.hpp`（`irGenerateReturn`）、
> `src/biu_rt/call.c`（返回值约束校验，调用协议第 9 步）。
> 关联：[def.md](def.md)（函数定义）、[exp.md](exp.md) §9（栈式求值）、
> [loop.md](loop.md) §4（语句级 CFG 与死块剪除）、
> [../runtime/call.md](../runtime/call.md) §4（调用协议）。

---

## 1. 文法与属性

```
macro stmt returnStmt None Keyword("return") + (refExp | commonExp)(0, 1)
```

| 项 | 值 | 说明 |
|---|---|---|
| 规则名 | `builtin/returnStmt` | 与产生式名一致（macro.md §2.5） |
| 第二栏 | `None` | **无缩进子块**：`return` / `return expr` 之后必须换行 |
| 分组属性 | `category = 0` | **不参与分组**：原样留在父 block 的语句列表里（compile.md §5.3 步骤 2a） |
| 首 token | 关键字 `return` | 登记为保留关键字，不再可能是标识符 |

取值槽是 `(refExp | commonExp)`：`makeRefExp`（[ref.md](ref.md) §1）返回的 `SelectNode`
**首分支是 `ref(...)`、次分支回退 `commonExp`**，因此「一个 refExp」即等价于规格里的
`(refExp | commonExp)`；与 `let` / `const` 的初始化槽完全同构（[var.md](var.md) §1 ④）。

### 1.1 为什么 `category = 0`

`BlockCategory` 阶段只把 `category != 0` 的**连续同号**语句打包成子 block
（compile.md §5.3）。`return` 是「一次性跳转」，既不与自身成组、也不应把相邻的
`if` / `loop` 链粘在一起，因此取 `0`：`applyBlockCategory` 对它原样追加，
`$IR/return` 直接挂在承载块下 —— 与 `assignStmt` / `breakStmt` / `continueStmt` 一致。

### 1.2 装配顺序

`initReturnStmt` 在 `CompileContext::CompileContext` 中于 `initDefStmt` **之后**调用：
`BlockRule::parse` 按子规则**逆序**匹配，故返回语句**最先**被尝试。首 token 是关键字，
与任何既有语句规则都不重叠（不会误吃以 `returned` 之类标识符开头的表达式语句）。
`test/grammar_test_util.hpp` 的 `makeStandardBlock` 同步调用（装配双点纪律）。

---

## 2. AST 与 `$IR`

语句 `AST` 的根形状固定为 `SeqNode{ 'return' token, 可选组 }`；可选组是 `RepeatNode`
的结果（0 或 1 个元素），元素**就是**取值表达式本身（`SelectNode::parse` 直接返回命中
分支的 AST，中间没有 `=` / `:` 那种「符号 + 表达式」包装层）。

`SyntaxConvert` 就地转换为 `$IR/return`，**不带载荷包装**（与 `$IR/exp` / `$IR/assign`
同款，`irDispatch` 只遍历承载块的直接子节点，不会二次分派）：

```
$IR/return                    // 裸 return：**没有**子节点（不伪造空载荷）
$IR/return { 表达式 }         // 带值：subNodes[0] = 取值表达式
```

取值表达式在转换时经 `normalizeCommonExpVarLike` + `normalizeRefExp` 规整
（与 `$IR/exp` / `$IR/assign` 同一组 helper），因此 `return ref(a)` 的组件节点带上
`builtin/expression-stmt` + `subId = CommonExpId::Ref`。

`returnStmtInfo` 只作用于**返回语句节点**（`returnSeqOf` 自己找第一个 AST 子节点）：
裸 `return` 的 `value == nullptr`，带值时指向取值表达式。

---

## 3. 语义检查

**返回语句只允许出现在 `def` 函数体内**（`builtin/defStmt` 的缩进正文中，可任意嵌套在
`if` / `while` / `block` 内）。

理由：模块根 block / 模块 `init` 入口 / `macro` 入口的契约是**返回构造好的 module 对象**
（layout.md §6.2），若允许顶层 `return` 会破坏该契约。

实现：`SemanticCheck` 阶段沿 `node.parent` 上溯，链上没有任何 `builtin/defStmt` → 报错
「return 语句只能出现在 def 函数体内」。放在本阶段（而非代码生成）的理由与 `def` 的
名字唯一性检查相同：**分组之前**尽早报错，报错位置就是语句自身。

嵌套 `def` 内的 `return` 命中的是链上**最近**的那个 `defStmt` —— 正是最内层函数
（每个 `$IR/def` 是独立的 `llvm.func`，见 §4.1）。

**不设置** `VarRegister`（返回语句不引入名字），也不引入变量分析。

---

## 4. 代码生成

### 4.1 就地返回：不引入出口块

```
<求值取值子表达式>                    // 结果落求值栈（语句边界栈恒为空 → 槽 0）
%v = biu_frame_read(ctx, frame, slot)
biu_frame_leave(ctx, %caller)         // 断链 + 还原 ctx->callerFrame
llvm.return %v                        // 裸 return → %v = null（builtin.None）
```

* `%caller` 在函数入口由 `biu_frame_current(ctx)` 取得，是**块支配的 SSA 值**，任何块
  （含 `if` / `loop` body）都能直接用于 `biu_frame_leave` —— 因此**不需要**把返回值经
  块参数汇合到统一出口，也不需要额外出口块。
* **不弹求值槽**：帧随即被销毁，弹槽没有意义；而把值留在槽里可保证它在
  `biu_frame_leave` 之前始终**经帧可达**（`biu_frame_leave` 只断链 + 还原
  `ctx->callerFrame`，**不分配** → 其间没有 GC 窗口，见 layout.md §2.3）。
* `llvm.return` 是终结符 → 其后的语句由 `irDispatch` 的 `irEnsureOpenBlock` 放进**新建
  死块**，函数收尾时按「无前驱」剪除（`irFinishFunctionBody`，loop.md §4）。因此
  `return` 之后的源码合法但不执行，且不会留下悬空的 `cf.br`。

`IrGenState` 为此新增两个字段：`callerFrame`（函数入口的 `%caller`；`irGenerateFunc` /
`irGenerateDef` 写入）与 `inDefBody`（仅 `$IR/def` 的**用户函数体**为 true，模块入口 /
默认值 thunk 为 false）——后者是「`return` 只能在用户函数体内」的**生成期**第二道防线
（第一道是 §3 的语义检查）。

### 4.2 落空路径（函数体自然结束）

函数末的收尾**保持不变**：`irEnsureOpenBlock` → `biu_frame_leave` → `llvm.return null`。
即「没有 `return` 时执行到函数体结束 → 返回 `builtin.None`」。

若最后一块已被某个 `return` 终结，这段收尾会落在死块里并被剪除，**不会重复断链**。

### 4.3 生成代码里**没有**返回值校验

返回值约束的校验**不在函数体**，而在**调用协议**（§5）。好处有两条：

1. **所有调用路径行为一致**：`biu_call` / `biu_call_keep_ref`、`biu_invoke*`、
   `biu_call_op_at`（运算符重载）、宿主直接调用 —— 全部经同一个 `biu_call_impl`。
2. 生成代码更短，且 `def` 与内建函数走同一套校验语义。

---

## 5. 返回值约束校验（调用协议第 9 步）

`biu_call_impl` 在调用实现 `fn(...)` 之后、复位帧挂载之前执行（call.c）：

```
① 把 result 挂到 ctx->callerFrame->value[BIU_FRAME_ARGS]   // 消解/判定可能分配 → 保活
② ret = 描述对象->body[BIU_FUNC_RET_FIELD]
③ ret = biu_resolve_param_constraint_self(ctx, env, rawDesc, ret, selfSource)   // ← 先消解
④ 消解失败（ret == NULL && ctx->error != NULL）→ 结果置 None
   否则 !biu_obj_is_type(ctx, result, ret) → 置错，结果置 None
⑤ 复位挂载
```

**三个要点**：

1. **先消解、后判定**：返回约束与**参数**约束走同一个消解函数、同一份 `env` / `selfSource`
   —— 特化调用（`callee` 的描述对象是 `typeSpec`）时 `env` 非 NULL，约束里的类型参数
   被换成实参类型；非特化时 `env == NULL`，约束原样返回。参数路径也是这两步
   （call.c 步骤 5/6），因此两者语义天然一致。
2. **没有任何特例**：`None` 能否满足约束**完全由 `biu_obj_is_type` 的既有规则**决定。
   按 type_sys.md §16.1，`NULL`（`builtin.None`）是**所有类型**的扩展，因此
   * 裸 `return` / 落空返回在 `-> Int` 下**通过**（与「把 `None` 传给 `Int` 参数」一致）；
   * `-> None`（该槽为 `NULL` = 严格 None）则**拒绝**任何非 `NULL` 结果。
3. **只置不清**：调用前 `ctx->error` 已置（函数体内先前失败）时**不校验**，也不清除
   已有错误 —— 避免用返回值错误掩盖上游错误。失败时结果为 `None` 且 `ctx->error`
   已置，调用方按既有纪律检查；`biu_call` 的 `biu_ref_resolve` 在错误状态下提前返回，
   不会解引用错误结果。

### 5.1 `body[BIU_FUNC_RET_FIELD] == NULL` 的语义

对**可调用**描述对象，该槽 `NULL` 表示「严格 `builtin.None`」。因此内建 / 宿主函数
**必须显式声明**返回约束（不关心返回类型时写 `builtin.Any`，**不能留空**）：

| 构造方 | 返回约束 |
|---|---|
| `biu_func_new`（`def` 定义点） | 语法要求 `-> expr` 必有 → 定义点求值结果（`-> None` 即 NULL） |
| `biu_func_type_new`（函数类型表达式） | 该对象**不可调用**（无函数指针），永远走不到返回值校验 |
| `builtin.Int.__prefill`（bigint.c） | 成功路径恒返回 NULL → 留空即正确的严格 None |
| 宿主 / 测试夹具 | 显式声明（不关心时写 `Any`） |

### 5.2 `return ref(...)`

`return ref(x)` / `return ref(g, s)` 返回的是 **ref 对象本身**（`irLowerRef`）；校验针对
这个**实际返回对象**。随后 `biu_call` 的末步按 ref.md §6 的既有规则**默认解 ref**，
因此普通调用方看到的是解引用后的值，只有 `biu_call_keep_ref` / `biu_invoke_keep_ref`
看到裸 ref。

### 5.3 返回表达式与闭包捕获

`return` 的取值表达式也属于闭包捕获分析的表达式遍历范围（[def.md](def.md) §5.4）：内层
函数直接 `return outer_local` 或 `return ref(outer_local)` 时，外层局部进入外层函数的
closure 计划；return 位于 `if` / 循环块内同样按既有块作用域规则解析。裸 `return`、返回
内层自己声明的局部，或返回模块绑定 / import 绑定，不新增捕获；捕获槽号仍按外层声明
出现顺序分配。无需先写 `let copy: Any = captured` 再 `return copy` 才能返回外层局部。

---

## 6. 非目标与已知限制

* 模块根 / 模块 `init` 入口 / `macro` 入口内的 `return` —— **明确编译错误**（§3）。
* **源码层写不出 `-> T`**（泛型返回约束）：返回约束在**定义点**求值，而类型参数不在
  定义点的作用域内 —— 与「类型参数在函数体内不可引用」同源（def.md §7）。
  约束**消解**机制本身由 `[call]` 的 `Call.ReturnConstraintResolvedByTypeSpec` 直接覆盖
  （`body[4]` = `type_var T`，经 `biu_type_spec` 特化后按实参类型判定）。
* 源码层 `f{Int}(...)` 特化调用的**运行时**行为本轮不验证。
* **不改变任何类型判定规则**：`src/biu_rt/type_sys.c` / `type_sys.h` 本轮零改动；
  返回值校验只是把 `biu_resolve_param_constraint_self` 与 `biu_obj_is_type`
  当作只读工具消费。
* `return` 表达式化、多返回值 / 元组返回、`finally` 类语义、尾调用优化、
  不可达代码诊断。
* `async` / `await` 与返回值的交互；函数体常量折叠 / 内联。
* 复合约束里未覆盖的消解形态：完全沿用 `biu_resolve_param_constraint_self` 的既有
  能力与已知限制（与参数约束同源，不另行扩展）。

---

## 7. 测试与示例

| 位置 | 内容 |
|---|---|
| `test/return_test.cpp`（`[return]`） | 文法形状 / 关键字保留 / `returnStmtInfo` / **category 0 不被分组** / 不粘 `if` 链 / `$IR` 0-1 子节点与 ref subId / 位置限制（顶层、模块级 `if`、模块级 `while` 拒；`def` 内嵌 `if` / `while` / `block` 与嵌套 `def` 合法）/ MLIR 结构（`llvm.return` 计数、`biu_frame_leave`、**生成代码无返回值校验调用**） |
| `test/def_test.cpp`（`[return]`） | JIT：带值返回 / 裸返回 None / 落空 None / 分支内返回 / `while True` 内返回 / 嵌套 `def` 只返回内层 / `return ref(...)` 解引用 / 返回外层值 / 死代码不执行 / 顶层拒绝 / `-> Int` 拒非 Int 值 / `-> Any` 放行 / `-> Int` 接受空 return / `-> None` 接受空 return / `-> None` 拒非 None / 落空路径经校验通过 / 泛型函数与 return 共存 |
| `test/call_test.cpp`（`[call]`） | 调用点校验：匹配透传 / 不匹配置错且结果 None / None+具体类型约束通过 / None+None 约束通过 / 非 None+None 约束报错 / 预置错误不被清除 / **特化调用的约束消解**（`type_var T` → 实参类型，通过 + 拒绝两侧） |
| `test/block_category_test.cpp`（`[BlockCategory]`） | `returnStmt` 的 `category == 0`；两条连续 `return` 不合并；不把两侧 `if` 链粘成一组 |
| `test/compile_test.cpp`（`[Compile]`） | 规则条数 25（+ 手动 `pass` = 26）、`returnStmt` 的回调分类（语义检查 + SyntaxConvert，无 varRegister / blockCategory / varAnalysis） |
| `grammar_test/return/` | `demo_return.biu`：带值返回 / 裸返回 / 落空返回三条路径 |

示例（`grammar_test/return/demo_return.biu`）：

```
# 返回语句：三条路径（docs/grammar/return.md）
def withValue() -> Int:
    return 1

def bare() -> Any:
    return

def fallthrough() -> Any:
    let x: Any = 0
```

> 类型约束必写（[var.md](var.md) §1）：`let x = 0` 在解析期即失败。
