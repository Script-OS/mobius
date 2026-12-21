# 装饰器（`@` + 表达式）

装饰器用于在**定义之后**调整该定义构造出的对象：函数、enum、interface、class。
语义与 Python 装饰器一致 —— 把定义构造出的对象交给装饰器函数，用返回值替换原对象。

> 相关文档：[def.md](def.md)（`def` 定义）、[enum.md](enum.md)、[interface.md](interface.md)、
> [compile.md](../compile.md) §5（五阶段 transform）、[macro.md](macro.md)（`macro stmt` 表示法）。

---

## 1. 文法与语句属性

```
macro stmt decoratorStmt None Symbol("@") + commonExp
```

| 项 | 值 |
|---|---|
| `RuleKey` | `builtin/decoratorStmt` |
| 根节点 | `SeqNode{ TokenNode(Symbol, "@"), commonExp }` |
| 第二栏（subBlock） | `None` —— 装饰器必须独占一行，不带缩进子块 |
| `category` | **1**（与 `defStmt` / `enumStmt` / `interfaceStmt` 同组） |
| `head` / `next` | `true` / `true` |
| `tail` | **`false`** —— 装饰器不封口（后面还有定义） |
| `tailable` | **`false`** —— **不允许**作为分组 / 子块的最后一条语句 |

`@` 已经是合法符号 token（`constants.cpp` 的 `SymbolRE` 字符类含 `@`），因此**词法层零改动**，
也不新增关键字。

### 1.1 为什么这四个属性够用

`BlockCategory`（[compile.md](../compile.md) §5.3）把**连续同 grouping 号**的语句收进一个
`commonBlock(subId = category)`，并按通用规则校验：首条 `head`、其余 `next`、非末条 `!tail`、
**末条 `tailable`**。于是：

| 写法 | 结果 | 依据 |
|---|---|---|
| `@a` + 定义 | **合法**：同一组 `[@a, 定义]` | `@a` 的 `next = true` 可并入；定义的 `tail = true` 收尾 |
| `@a` `@b` + 定义 | **合法**：可叠加多层 | 同理，装饰器之间也靠 `next` 相连 |
| 只有 `@a` 结尾 | **报错** | 它是组的末条且 `tailable = false` |
| `def …` 之后再 `@a` | **报错** | `def` 的 `tail = true` 已封口 → 新组只有 `@a` → 同上 |
| `@a` + `let` | **报错** | `let` 是 category 0，无法与装饰器同组 |

这些拒绝都发生在 **BlockCategory 阶段**（transform），不是解析阶段 —— 解析只保证「`@` 后面
有一个表达式」。`test/decorator_test.cpp` 的 `GroupingRejects` 用 `compileErrorText` 断言它们。

---

## 2. `$IR` 形状

分组出口（`compile.hpp` 的 `commonBlock` → category 1 分支）在含装饰器时组装成：

```
$IR/decorated
├─ $IR/decorator { <commonExp AST> } × N     ← 源码顺序（外 → 内）
└─ $IR/def | $IR/enum | $IR/interface | $IR/class   ← 唯一被装饰的定义
```

`$IR/decorated` 的 `subId` 记录**内置标记装饰器**：

| `subId` | 含义 |
|---|---|
| 0 | 普通装饰链（N 个 `$IR/decorator`，N ≥ 1） |
| 1 | 链中曾出现内置标记 `@classmethod` —— 它已被摘除、**不在**子节点里（N 可为 0）。成员落点据此在编译期判定，见 [class.md](class.md) §6 |

| 节点 | `subId` | 载荷 |
|---|---|---|
| `$IR/decorated` | 0 / 1 | `subId = 0`：N 个 `$IR/decorator` 子节点 + 1 个定义子节点；`subId = 1`：链中含 `@classmethod` 标记（已摘除，见 [class.md](class.md) §6）。`@op(...)` 不占用 `subId`——它以**保留的** `$IR/decorator` 子节点表示（运行期应用时按形状滤掉，见 [class.md](class.md) §6.3） |
| `$IR/decorator` | 0 | 1 个表达式子节点（该装饰器的 `commonExp`，代码生成时求值） |

