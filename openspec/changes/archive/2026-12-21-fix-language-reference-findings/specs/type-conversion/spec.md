# Spec Delta

## MODIFIED Requirements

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
