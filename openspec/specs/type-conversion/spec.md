# type-conversion Specification

## Purpose

`type-conversion` 定义 Mobius 的统一类型转换协议：以 `builtin.Operator.Convert` 重载声明「源类型到目标类型」的转换，并提供 `builtin.convert(obj, type)` 作为唯一语言层入口，按目标类型精确分派。

## Requirements

### Requirement: Convert 运算符是 Operator 枚举成员且无语法形式

`builtin.Operator` MUST 包含成员 `Convert`，其操作数个数 MUST 为 1（被转换对象）。`Convert` MUST NOT 在 `commonExp` 中拥有词形、优先级层或 AST 节点；它 MUST 只能经目标类型感知的运行期入口求值，MUST NOT 经现有的按操作数分派入口求值。

#### Scenario: 枚举成员与 arity

- **WHEN** 解析 `builtin.Operator.Convert` 并查询其操作数个数
- **THEN** 得到 `Convert` 成员符号，且 arity 为 1

#### Scenario: 没有中缀语法

- **WHEN** 在表达式中书写 `a convert b` 之类的形式
- **THEN** 它不被解析为 `Convert` 运算符；`convert(a, B)` 只能作为普通函数调用解析

#### Scenario: 既有按操作数分派入口拒绝 Convert

- **WHEN** 通过 `biu_call_op_at` 或 `biu_call_op` 以 `Convert` 运算符分派一个对象
- **THEN** 分派失败并置运行期错误标志，不返回结果

### Requirement: Convert 重载声明在源类型类体中

`@op(Operator.Convert)` MUST 只允许用于类体中的 `def`，该 def MUST 恰好有 1 个参数且参数约束为 `Self`（被转换对象）；该 def 的**声明返回类型 MUST 是目标类型**。注册 MUST 把这条实现放入源类型类的 `__op_table[Convert]`，并以声明返回类型作为目标类型键。`__init__` MUST NOT 被声明为 Convert 重载，同一个 def 上 `@op` MUST NOT 重复出现。

#### Scenario: 合法声明完成注册

- **WHEN** 类 `A` 中声明 `@op(Operator.Convert) def to_b(x: Self) -> B`
- **THEN** `A` 的 `__op_table[Convert]` 中出现以 `B` 为目标类型、以该函数为实现的条目

#### Scenario: 参数个数或 Self 约束不符

- **WHEN** `@op(Operator.Convert)` 修饰 0 个或 2 个参数的 def，或参数约束不是 `Self`
- **THEN** 类定义在编译期报错

#### Scenario: 非类体或 __init__ 声明

- **WHEN** 在类体外使用 `@op(Operator.Convert)`，或把 `__init__` 声明为 Convert 重载
- **THEN** 编译期报错

### Requirement: 目标类型按精确同一类型匹配

`convert(obj, target)` MUST 只选择声明返回类型与 `target` 为**同一类型**的实现，其中结构等价的类型特化按 `type-specialization-equivalence` 规则视为同一类型；MUST NOT 因二者存在扩展 / 可赋值关系而匹配。同一源类型类中针对同一目标存在多条实现时，MUST 按注册表的逆序优先（后登记者优先）。没有匹配实现时 MUST 置运行期错误标志且不返回结果。

#### Scenario: 多个目标类型

- **WHEN** 类 `A` 同时有 `-> B` 与 `-> C` 两个 Convert 实现，并分别请求 `B`、`C`
- **THEN** 两次分别调用对应的实现并返回相应目标类型的实例

#### Scenario: 扩展关系不匹配

- **WHEN** 实现声明返回类型为 `B`，而请求目标为 `B` 的基类 `T`
- **THEN** 该实现不被选中；若无其它精确匹配则转换失败

#### Scenario: 后登记者优先

- **WHEN** 同一源类型针对同一目标声明了两条 Convert 实现
- **THEN** 后登记的实现被调用

#### Scenario: 结构等价的特化目标命中

- **WHEN** 实现声明返回类型为 `Box{Int}`，请求目标为另一次求值的 `Box{Int}`
- **THEN** 该实现被视为精确目标匹配并被调用

### Requirement: builtin.convert 是默认可见的转换入口

