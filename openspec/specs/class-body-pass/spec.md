# class-body-pass Specification

## Purpose

定义类体中 `pass` 无操作语句的合法性，使仅含 `pass` 的类可以建立没有成员的空类，同时保持既有类成员和 `mixin` 顺序规则。

## Requirements

### Requirement: 类体接受 pass 无操作语句

`pass` MUST 可以作为类体语句出现，并在解析、成员登记和生成阶段被作为无操作忽略。类体 MUST 允许包含多个成员和任意位置的 `pass`；`pass` MUST NOT 产生成员、名字或增量初始化副作用，也 MUST NOT 改变 `mixin` 必须是首个非 `pass` 成员的要求。

#### Scenario: 仅含 pass 的空类

- **WHEN** 声明 `class C: pass` 并实例化 `C()`
- **THEN** 类定义成功，实例构造成功，类没有附加成员

#### Scenario: 类成员之间出现 pass

- **WHEN** 类体依次包含字段、`pass`、方法和嵌套类型
- **THEN** 所有成员按源码顺序建立，`pass` 不产生额外名字或成员

#### Scenario: pass 不影响 mixin 顺序

- **WHEN** 类体在 `mixin(Base)` 前写 `pass`，随后声明成员
- **THEN** `mixin` 仍是首个有效非 `pass` 成员，类定义和成员合并正常完成

### Requirement: 空类体仍必须显式写出 pass

类体 MUST 至少包含一个有效语句或成员；只有 `pass` 可以用作占位以表达空类。完全没有语句的类体 MUST 继续解析失败，不得被当作空类接受。

#### Scenario: 没有语句的类体被拒绝

- **WHEN** 解析一个只有 `class C:` 而没有类体语句的声明
- **THEN** 解析失败
