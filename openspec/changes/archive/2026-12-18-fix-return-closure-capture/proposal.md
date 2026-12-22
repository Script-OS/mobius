# Proposal

## Why

闭包捕获分析当前遍历 `$IR/var_def`、`$IR/assign`、`$IR/exp`、`$IR/if`、`$IR/loop`、嵌套 `def`/`class`，但忽略 `$IR/return` 的取值表达式。因此内层函数仅通过 `return outer_local` 引用外层函数局部变量时，该变量不会进入外层 closure 计划；运行期会因缺少 closure 槽而失败。现有测试不得不在返回前先把捕获变量复制到局部变量来规避。

## What Changes

- 在闭包捕获分析中把 `$IR/return` 的取值表达式按普通表达式引用遍历；`return ref(x)` 等表达式的变量引用同样参与捕获判断。
- 捕获结果继续沿用现有规则：只有嵌套函数边界内引用、且解析到当前函数声明的外层局部变量才产生捕获；模块绑定、builtin 和内层自己的声明不产生额外捕获。
- 增加纯 AST 捕获分析测试、JIT 直接返回捕获变量的测试，并移除/替换 LLDB 集成测试中为此 bug 添加的 `let copy: Any = captured` 规避写法。
- 更新 `return` 与闭包捕获相关文档和路线图说明。

本 change 只修复 `return` 取值表达式的捕获分析遗漏，不处理 `try`/`raise` 等其他尚未接入闭包遍历的语句形态，也不改变运行期 closure 布局、函数代码生成或模块 closure 语义。

## Capabilities

### New Capabilities

- `closure-capture-analysis`: 定义函数体及嵌套函数中变量引用如何进入 closure 捕获计划的行为，确保 `return` 表达式也参与捕获分析。

### Modified Capabilities

- （无）

## Impact

影响 `src/biuc/closure.hpp` 的 AST 语句遍历、闭包捕获分析测试、`def`/`return` 的 JIT 测试、LLDB 插件集成测试及语法/路线图文档。不改变 runtime ABI、默认构建、函数调用协议或执行结果（除修复原本失败的捕获返回场景）。
