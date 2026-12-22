# module-closure-scope Specification

## Purpose

定义模块级绑定环境的稳定闭包语义，使模块作用域中提前创建的函数、类及其闭包在后续绑定初始化后仍能访问这些绑定。

## Requirements

### Requirement: 模块级绑定环境稳定

同一 module 的模块级绑定 MUST 存在于一个稳定的模块作用域环境中。模块级函数、类及其创建的闭包对模块作用域名字的引用 MUST 访问运行期当前绑定环境，而不是创建时冻结的绑定快照。

#### Scenario: 先定义函数后定义模块变量

- **WHEN** module 先定义引用名字 `a` 的函数 `f`，随后执行 `let a: Any = 42`，再调用 `f()`
- **THEN** `f` 能读到当前模块绑定 `a`，不因缺少模块变量而失败

#### Scenario: 嵌套闭包看到后置模块变量

- **WHEN** 在模块级绑定初始化之前创建了一个引用该绑定的嵌套闭包，并在初始化之后调用
- **THEN** 该闭包能读到已初始化的模块绑定

### Requirement: 后置绑定可见性

在模块级 `let` / `const` / `import` / `def` / `enum` / `interface` / `class` 的初始化完成之后，该 module 中更早创建且词法可见的函数或类 MUST 能读取该绑定；MUST NOT 因函数或类的创建时间而不可见。

#### Scenario: 先定义函数后 import

- **WHEN** 顶层函数在 `import` 语句之前创建，并在 import 完成之后调用，函数体引用 import 绑定
- **THEN** 函数调用解析到该 import 绑定

#### Scenario: 先定义类后添加模块变量

- **WHEN** module 先定义 class，随后定义 class 成员预填充或方法引用的模块级变量，再实例化或调用 class
- **THEN** class 的成员初始化或方法能读到该模块变量

#### Scenario: 多次调用读取同一个后置绑定

- **WHEN** 先创建引用模块名字的函数，之后初始化该模块绑定并多次调用函数
- **THEN** 每次调用都看到同一个已初始化的绑定值

### Requirement: 初始化顺序与未初始化访问

模块级绑定 MUST 保持源码顺序初始化；稳定的模块作用域环境 MUST NOT 提前求值初始化器，也 MUST NOT 把尚未初始化的绑定当作 `None`。初始化前读取该绑定 MUST 触发运行期错误。

#### Scenario: 初始化前读取尚未初始化的绑定

- **WHEN** module 先定义引用 `a` 的函数，并在 `let a` 执行之前调用该函数
- **THEN** 对 `a` 的读取产生运行期错误，而不是返回占位值

#### Scenario: 初始化器保持源码顺序

- **WHEN** 模块级 `let` / `const` / `import` 的初始化表达式引用前面已初始化的绑定
- **THEN** 初始化仍按源码顺序求值，后定义的绑定不会提前执行初始化器

### Requirement: 构建与运行后端一致

稳定的模块作用域语义 MUST 同时适用于 `biu build` 生成的产物和 `biu run` 的 JIT 执行，并保持既有模块初始化、依赖 module、重复名字检查、`const` 只读规则和作用域查找行为。

#### Scenario: 原生与 JIT 结果一致

- **WHEN** 同一份包含提前定义函数和后续模块绑定的 `.biu` 程序分别以 `biu build` 和 `biu run` 执行
- **THEN** 两种执行方式都能读取后置绑定并产生相同的成功结果

#### Scenario: 既有模块初始化回归

- **WHEN** 入口 module 及其依赖 module 初始化、import 绑定后调用模块函数
- **THEN** 既有初始化顺序、查找结果和错误行为保持兼容