`builtin` 模块 MUST 导出一个名为 `convert` 的函数值，源码中无需 `import builtin` 即可引用。该函数 MUST 接受 `(obj, type)` 两个位置参数；`type` MUST 是具体类型对象（非 `None`、非类型占位符、非普通实例），否则 MUST 置运行期错误标志。校验通过后它 MUST 委托 Convert 协议求值并返回转换结果。

#### Scenario: 成功转换

- **WHEN** 源类型已声明目标转换，并调用 `convert(obj, Target)`
- **THEN** 返回目标类型的实例且不产生运行期错误

#### Scenario: 目标不是类型对象

- **WHEN** 调用 `convert(obj, 42)` 或以普通实例、`None`、未解析的类型占位符作为第二个实参
- **THEN** 调用失败并置运行期错误标志

### Requirement: 不提供隐式恒等转换

`convert(obj, target)` MUST 只通过显式 Convert 重载完成转换。即使 `obj` 已经满足目标类型，也 MUST NOT 原样返回 `obj`；没有匹配的实现时 MUST 置运行期错误标志。MUST NOT 自动尝试多步转换链。

#### Scenario: 已是目标类型但无重载

- **WHEN** `obj` 本身已经是 `Target` 的实例，但源类型没有针对 `Target` 的 Convert 重载
- **THEN** 转换失败，不返回 `obj`

#### Scenario: 显式恒等重载

- **WHEN** 源类型声明 `@op(Operator.Convert) def identity(x: Self) -> Self` 并以源类型自身为目标
- **THEN** 该显式实现被调用，结果按普通实现返回

### Requirement: 转换实现按类方法调用并校验结果

匹配到的 Convert 实现 MUST 以类方法形式调用：`Self` 上下文为源类型类，`obj` 作为唯一位置实参，不额外传入目标类型对象。调用结果 MUST 满足请求的目标类型；实现失败或结果类型不符时 MUST 置运行期错误标志且不返回结果。转换 MUST NOT 修改 `obj`。

#### Scenario: 实现收到被转换对象

- **WHEN** 对 `obj` 调用匹配的 Convert 实现
- **THEN** 实现收到 `obj` 作为唯一位置实参，`Self` 解析为源类型类

#### Scenario: 结果类型不符

- **WHEN** 匹配到的实现返回的实例不满足请求的目标类型
- **THEN** 转换失败并置运行期错误标志

#### Scenario: 输入不被修改

- **WHEN** 一次转换成功或失败后重新读取 `obj`
- **THEN** `obj` 的成员与数值保持不变

### Requirement: 转换注册在垃圾回收后仍可用

源类型类的 Convert 注册条目与实现函数对象 MUST 在多轮垃圾回收后保持有效；对相同源对象与目标类型的转换结果 MUST 与回收前一致。

#### Scenario: 回收后继续转换

- **WHEN** 在两轮完整垃圾回收后对同一源对象执行相同目标的转换
- **THEN** 转换成功且结果与回收前一致

### Requirement: Int 与 Float 的显式转换

`builtin.Int` 与 `builtin.Float` MUST 通过 `Operator.Convert` 提供双向显式转换：Int→Float 使用 round-to-nearest、ties-to-even 的最近 binary64（溢出 → 错误）；Float→Int 向零截断为任意精度 Int（NaN / `±inf` → 错误）。两边 MUST 通过 `biu_call_convert` 按**精确目标类型**分派，转换不得修改源对象。

#### Scenario: Int→Float

- **WHEN** 调用 `convert(2, Float)` 或 `convert(-3, Float)`
- **THEN** 分别得到 `2.0` 与 `-3.0` 的 Float，源 Int 不变

#### Scenario: Float→Int

- **WHEN** 调用 `convert(2.9, Int)` 或 `convert(-2.9, Int)`
- **THEN** 分别得到 Int `2` 与 `-2`，源 Float 不变

#### Scenario: 非法转换

- **WHEN** Int→Float 溢出，或 Float→Int 遇到 NaN / `±inf`，或源对象 / 目标类型非法
- **THEN** 转换失败并置运行期错误标志，不返回结果

#### Scenario: 精确目标类型

- **WHEN** 以 `Int` 为该协议的目标请求一个 Float 源，或以非 `Float` / 非 `Int` 的目标请求转换
- **THEN** 不匹配的 Convert 条目不被选择；无精确匹配时置运行期错误
