# Spec Delta

## MODIFIED Requirements

### Requirement: 缺省填充不改变显式特化语义

显式提供全部参数时 MUST 与既有 `biu_type_spec` 行为一致；不得把省略规则应用到非尾部、具名类型实参或已有 type_spec 的层结构。既有 type_spec 的层数、实参顺序与显式实参约束校验 MUST 保持；特化类型之间的类型等价关系由 `type-specialization-equivalence` 能力定义。

#### Scenario: 全显式不调用默认工厂

- **WHEN** 对 `C{T: Any = Int, U: Any = Str}` 特化 `C{Bool, Bool}`
- **THEN** 两个默认工厂都不被调用，实参为 Bool、Bool

#### Scenario: 具名类型实参仍不支持

- **WHEN** 编译 `x{T = Int}`
- **THEN** 仍按既有规则报“具名类型实参尚未实现”，不尝试默认填充

#### Scenario: 不允许中间空洞

- **WHEN** 对 `C{T: Any = Int, U: Any}` 特化 `C{}`
- **THEN** 失败；只允许省略尾部，且缺失的 U 没有默认值
