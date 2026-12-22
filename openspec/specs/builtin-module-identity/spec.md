# builtin-module-identity Specification

## Purpose

定义同一运行期上下文中 builtin 模块的唯一实例语义，确保启动、import、模块缓存和类型锚点始终指向同一个 builtin 对象。

## Requirements

### Requirement: 同一运行期上下文的 builtin 身份唯一

同一运行期上下文（同一 ctx）中的 builtin 模块 MUST 只有一个模块对象。启动初始化建立的 builtin MUST 与任意后续根模块 `builtin` import 得到同一个对象；已有 builtin 时 MUST NOT 创建第二个模块对象或重新执行 builtin 初始化。

#### Scenario: 启动已建立 builtin 后 import

- **WHEN** 运行期上下文已通过启动初始化建立 builtin，随后执行 `import builtin` 或 `from builtin import ...`
- **THEN** import 解析到启动建立的同一个 builtin 模块对象，不重新执行 builtin init，也不替换该上下文已有的 builtin 内容

#### Scenario: 同一上下文重复 import builtin

- **WHEN** 在同一运行期上下文中多次执行 `import builtin` / `from builtin import ...`
- **THEN** 每次得到同一个 builtin 模块对象，builtin 初始化最多执行一次

### Requirement: 没有既有 builtin 时首次 import 完成一次初始化

运行期上下文尚无 builtin 时，根模块 `builtin` 的首次 import MUST 创建一个 builtin 模块、完成一次初始化并登记为当前上下文的 canonical builtin；后续 import MUST 复用该实例。

#### Scenario: 首次 import 初始化并登记

- **WHEN** 一个尚未建立 builtin 的运行期上下文首次 import 根模块 `builtin`
- **THEN** 该次 import 创建一个 builtin 模块并执行一次初始化，随后该上下文的 builtin 锚点指向这个对象

#### Scenario: 首次 import 后再次 import

- **WHEN** 上下文在首次 builtin import 之后再次执行 `import builtin`
- **THEN** 返回首次创建的同一个模块对象，不再执行初始化

### Requirement: builtin 导入不得通过模块缓存暴露第二实例

根模块 `builtin` 的 import MUST 以当前上下文的 canonical builtin 为准。即使模块缓存中已有不同的 builtin 条目，import MUST NOT 返回另一个模块对象或重新初始化。

#### Scenario: 缓存中存在不同的 builtin 条目

- **WHEN** 同一上下文的模块缓存中存在一个不同于 canonical builtin 的 `builtin` 条目，随后执行 `import builtin`
- **THEN** import 仍返回 canonical builtin，不返回缓存中的旧对象，也不重新执行初始化

#### Scenario: 缓存不可用时仍不创建新实例

- **WHEN** 运行期上下文已有 canonical builtin，但模块缓存不可用，随后执行 `import builtin`
- **THEN** import 仍返回该 canonical builtin，且不创建新的 builtin 模块对象

### Requirement: 后置 builtin import 不使已保存类型锚点失效

函数或类在 builtin import 之前创建并保存 `builtin.Any` / `builtin.Int` 等类型锚点时，后续 builtin import MUST NOT 替换 builtin 模块或其内容对象；import 后解析到的类型 MUST 与创建时保存的类型保持同一对象身份，后续调用 MUST 成功。

#### Scenario: 先定义函数后从 builtin 导入

- **WHEN** 顶层函数先定义并引用某个 builtin 类型（或使用 `Any` 作为返回约束），随后执行 `from builtin import Int`，再调用该函数
- **THEN** 函数使用创建时保存的同一 builtin/类型锚点完成调用，不因 import 出现类型身份不匹配

### Requirement: 损坏的 builtin 锚点不得触发第二实例

运行期上下文已有非空 builtin 锚点但该值不是合法 builtin 模块时，根模块 `builtin` import MUST 失败并报告运行期错误；MUST NOT 通过创建新模块来替换或绕过该锚点。

#### Scenario: 锚点不是合法模块

- **WHEN** 运行期上下文的 builtin 锚点被设置为非 module 对象，然后执行 `import builtin`
- **THEN** 该 import 产生运行期错误，且不创建、不初始化新的 builtin 模块

### Requirement: builtin 身份约束不改变既有模块与构建语义

builtin 单实例约束 MUST 只适用于根模块名 `builtin`；普通用户模块的 import、缓存与初始化行为、模块 closure 环境稳定性、`const` 绑定以及原生/JIT 运行语义 MUST 保持不变。

#### Scenario: 用户模块缓存保持既有语义

- **WHEN** 同一运行期上下文多次 import 一个普通用户模块
- **THEN** 仍按既有模块缓存语义只初始化一次并复用同一模块实例，builtin 规则不改变其结果

#### Scenario: 构建与 JIT 执行一致

- **WHEN** 同一包含 builtin import 的程序分别由 `biu build` 产物和 `biu run` 执行
- **THEN** 两者都解析到当前运行上下文的 builtin 单实例并产生一致的运行结果
