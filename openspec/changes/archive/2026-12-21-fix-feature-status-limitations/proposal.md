# Proposal

## Why

Mobius 0.1.0 的语言参考附录 `feature-status` 列出了一批用户可见的语言限制。用户已选定其中 11 组进行修复：泛型类型参数的声明内作用域、方法 `self` 绑定、空类 `pass`、接口成员写权限、枚举项访问、成员访问的 `ref`、表达式级异常检查、`Bool` 的 `not` 特判、模块成员公开规则、包根可选实现文件，以及 `await` 作为二元右操作数的解析。这些限制分散在编译器前端、运行期对象模型、模块/入口解析和文档中；若继续以零散补丁处理，实现、测试与语言参考会继续对同一构造给出不同答案。

本 change 在上一项 `fix-language-reference-findings` 已归档、相关 capability 已进入主 specs 的基础上，为这批限制建立明确的规格增量，再据此修改实现、测试和语言参考。

## What Changes

- **泛型类型参数作用域**：`def` / `class` 声明的类型参数 MUST 在声明的值参数约束、返回约束、类成员约束和函数/类体内作为类型名或运行期类型值可用；特化调用和实例化 MUST 解析为该次特化对应的实际类型。嵌套函数和类方法 MUST 能使用其外层泛型声明的类型参数，同时保持现有类型参数默认值、尾部省略和显式特化规则。
- **`self` 关键字**：`self` 成为保留关键字和有值表达式。在任意用户 `def` 函数体中，它读取当前函数对象自身的 `self` 槽：实例方法与 `__init__` 为当前实例；`@classmethod`、`@op` 实现、普通函数和嵌套函数为该函数自己的空槽值 `None`。嵌套函数不从外层方法捕获实例；`Self` 类型占位符保持原义。
- **空类体**：`pass` MUST 可出现在类体中并作为无操作忽略，使只有 `pass` 的类体合法；类体不再因缺少成员而无法表达。
- **接口成员写权限**：当值处于接口类型约束上下文（接口类型的变量、参数、字段、返回值等）时，源级成员写入 MUST 先按该接口成员的 `let` / `const` 标记检查；接口声明为只读的成员 MUST 拒绝写入。直接按具体类的访问仍按类成员规则处理，接口读取与其他操作保持透明。
- **枚举项访问**：枚举对象 MUST 支持 `E.A` 形式的成员访问，返回名字为 `A` 的枚举项符号；未知项和写入请求 MUST 按运行期错误处理，`__name` / `__symbols` 等既有元字段保持可用。
- **成员访问的 `ref`**：单参数 `ref(a.b)` MUST 被接受并产生一个对成员 `a.b` 的引用：getter 读取成员，setter 按普通成员写入规则写回；对只读成员、接口只读成员和类型不匹配的写入 MUST 拒绝。成员引用保持现有 `ref` 表达式位置和 ref 对象语义，不新增解引用语法。
- **表达式级异常检查**：表达式求值中每个可能设置异常的运行期操作之后、任何后续求值或副作用之前，MUST 检查待处理异常并立即转到最近的 try 处理链或函数异常出口。失败操作之前已经产生的副作用 MUST 保留，不回滚；失败操作之后的参数、运算符和调用 MUST NOT 继续执行。
- **`Bool` 的 `not` 特判**：`not` 对 `builtin.Bool.True` / `False` 直接产生相反的 Bool 符号，不依赖类的 `LogicNot` 重载表；其他值（包括其他内建类型）的 `not` 行为保持现状，类实现的 `LogicNot` 仍可用。`Bool` 的六种比较和 Hash 不在本次范围内。
- **模块公开名规则**：模块中所有不以 `_` 开头的模块级成员（`let` / `const`、`def`、`class`、`interface`、`enum` 以及导入绑定）MUST 自动成为公开名；下划线开头的成员 MUST 保持非公开。`from ... import` 的编译期校验 MUST 使用这一公开名集合。
- **包根可选实现文件**：包根 module MAY 拥有可选实现文件 `<package 根目录>/<package.yaml 的 name>.biu`。实现文件存在时，包根 module MUST 作为可初始化、可导入、可提供公开名并可作为构建/运行入口的模块；实现文件不存在时，包根 module MUST 保持容器语义、空公开名，且不能作为入口。CLI 入口解析和包目录默认输出命名 MUST 遵循该文件名。
- **`await` 右操作数解析**：`a + await b` MUST 解析为 `a + (await b)`；`await a + b` MUST 继续解析为 `await (a + b)`。`await` 的运行期语义仍未实现，求值 MUST 保持当前编译期报错。
- **BREAKING**：`self` 成为保留关键字后，当前把 `self` 当作参数名、局部变量名、成员名或普通标识符的源码将不再合法，需要更名。
- **BREAKING**：异常处理从语句边界改为表达式失败点立即转交；依赖失败后子表达式继续求值或其后续副作用的错误路径代码/测试会观察到不同行为，失败点之前的副作用仍保留。
- **BREAKING**：接口约束上下文中对接口 `const` 成员的写入现在被拒绝，原本按具体类规则可写的路径可能改变。
- **BREAKING**：包根实现文件使用 `<package.yaml name>.biu`；包名与目录名不同且原先依赖 `<dir>/<dir>.biu` 的包需要调整入口实现文件。
- **BREAKING（公开面）**：所有非 `_` 开头的模块成员成为公开名；依赖这些模块级名字保持不可导入的代码应改为 `_` 前缀。
- 范围不包含本次清单之外的限制：不实现 `Bool` 比较/Hash、`not` 对其他内建类型的支持、接口继承/默认方法/类型参数、`async`/`await` 运行语义、`await` 之外的前缀运算符嵌套、嵌套 `ref`、用户定义导出语法、其他导入形式或完整 MRO。也不恢复上一 change 已修复行为的旧限制。