不含装饰器时行为**完全不变**：仍直接展平成 `$IR/def` / `$IR/enum` / `$IR/interface`
（三条 `irMake*FromGroup`）。

访问器（`src/biuc/decorator.hpp`）：`irIsDecoratedNode` / `irIsDecoratorNode` /
`irDecoratorsOf`（返回源码顺序的装饰器列表）/ `irDecoratedDefinitionOf` /
`irDecoratorExpressionOf`。

---

## 3. 求值顺序与应用顺序

```
@outer(a)
@inner
def foo() -> None:
    pass
```

等价于（原理说明；不存在真正的 `_foo` 函数）：

```
def _foo() -> None:
    pass
const foo = outer(a)(inner(_foo))
```

两条顺序**不同**，都与 Python 一致：

1. **求值**（求装饰器表达式）：**源码顺序，外 → 内** —— 先 `outer(a)`，再 `inner`，最后造定义对象。
2. **应用**（调用装饰器）：**自下而上，内 → 外** —— 先 `inner(obj)`，再 `outer(a)(…)`。

`test/decorator_test.cpp` 的 `JitApplyOrderIsBottomUp` 用两个「把被装饰对象换成恒返回常量
的函数」的装饰器验证：`@d1`（返 1）在 `@d2`（返 2）之上时，`foo()` 得到 **1** —— 只有外层
最后应用才可能。

---

## 4. 代码生成

`irGenerateDecorated` 四步：

1. 为 N 个装饰器分配**帧临时槽**（`frameVarBase + nextVarSlot` 起的 N 个槽），按源码顺序
   逐个求值后立即读回、写进临时槽。
   *为什么不能留在求值栈上*：定义生成器在语句边界把求值栈清回 0，栈上放不住。
   *为什么模块作用域也要占帧槽*：模块 init 入口同样有自己的帧 —— 帧容量因此把
   `irDecoratorTempCountOfBlock` **独立于 `moduleScope`** 计入。
2. 生成被装饰的定义对象，但**只产出对象、不写值**：`IrGenState::deferred` 指向一个
   `DeferredBind{name, place, index, value}`，四个定义生成器（`def` / `enum` / `interface` /
   `class`）在 `deferred != nullptr` 时把落点记录进去而不是调用 `biu_*_var_def`。
   **编译期的名字登记照旧发生**（`scope->bindFrameVar` / `bindClosureVar`、模块预扫描），
   所以后续语句仍能解析到这个定义名 —— 被推迟的只是运行期那次写值。
   被装饰的定义是 class 时，类体成员在生成期间临时清空该 `deferred` 状态，成员装饰链
   在定义点独立完成并立即写入当前 class；class 名本身仍由外层包装器延迟绑定
   （见 [class.md](class.md) §5/§6）。
3. **自下而上**应用：`cur = biu_invoke(ctx, decorator[i], tuple1(cur), NULL)`，
   `i = N-1 … 0`。实参元组用 `biu_tuple_new(ctx, 1)` + `biu_tuple_set(t, 0, cur)`。
4. 以**定义名**把最终值写成 **const** 变量，落点由 `DeferredBind` 决定：
   `biu_scope_var_def`（模块 closure）/ `biu_closure_var_def`（函数 closure）/
   `biu_var_def`（栈帧）—— 与 `def` / `enum` / `interface` / `class` 的落点完全同款。

`biu_invoke` 的分派规则（`ops.c` 的 `biu_invoke_impl`）：
**class / class 的 type_spec → `biu_new`（实例化），其余 → `biu_call`**。

`irGenTable` 因此多两项（**48** 项）：`$IR/decorated` → `irGenerateDecorated`、
`$IR/decorator` → no-op 载荷。

---

## 5. 语义与边界

