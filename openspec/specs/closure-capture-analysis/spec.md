# closure-capture-analysis Specification

## Purpose

定义闭包捕获分析对 `return` 取值表达式的覆盖，使返回外层函数局部变量时形成正确的 closure 计划，同时保持既有捕获边界与槽位规则。

## Requirements

### Requirement: return 表达式参与捕获分析

闭包捕获分析 MUST 把 `return` 语句的取值表达式当作普通表达式遍历；当嵌套函数边界内的 `return` 引用当前外层函数的局部变量或参数时，该变量 MUST 进入外层 closure 捕获计划。

#### Scenario: 内层函数直接返回外层局部

- **WHEN** 外层函数声明局部变量 `captured`，内层函数执行 `return captured`
- **THEN** 外层函数的 closure 计划包含 `captured`，内层函数可沿 closure 链读取并返回它

#### Scenario: return 表达式中的 ref 引用

- **WHEN** 内层函数执行 `return ref(captured)` 并引用外层函数局部
- **THEN** `captured` 同样进入外层函数的 closure 计划

#### Scenario: return 位于嵌套分支或循环块

- **WHEN** 内层函数在 `if` 或循环块中执行引用外层局部的 `return`
- **THEN** 该外层局部仍被计入捕获

### Requirement: 捕获边界与计划保持

`return` 捕获 MUST 沿用既有解析与遮蔽规则：只有位于嵌套函数边界内、且解析到当前函数声明的局部变量或参数才产生捕获；模块级绑定、import、builtin 和内层函数自己的声明 MUST NOT 因出现在 `return` 中而额外捕获。捕获槽位 MUST 继续按声明出现顺序分配。

#### Scenario: 返回模块变量不产生捕获

- **WHEN** 内层函数执行 `return module_var`，其中 `module_var` 是模块级绑定
- **THEN** 该变量不进入外层函数的 closure 捕获列表

#### Scenario: 裸 return 不产生捕获

- **WHEN** 函数使用裸 `return` 或返回当前函数自己的局部变量
- **THEN** 不因该 `return` 新增外层 closure 捕获

#### Scenario: 多变量与既有槽号不变

- **WHEN** 同一函数中的多个外层局部既在其他位置被捕获又被 `return` 引用
- **THEN** 捕获列表和槽号仍按声明顺序保持唯一且稳定

### Requirement: 直接返回捕获值的运行期行为

修复后的捕获计划 MUST 支持内层函数直接返回捕获变量（无需先在当前帧复制到局部变量），并保持现有 `return`、闭包链及多级嵌套函数的运行期行为。

#### Scenario: 直接返回捕获变量

- **WHEN** 调试构建或 JIT 执行内层函数 `return captured`，外层函数调用该内层函数
- **THEN** 调用成功返回捕获值，不出现缺少 closure 槽或运行期错误

#### Scenario: 多级嵌套返回

- **WHEN** 最内层函数通过 `return` 引用更外层函数的局部变量，中间函数自身不起捕获作用
- **THEN** 正确的外层函数拥有 closure 槽，最内层函数能沿 closure 链读取返回

#### Scenario: 既有 return 行为回归

- **WHEN** 函数使用裸 `return`、`if`/循环内 `return`、死代码后的 `return` 或返回 ref
- **THEN** 返回值、帧断链、死块处理与既有行为保持不变
