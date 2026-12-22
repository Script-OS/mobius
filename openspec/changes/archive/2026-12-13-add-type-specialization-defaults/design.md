# Design

## Context

`BIU_PARAM_DEFAULT_OFF` 已存在于参数描述对象中，`biu_call` 用它补齐值参数；但 `biu_type_spec` 仍要求实参数与 `spec_desc` 完全相等。源码文法 `argItem` 已允许类型参数写 `= 默认表达式`；`def` 在 SemanticCheck 拒绝它，`class` 虽保留到 `$IR/class_spec`，但 `irGenerateClass` 把 class `body[2]` 传 NULL，因此泛型 class 的 `spec_desc` 从未接通。

另外，泛型函数对象（`def f{T}` 的产物）目前不能 `f{Int}`：`biu_type_spec` 只接受 class / 函数描述对象，不能接受函数对象。要让 `def` 默认值真正可用，这是必要的前置接线。

## Goals / Non-Goals

**Goals**

- `biu_type_spec` 支持尾部缺省填充；默认工厂来自 `spec_desc`。
- 启用既有 `class C{T: C = D}` / `def f{T: C = D}` 语义与代码生成。
- 接通 class `spec_desc`，使 `C{Int}` / `C{}` 可用。
- 支持函数对象的显式特化 `f{}` / `f{Int}`（返回保留 closure / self 的新函数对象）。
- `List{}()` 合法（Elem 默认 Any）；`List()` 失败；只有带非空 `spec_desc` 的裸泛型类必须显式 `{}`。
- 保持显式特化、type_spec 层结构、List 运行时布局与方法不变。

**Non-Goals**

- 不实现具名类型实参（`x{T = Int}` 仍编译期报错）。
- 不允许中间参数空洞或非尾部省略；只按位置省略尾部。
- 默认表达式不引用同名类型参数，也不依赖后续类型参数（默认 thunk 只捕获定义处 closure）。
- 不改变值参数默认值 / `biu_call` 的既有语义，不改变 List 方法 / Index / Iterator。
- 不实现函数类型的运行时特化调用以外的新函数语法。

## Decisions

### D1：默认工厂契约与 `biu_type_spec`

`spec_desc` 的 `BIU_PARAM_DEFAULT_OFF` 对类型参数复用 `biu_native`/`BIU_FN` 约定：

```text
factory(ctx, definition, emptyTuple) -> 类型对象（可为 NULL = builtin.None）
```

- `definition`：class 对象（class 默认）或函数对象（def 默认）；工厂经 `biu_callee_closure` 取定义处 closure。
- `biu_callee_closure` MUST 支持 class（`body[BIU_CLASS_CLOSURE_FIELD]`）与函数对象；函数描述对象可从 `body[BIU_FUNC_CLOSURE_FIELD]` 取得。
- 工厂置 `ctx->error` → 特化失败；返回 NULL 且无错误 → 合法默认值 None（仍须过约束）。
- 工厂结果先 pin，构造/挂接 type_spec 后 unpin；类型检查与显式实参同一套 `biu_is_type_object` + `biu_type_is_type`。

`biu_type_spec` 算法：

1. 解析 callee 为 raw class / raw func desc / 函数对象；已有 type_spec 时保留现有层。
2. 取 raw 的 `spec_desc`（长度整除 stride）。无 `spec_desc`：实参必须为空。
3. 令 `n = spec_desc 参数数`、`m = args.size`；`m > n` → 错误。
4. 新建 n 槽 layer：前 m 槽复制显式实参并校验；i ∈ [m,n) 取默认工厂：
   - 无工厂 / 非 `biu_native` → 错误；
   - 调用工厂；错误 → 失败；
   - 结果不是类型或不过约束 → 失败。
5. 构造现有格式的 type_spec（class / func desc）。
6. 若 callee 是**函数对象**：创建新函数对象，复制 body（self / self_type 等），`type = type_spec`；保留原 closure。调用方因此可在 `f{...}(...)` 中经 `biu_call` 走现有 type_spec 函数描述路径。
7. 若 callee 是 class：返回 type_spec；class 实例化仍走 `biu_new`。

### D2：源码默认值生成（def / class）

既有 `argItem` 已支持 `= 默认表达式`；不新增文法。默认值生成与值参数默认值同构：

