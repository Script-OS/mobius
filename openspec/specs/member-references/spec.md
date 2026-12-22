# member-references Specification

## Purpose

定义单参数 `ref(a.b)` 对成员访问的引用构造语义，使 ref 的 getter 读取成员、setter 按成员写入规则写回，同时保持既有 ref 对象和表达式位置不变。

## Requirements

### Requirement: ref 支持成员访问目标

单参数 `ref(a.b)` MUST 被接受；目标对象表达式 `a` MUST 只求值一次，返回的 ref MUST 通过 getter 读取成员 `b` 的当前值。该目标对象 MUST 在 ref 存活期间被保持可达；成员引用 MUST 仍是既有 ref 值，读取该 ref 时按既有默认解 ref 语义得到成员值，且 MUST NOT 新增解引用语法或新的 ref 表达式位置。

#### Scenario: 成员引用读取当前成员值

- **WHEN** 执行 `let r: Any = ref(obj.value)` 并读取 `r`，随后修改 `obj.value` 再读取 `r`
- **THEN** 两次读取分别得到修改前后的成员值，而不是初始化时的快照

#### Scenario: 目标对象只求值一次

- **WHEN** 成员引用的目标表达式带有可观察副作用，并构造 `ref(make().field)`
- **THEN** 目标表达式只执行一次，之后读取该 ref 不重复执行目标表达式

#### Scenario: 既有 ref 形式不变

- **WHEN** 使用 `ref(variable)`、`ref(f())` 或两参数 `ref(getter, setter)`
- **THEN** 它们继续保持原有保持 ref / 调用 / 构造 ref 对象的语义，不因成员引用支持而改变

### Requirement: 成员引用写入遵循成员规则

成员引用的 setter MUST 按普通成员写入规则写入目标对象的成员：具体类的 `const`、类型约束、模块/类型对象只读性和接口约束上下文中的 `const` 标记 MUST 继续生效。写入失败 MUST 在修改数据前发生并置运行期异常；写入成功 MUST 对后续直接读取和通过 ref 读取可见。

#### Scenario: 可写成员通过 ref 更新

- **WHEN** 对可写成员构造 ref 并通过 ref 的 setter 写入新值
- **THEN** 目标成员变为新值，直接读取和 ref getter 都读到新值

#### Scenario: 只读成员通过 ref 写入失败

- **WHEN** 对 `const` 成员或接口上下文的只读成员通过 ref 的 setter 写入
- **THEN** 写入失败并置运行期异常，原成员值保持不变

#### Scenario: 类型不匹配的成员引用写入失败

- **WHEN** 对声明了具体类型约束的成员通过 ref 写入不满足约束的值
- **THEN** 写入失败并置运行期异常，原成员值保持不变