## Capabilities

### New Capabilities

- `generic-type-parameters`: 泛型声明内类型参数的作用域与运行期解析，覆盖函数体、约束、类成员和嵌套函数。
- `self-keyword`: `self` 保留字、函数对象 `self` 槽读取及实例方法/类方法/普通函数/嵌套函数中的值语义。
- `class-body-pass`: 类体中 `pass` 作为无操作语句以及仅含 `pass` 的空类。
- `interface-member-writes`: 接口约束上下文中的成员写入与 `let` / `const` 标记检查。
- `enum-item-access`: 枚举对象通过 `E.A` 访问枚举项符号。
- `member-references`: `ref(a.b)` 的成员引用构造及 getter/setter 行为。
- `builtin-bool`: `builtin.Bool` 的逻辑非特判行为。
- `await-expression`: `await` 表达式的解析位置与低优先级关联规则。

### Modified Capabilities

- `exception-handling`: 将异常检查从语句边界改为表达式求值中的失败点检查，并定义失败前副作用保留和失败后立即转交处理链。
- `module-public-imports`: 模块公开名扩展为所有非下划线模块成员；包根 module 的实现文件改为可选并定义其公开名、导入、初始化与入口语义。
- `build-output`: 包目录默认输出命名和入口实现文件规则改用 `<package name>.biu`，允许有实现的包根目录作为 `biu build` 入口。
- `interface-method-signatures`: 属性只读性说明移交给新的接口成员写入能力，避免与“仅按类型判定”的能力边界混淆。

## Impact

- 编译器前端与代码生成：`src/biuc/compile.hpp`、`src/biuc/exp.hpp`、`src/biuc/parser.cpp`、`src/biuc/def.hpp`、`src/biuc/class.hpp`、`src/biuc/var.hpp`、`src/biuc/enum.hpp`、`src/biuc/interface.hpp`、`src/biuc/ref.hpp`、`src/biuc/mlir_exp.hpp`、`src/biuc/mlir_gen.hpp`、`src/biuc/mlir_util.hpp`、`src/biuc/import.hpp`、`src/biuc/package.cpp`、`src/biuc/entry_resolution.cpp` 及 CLI 调用点。
- 运行期：`src/biu_rt/ops.c`、`src/biu_rt/ops.h`、`src/biu_rt/type_sys.c`、`src/biu_rt/type_sys.h`、`src/biu_rt/call.c`、`src/biu_rt/call.h`、`src/biu_rt/exception.c`、`src/biu_rt/exception.h`、`src/biu_rt/builtin.c`、模块缓存与 import 链、接口/iface 与 ref 相关对象布局。
- 规格与文档：新增 8 个 capability，更新 4 个既有 capability；同步修改 `docs/grammar/*`、`docs/module.md`、`docs/compile.md`、`docs/runtime/*`、`docs/builtin.md`、`docs/cli.md` 等实现文档，以及 `language-reference/` 的表达式、类、接口、枚举、模块、异常、内建类型、关键字和实现状态附录。
- 测试：新增或调整语法、语义、MLIR 结构、JIT 运行、运行期 C 契约和 CLI 入口/包解析回归测试，覆盖上述 11 组的正例、负例与旧行为迁移。
- 风险：表达式级异常检查需要对表达式降低器做控制流重构；接口写入检查需要为接口约束值保留接口上下文并对现有运行期值操作做透明化；泛型类型参数需要贯通函数/类特化上下文。三者都需要分阶段实现和回归验证，不引入新外部依赖。