| 项 | 行为 |
|---|---|
| 可装饰对象 | `def` / `enum` / `interface` / `class`（都是 category 1），以及**类体内**的成员定义 |
| 叠加层数 | 任意 N 层 |
| 绑定 | 装饰结果以**定义名**绑为 **const**（与 `def`/`enum`/`interface`/`class` 同款） |
| 装饰器值 | 运行期须可调用；**可调用性不做编译期检查**（见非目标） |
| 求值栈峰值 | `max(各装饰器表达式峰值, 内层定义峰值)` —— 各自在空栈上求值，取 max 而非求和 |
| 帧变量容量 | N（装饰器临时槽）+ 内层定义的局部变量数；class 定义帧另计类成员（含嵌套 class）运行期装饰链临时槽，实例成员装饰链在预填充函数帧单独计入 |
| `let` / `const` | **不可装饰**：它们是 category 0，无法与装饰器同组 → 装饰器单独结尾即报错 |

`@classmethod` 与普通装饰器可按任意顺序叠加；class 定义装饰器与类体成员装饰器也可以同时使用。类名延迟绑定与类成员的立即写入互不干扰（见 [class.md](class.md) §5/§6）。

---

## 6. 非目标

* **编译期 / 内置装饰器**（影响编译器工作流，如 `@inline`）：本轮未实现。`$IR/decorator`
  的载荷形态保留了扩口 —— 后续可在 `SyntaxConvert` 阶段识别装饰器名字做编译期改写。
* **内置标记装饰器**：`@classmethod` 是 builtin 导出的**符号量对象**（不是函数），由编译器
  识别后从运行期装饰链里**摘除**，只留 `$IR/decorated.subId = 1` 作为编译期标记 —— 因此
  它不产生 `biu_invoke`（见 [class.md](class.md) §6）。`@op(Operator.<名>)` 同理：`op` 是
  **函数对象**（所以 `@op(...)` 是合法调用形式），编译器识别后把它从运行期链摘除、按实参
  在编译期定位 `__op_table` 槽位；但它**保留** `$IR/decorator` 子节点（生成阶段据此取槽位，
  理由见 [class.md](class.md) §6.3）。示例程序：`grammar_test/op/demo_op.biu`（由
  `test/class_runtime_test.cpp` 的 `ClassRuntime.JitOpDemo` 读取并执行）。这两者属于「编译期
  装饰器」的现行实例；其它编译期装饰器（如 `@inline`）仍未实现。
* 装饰 `let` / `const` / 语句块。
* **装饰器的静态类型检查**：装饰器是否为函数只在运行期由 `biu_invoke` / `biu_call`
  判定（`biu_call_error` 置 `ctx->error`）。故 `@1` 这类写法能通过编译。
  注意 `@1`、`@None` 实际不会被判为错误：它们的 type 分别指向 `builtin.Int` /
  `builtin.None` **class**，`biu_invoke` 会按 class 走 `biu_new`（实例化）。
* 不改 `src/biu_rt/**`：本特性**不新增运行期原语**，全部复用既有的
  `biu_invoke` / `biu_tuple_new` / `biu_tuple_set` / 三落点 `biu_*_var_def`。

---

## 7. 测试与示例索引

| 内容 | 位置 |
|---|---|
| 文法、属性、分组拒绝、`$IR` 形状、invoke 计数、JIT 端到端 | `test/decorator_test.cpp`（`[decorator]`，12 用例） |
| 可运行示例（单层 / 多层 / 带参 / enum / interface） | `grammar_test/decorator/demo_decorator.biu` |
| 装配双点 | `src/biuc/compile.hpp` 的 ctor 与 `test/grammar_test_util.hpp` 的 `makeStandardBlock` |

JIT 端到端覆盖：恒等装饰器；两层装饰的**自下而上**应用顺序；装饰器写在 `def` 体内
（落**栈帧**落点）；装饰 `enum` / `interface` 后对象形状不变（`extendType` 仍是
`BIU_ENUM_EXTEND_TYPE` / `BIU_INTERFACE_EXTEND_TYPE`）；装饰后的名字仍可被后续语句引用。
