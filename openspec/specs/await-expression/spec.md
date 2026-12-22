# await-expression Specification

## Purpose

定义 `await` 表达式作为二元运算右操作数时的解析规则，同时保持其既有低优先级关联和“当前求值尚未实现”的编译期错误语义。

## Requirements

### Requirement: await 可作为二元运算右操作数解析

`await` MUST 可以作为二元运算符的右操作数出现；具体地，`a + await b` MUST 解析为 `a + (await b)`，而不是解析失败或把 `await` 作为左侧表达式的一部分。该解析规则 MUST 保持 `await` 的求值仍未实现，因此生成 IR 时必须继续报既有编译期错误，MUST NOT 静默求值为某个运行期值。

#### Scenario: 二元右操作数解析成功

- **WHEN** 编译包含 `a + await b` 的表达式
- **THEN** 语法解析成功，表达式结构等价于 `a + (await b)`；随后因 `await` 求值未实现而在编译期失败，而不是报语法解析失败

#### Scenario: await 结果不产生运行期值

- **WHEN** 包含 `await` 的可执行语句进入 IR 生成
- **THEN** 编译失败，不生成可执行产物，也不在运行期求值 `await`

### Requirement: await 保持低优先级关联

位于表达式首部时，`await` MUST 继续作用于其后的完整表达式，因此 `await a + b` MUST 解析为 `await (a + b)`；新增的右操作数解析 MUST NOT 改为把 `await` 提升为普通高优先级前缀。

#### Scenario: 首部 await 关联不变

- **WHEN** 解析 `await a + b`
- **THEN** `await` 的作用范围包含整个 `a + b`，而不是只包含 `a`

#### Scenario: 右操作数 await 不与首部规则混淆

- **WHEN** 在同一表达式中分别使用 `await a + b` 与 `a + await b`
- **THEN** 前者为 `await (a + b)`，后者为 `a + (await b)`；两者均因 await 未实现而在编译期失败，但解析分组不同
