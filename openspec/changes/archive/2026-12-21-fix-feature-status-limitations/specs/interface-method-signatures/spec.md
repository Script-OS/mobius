# Spec Delta

## MODIFIED Requirements

### Requirement: 接口属性与内建迭代接口保持既有判定

接口属性成员 `let` / `const` MUST 继续按成员存在性和类型约束判定；接口成员的写入权限 MUST 按接口约束上下文中的成员标记处理，不因方法签名判定而改变。内建 `Iterable` / `Iterator` 接口和 `for` 协议 MUST 保持既有可用行为：内建可迭代对象仍可被 `for` 遍历，内建迭代器仍按 `next` / `done` 推进。

#### Scenario: 属性接口不受方法签名规则影响

- **WHEN** 接口只声明属性成员，实例具有对应属性并满足类型约束
- **THEN** 接口判定成功；属性只读性由接口成员写入规则处理

#### Scenario: 内建迭代协议继续工作

- **WHEN** 对 `List{Int}` 或 `Str` 等内建可迭代值执行 `for` 循环
- **THEN** 循环按既有迭代协议执行，内建 `Iterable` / `Iterator` 接口的零参数方法判定成功
