# interface-method-signatures Specification

## Purpose

定义接口方法签名的参数与返回约束如何参与结构判定，使普通实例能够按完整方法签名满足接口，同时保持接口属性与内建迭代协议的行为。

## Requirements

### Requirement: 接口方法按完整签名进行结构判定

当接口用于实例值的 `is` 判定或类型约束时，接口方法签名 MUST 包含参数名、顺序、参数约束与返回约束；判定 MUST 按完整签名比较，不得只检查返回约束。方法签名匹配 MUST 要求实例成员为函数对象、参数数量与参数名按序一致、双方参数均无默认值、参数约束按逆变兼容、返回约束按协变兼容；`Self` MUST 按被判定实例的类型解析。接口方法仍 MUST 无函数体、无参数默认值、无类型特化参数。

#### Scenario: 具体返回类型按协变规则匹配

- **WHEN** 接口声明 `def describe() -> Any`，类声明 `def describe() -> Int`，并检查实例是否满足接口
- **THEN** 接口判定成功，因为 `Int` 是 `Any` 的扩展

#### Scenario: 具体返回类型不能反向匹配

- **WHEN** 接口声明 `def describe() -> Int`，类声明 `def describe() -> Any`
- **THEN** 接口判定失败，因为 `Any` 不是 `Int` 的扩展

#### Scenario: 参数约束按逆变规则匹配

- **WHEN** 接口声明 `def consume(x: Int) -> Bool`，类分别声明 `def consume(x: Any) -> Bool` 与 `def consume(x: Int) -> Bool`
- **THEN** 前者匹配接口，接口参数为 `Any` 而类参数为 `Int` 时不匹配

#### Scenario: 参数名或默认值不一致

- **WHEN** 接口方法要求 `def m(x: Int) -> Any`，实现方法使用不同参数名或带有参数默认值
- **THEN** 接口判定失败

#### Scenario: Self 解析后比较

- **WHEN** 接口方法与实现方法都声明 `def copy(other: Self) -> Self`
- **THEN** 在实例上以实际类型解析 `Self` 后，方法签名匹配

### Requirement: 接口属性与内建迭代接口保持既有判定

接口属性成员 `let` / `const` MUST 继续按成员存在性和类型约束判定；接口成员的写入权限 MUST 按接口约束上下文中的成员标记处理，不因方法签名判定而改变。内建 `Iterable` / `Iterator` 接口和 `for` 协议 MUST 保持既有可用行为：内建可迭代对象仍可被 `for` 遍历，内建迭代器仍按 `next` / `done` 推进。

#### Scenario: 属性接口不受方法签名规则影响

- **WHEN** 接口只声明属性成员，实例具有对应属性并满足类型约束
- **THEN** 接口判定成功；属性只读性由接口成员写入规则处理

#### Scenario: 内建迭代协议继续工作

- **WHEN** 对 `List{Int}` 或 `Str` 等内建可迭代值执行 `for` 循环
- **THEN** 循环按既有迭代协议执行，内建 `Iterable` / `Iterator` 接口的零参数方法判定成功