- 每个带默认值的类型参数生成一个无参 default thunk（`BIU_FN`），表达式在 thunk 内求值；
- 填进 `spec_desc[i*3 + BIU_PARAM_DEFAULT_OFF]`；
- thunk 不拥有自己的 closure，运行时经 `biu_callee_closure(callee)` 取定义处 closure；
- `def` 的 SemanticCheck 删除“类型特化参数的默认值尚未实现”拒绝；
- `class` 的 `$IR/class_spec` 已有 `$IR/def_param`；在 `irGenerateClass` 中构造与 def 相同的名 / 约束 / 默认值表，并传给 `biu_class_new` 的 `body[2]`。

这是 class 泛型特化的前置：没有 class `spec_desc`，`C{Int}` 与 `C{}` 都无从校验/填充。默认值只是该表的一个槽。

### D3：class 代码生成的帧槽与峰值

当前 `irGenerateClass` 使用 `kName=0, kInstIdx=1, kClassIdx=2, kMixins=3, kClassObj=4, kBase=5`。新增 `kSpec=5`，把表达式求值基址改为 `kBase=6`：

- 先建 spec 表（`irTupleNewAt(kSpec, n*3)`），再求约束 / 成员 / mixin；
- 默认 thunk 的符号名用 `state.defSeq++`（与 prefill 同一唯一序号空间），避免同名类定义冲突；
- `irClassPeak` 的 base 同步为 6，并把每个类型参数约束表达式的 `irExpPeak` 纳入峰值；
- 默认表达式在 thunk 内求值，峰值单独规划，不占 class 定义帧。

### D4：裸泛型类必须显式特化

`biu_new` 校验：

- callee 是 class：若 `body[BIU_CLASS_SPEC_DESC_FIELD]` 是非空 tuple → 错误（“泛型类须先经类型特化；List() 非法”）；若为 NULL 或空 tuple → 按普通 class 直接实例化，`Plain()` 合法；
- callee 是 type_spec：按现有流程；
- 因此 `List()` 在 `biu_new` 入口失败，`List{}()` 先经 `biu_type_spec` 填 Any，再成功；未声明类型参数列表的 class 不受影响。

`biu_call` 已对未特化泛型函数描述对象报错，函数对象 `f()` 的拒绝沿用该检查；`f{}` 由 D1 的函数对象特化产生 type_spec 后才可调用。

### D5：List 默认值

`builtin.List` 的 `Elem` spec_desc 默认槽填一个 native 工厂，返回 `biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)`。List 布局 / 方法 / Index / Iterator 不变。`List{}` 的 type_spec layer 实参为 Any；`List{Int}` 不变。

### D6：测试与文档

- Runtime：type_spec 缺省、缺失无默认、默认不满足约束、显式多于参数、None 默认、class/def default closure。
- JIT：`List{}()` / `List{Int}()` / `List()`；`class C{T: Any = Int}` 的 `C{}()` / `C{Int}()`；`def f{T: Any = Int}` 的 `f{}()` / `f{Int}()`；默认 thunk 捕获局部变量。
- 文档：`docs/type_sys.md` §4/§7.3、`docs/grammar/def.md` §1/§3/§4、`docs/grammar/class.md` §9、`docs/runtime/list.md`、`docs/PROJECT_OVERVIEW.md` 计数/行数。
- 不修改主 specs（新 capability 单独落盘）。

## Risks / Trade-offs

- **class 泛型首次接线**：`class C{T}` 从“只记录 spec_desc”变为可 `C{Int}`；这会扩大行为面，但它是默认值可用的必要条件，必须测试无默认的显式特化。
- **函数对象特化**：`f{Int}` 目前未验证运行时；必须保留函数对象 body / closure / self，否则方法或捕获会坏。
- **惰性默认值**：默认表达式在特化时才求值；若默认是局部变量别名，捕获语义必须与值参数默认 thunk 一致。
- **默认 None**：工厂返回 NULL 既可能是合法 None 也可能是失败；以 `ctx->error` 区分，不能把 NULL 一律视为失败。
- **裸类拒绝**：只对带非空 `spec_desc` 的 class 生效；必须确认无 `typeArgList` 的 `class Plain` 与空 `class Plain{}` 仍是普通类，`Plain()` 不被误拒。
- **函数默认 thunk 的 closure**：`biu_callee_closure` 对 class 的扩展必须只读、不改变既有 class 行为。

## Migration Plan

1. 先接通 class `spec_desc` 与 def spec 默认槽（无默认值也能显式特化）。
2. 实现 `biu_type_spec` 缺省填充与函数对象特化；加 `biu_new` 裸泛型类拒绝。
3. 给 List 填默认 Any；补 JIT。
4. 更新文档/测试；回滚时删除默认槽填充与 class spec_desc 接入，恢复现有“必须全量参数”的行为。
