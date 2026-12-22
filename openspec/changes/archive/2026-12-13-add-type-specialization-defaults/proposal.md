# Proposal

## Why

类型特化目前要求实参个数与 `spec_desc` 完全相等。`builtin.List` 只有 `Elem` 一个参数，因此即使只是想让 List 使用默认元素类型，也必须显式写 `List{Any}()`；`List{}()` 不可用。语法层其实已经允许类型参数写可选默认值（`argItem = 名字 + ':' 约束 + ('=' 默认值)?`），但 `def` 的语义检查明确拒绝，class 的 `spec_desc` 生成也尚未接线。

本 change 启用“省略尾部类型参数、由默认值工厂补齐”的能力，并要求仍然显式进入类型特化过程：`List{}()` 合法，但 `List()` 不合法（裸类不得被隐式特化/默认化）。

## What Changes

- **运行期缺省填充**：`biu_type_spec` 接受实参数 ≤ 参数数；尾部缺失参数逐个调用 `spec_desc` 的 `BIU_PARAM_DEFAULT_OFF` 工厂；工厂结果必须是满足约束的类型。缺失参数无工厂 → 错误；显式实参多于参数 → 错误。
- **超集约束**：不允许参数空洞；只能省略尾部。具名类型实参继续不支持（`x{T = 2}` 仍编译期报错）。
- **源码默认值**：启用既有 `class C{T: Constraint = DefaultExpr}` / `def f{T: Constraint = DefaultExpr}` 形式。`def` 语义检查不再拒绝类型参数默认值；类型参数默认值生成无参 thunk，填入 `spec_desc` 的默认槽，定义处 closure 可被捕获。
- **函数对象特化**：泛型函数对象（`def f{T: ...}` 的产物）目前也不支持 `f{...}`（`biu_type_spec` 只接受函数描述对象 / class）。为让 `def` 默认值可用，`biu_type_spec` 必须支持函数对象：返回保留 closure / self 的新函数对象，其 `type` 指向特化函数描述对象；显式 `{}` 仍是必要入口。
- **class `spec_desc` 接线**：`irGenerateClass` 目前把 class `body[2]` 传 NULL；本 change 生成类型参数表（名 / 约束 / 默认 thunk），作为 `C{...}` 与 `C{}` 的基础。`irClassPeak` / 帧槽规划同步扩展。
- **必须显式特化**：`biu_new` 只对“带**非空** `spec_desc` 的裸 class”报错（如 `List()`；声明了非空类型参数列表的 `C` 须写 `C{...}`）。**未声明类型特化参数列表**（或空 `{}`）的普通 class 不受此限制，`C()` 保持合法；因此默认值不会让裸泛型类被隐式特化。
- **List**：给 `builtin.List` 的 `Elem` 注册默认工厂 `Any`；`List{}()` ≡ `List{Any}()`，`List{Int}()` 保持。
- **默认值语义**：默认表达式在类型特化时惰性求值（不是 class 定义时求值），使用定义处 closure；求值结果必须是类型且满足约束；默认值为 `None`（NULL）合法，但工厂失败（`ctx->error` 置位）必须失败。默认表达式不绑定同名类型参数的值，不依赖后续参数。

## Capabilities

### New Capabilities

- `type-specialization-defaults`: 类型特化尾部缺省填充、class/def 类型参数默认值、List 的 `Elem = Any` 默认值，以及“裸泛型类必须显式特化”的约束。

### Modified Capabilities

无：`builtin-float` / `builtin-int` / `builtin-str` / `float-literals` / `type-conversion` 的主 spec 不变。`builtin.List` 的运行时布局与方法不变，仅新增 Elem 默认值；类型特化对象布局与既有判定语义保持。

## Impact

- **修改**：`src/biu_rt/type_sys.c`（`biu_type_spec` 缺省填充 + 函数对象特化、`biu_new` 裸泛型类拒绝）、`src/biu_rt/list.c`（Elem 默认 Any 工厂）、`src/biu_rt/ops.c` / `ops.h`（class / 函数描述 closure 支持、函数对象类型替换助手）、`src/biuc/def.hpp`（移除默认值拒绝）、`src/biuc/mlir_gen.hpp`（class `spec_desc` / def spec 默认槽 / 默认 thunk / class 帧槽）、`src/biuc/mlir_exp.hpp`（`irClassPeak` 同步）、`test/type_sys_test.cpp` / `test/def_test.cpp` / `test/class_runtime_test.cpp` / `test/exp_lowering_test.cpp` / `test/list_test.cpp`、`grammar_test/exp/` 示例、`docs/type_sys.md` / `docs/grammar/def.md` / `docs/grammar/class.md` / `docs/runtime/list.md` / `docs/PROJECT_OVERVIEW.md`。
- **前置语义**：class 源码 `class C{T: Any}` 的 `spec_desc` 由本 change 首次接通；因此 `C{Int}` 也随 change 一起可用。这是 class 默认值可工作的必要条件，不是可裁剪的附加项。
- **不影响**：`biu_type_spec` 的层结构与既有 type_spec 判定；具名类型实参；值参数默认值机制（`BIU_PARAM_DEFAULT_OFF` 在调用协议中的语义不变）。
