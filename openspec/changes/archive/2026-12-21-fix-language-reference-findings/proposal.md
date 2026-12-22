# Proposal

## Why

编写语言参考时，验证发现五类 Mobius 0.1.0 行为与既有规格或已写入文档的语义不一致。这些问题会使用户无法可靠依赖异常清理、定义装饰器、接口方法、`from` 导入诊断和类型特化：

- 异常传播进入 `finally` 时只执行其第一条语句，违反现有 `exception-handling` 规格；
- 类定义装饰器以及 `@classmethod` 叠加普通装饰器会在运行期失败，而文档说明它们是受支持的形式；
- 接口方法只保留返回约束，具体返回类型和参数签名不能参与结构判定；
- 从包根或无实现文件的目录 module 做 `from ... import` 在编译期跳过公开名校验，直到运行期才失败；
- 类型特化按对象身份判定，导致分别书写的 `List{Int}` 与 `List{Int}()` 约束不能相互匹配。

这些问题已作为“已知限制”写入语言参考。若保持现状，用户无法区分规格缺陷与有意限制；若只在代码修复而不更新规格，测试和文档会继续固化错误行为。因此在继续扩展 0.1.0 语言能力前，先修复这些语义缺口并更新相关规格、实现文档和语言参考。

## What Changes

- **异常清理**：`finally` 进入时保存待处理异常及相关 trace，并以空异常状态执行完整 `finally` 体；`finally` 正常完成时恢复原异常，`finally` 内新异常、`return`、`break`、`continue` 则覆盖原异常或原控制器路径。
- **定义装饰器**：使 `class` 定义成为可正常装饰的定义；使类体成员 `def` 在带 `@classmethod` 标记时仍能正确组合普通装饰器，并保持类方法落点、`Self` 上下文和只读绑定语义；同时修正装饰器临时槽的峰值与帧容量规划，使其覆盖 class 定义、类体成员和实例成员预填充函数中的装饰链。
- **接口方法签名**：接口方法保存完整参数签名（参数名、顺序与约束）和返回约束；`is` 与类型约束按函数签名的参数逆变、返回协变规则判定实例方法，不再把返回约束当作函数值本身检查。
- **模块公开名导入诊断**：无实现文件的目录 module（包括包根 module）具有明确但为空的公开名表；`from <module> import <name>` 必须在编译期失败并给出确定性诊断，不得延迟到运行期。
- **类型特化等价**：类型特化的类型关系改为结构等价：原始描述对象相同且逐层类型实参等价的 type_spec 视为同一类型；该等价关系递归适用于嵌套特化，并用于类型约束、`is`、精确目标类型匹配等既有类型相等路径。类对象仍保持身份语义。
- **BREAKING**：接口方法匹配的新签名检查会拒绝当前仅靠 `Any` 返回约束通过的、参数签名不匹配的实现。
- **BREAKING**：结构等价的类型特化将在约束、`is` 和 `convert` 目标匹配中互认，不再要求同一 type_spec 对象。
- **BREAKING**：从包根/无实现目录 module 做 `from` 变量导入将从“编译通过、运行期失败”变为编译期错误。
- 同步更新 `exception-handling`、`type-specialization-defaults`、`type-conversion` 的规格，以及 `docs/` 中的实现文档和 `language-reference/` 中描述这些限制的正文与状态附录。

范围不包含上述五项之外的语言参考已知限制：不实现 `await`/范围/多下标/具名类型实参、宏渲染、枚举项点访问、`Bool` 的 `not`/比较、通用类型参数作为类型名、函数类型字面量的完整 `is` 兼容、通用导出语法、接口继承/默认方法/类型参数，也不调整类 MRO 或 `Self` 的一般设计。

## Capabilities

### New Capabilities

- `decorators`: 定义装饰器（`def`、`class`、`enum`、`interface`）的求值、应用与绑定语义，包括类定义装饰和类方法标记与普通装饰器的组合。
- `interface-method-signatures`: 接口方法签名的保存、实例方法匹配及接口结构判定。
- `module-public-imports`: 目录/包根 module 的公开名表以及 `from ... import` 的编译期校验。
- `type-specialization-equivalence`: 类型特化对象的结构等价规则及其在类型约束、`is`、精确目标类型匹配中的使用。

### Modified Capabilities

- `exception-handling`: 明确 `finally` 执行期间的异常保存/恢复、覆盖顺序和与异常粘性规则的边界。
- `type-specialization-defaults`: 明确显式实参的层数/顺序/参数校验保持不变，将特化之间的类型等价交由新能力定义。
- `type-conversion`: 明确目标类型匹配把结构等价的类型特化视为同一目标类型。

## Impact

- 编译器与运行期：`src/biuc/mlir_gen.hpp`、`src/biuc/mlir_util.hpp`、`src/biuc/decorator.hpp`、`src/biuc/interface.hpp`、`src/biuc/compile_manager.cpp`、`src/biuc/compile_manager.hpp`、`src/biuc/import.hpp`、`src/biuc/compile.hpp`、`src/biu_rt/exception.c`、`src/biu_rt/exception.h`、`src/biu_rt/call.h`、`src/biu_rt/type_sys.c`、`src/biu_rt/type_sys.h`、`src/biu_rt/ops.c`、`src/biu_rt/ops.h` 以及内建接口构造路径。
- 运行期对象模型：接口描述对象需要额外保存方法签名元数据；异常清理需要新的受控保存/恢复路径；类型特化需要递归结构等价判定。对已编译产物和宿主 ABI 的内部表示可能发生变化。
- 测试：新增异常清理、类/类方法装饰器、接口方法签名、目录 module 导入编译期诊断和类型特化等价的编译期/JIT/运行期回归测试，并调整依赖旧“按对象身份”行为的类型相关测试。
- 文档与规格：更新上述能力规格、`docs/grammar/*`、`docs/type_sys.md`、`docs/compile.md` 等实现文档，以及 `language-reference/` 中错误处理、函数、类、接口与枚举、模块与包、类型和内建类型章节和实现状态附录。
- 依赖：不引入新依赖；仅使用现有 C++/MLIR 与测试框架。
