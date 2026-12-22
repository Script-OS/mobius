# Proposal

## Why

Mobius 目前没有通用的类型转换入口：用户只能手写 `to_x()` 之类的普通方法，转换无法按目标类型统一表达、也无法像其它运算符一样通过 `@op` 声明与分派。`builtin.Operator` 的运算符都按**操作数类型**选实现，而类型转换天然需要按**目标类型**选实现，现有 `__op_table` 分派链路无法直接表达这种需求。

## What Changes

- `builtin.Operator` 新增运算符成员 `Convert`（**尾部追加**：符号表位置 22、`__op_table` 索引 16、`arity = 1`）；与 `Hash` 一样，`commonExp` 中**没有**词形 / 优先级 / AST 节点，只能经运行期入口显式分派。
- 新增 `@op(Operator.Convert)` 重载声明：只能写在**源类型**的类体中，恰好 1 个参数且约束为 `Self`（被转换对象）；**声明的返回类型即目标类型**。注册时把返回类型写入该类的 `__op_table[Convert]` 条目，作为分派键。
- 新增运行期入口 `biu_call_convert(ctx, obj, targetType)`：在 `obj` 所属类的 `__op_table[Convert]` 中按**精确目标类型**匹配实现，以类方法调用执行，并把 `obj` 作为唯一位置实参；无匹配 → 运行期错误。**不做隐式恒等转换**——即使 `obj` 已是目标类型，也必须存在显式 Convert 重载。
- `builtin` 模块新增函数 `convert(obj, type)`（新的导出变量，默认可见）：校验 `type` 是具体类型对象后调用 `biu_call_convert`，返回转换结果。
- 既有分派入口 `biu_call_op_at` / `biu_call_op` **不得**分派 `Convert`（没有目标类型参数）；`Convert` 的唯一求值入口是 `biu_call_convert` / `builtin.convert`。
- `builtin.Int` 不为 `Convert` 提供实现（本轮只建立协议，不定义任何具体转换）；其 `__op_table` 仍只有既有 14 项。
- 同步更新运算符编号契约（`op_enum.h`）、前端运算符名表（`op.hpp`）、运行时索引表 / 注册 / 校验（`type_sys.*`）、builtin 导出变量与公开名字表（`builtin_var_enum.h` / `builtin.c` / `import.hpp`）、相关文档与测试。

## Capabilities

### New Capabilities

- `type-conversion`: 以 `builtin.Operator.Convert` + `@op` 重载 + `builtin.convert(obj, type)` 表达的类型转换协议——声明位置、目标类型匹配、分派与求值、无隐式回退的错误语义。

### Modified Capabilities

<!-- 无：既有 builtin-int 能力的行为契约不变（Int 不新增 Convert 实现）。 -->

## Impact

- **代码**：`src/biu_rt/op_enum.h`（枚举 / 两套编号 / static_assert）、`src/biu_rt/type_sys.h/.c`（索引表、`biu_op_impl_add`、`biu_op_table_check`、新增 `biu_call_convert`）、`src/biu_rt/builtin.c`（`Convert` 符号 + `convert` 函数对象与原生包装）、`src/biu_rt/builtin_var_enum.h`（导出变量 20 → 21）、`src/biuc/op.hpp`（名字 / arity 表）、`src/biuc/import.hpp`（builtin 公开名字表）、必要的 class / decorator 校验注释。
- **行为**：`builtin.Operator` 从 22 个成员增加到 23，`__op_table` 从 16 槽增加到 17 槽；`builtin` 从 20 个导出变量增加到 21（尾部追加，既有下标保持不变）。此前不存在的 `Convert` 运算符 / `convert` 函数现在可用；`builtin.Int` 及其它既有运算符的行为不变。
- **测试**：`test/type_sys_test.cpp`（索引表 / 表校验 / `biu_call_convert`）、`test/builtin_test.cpp`（Convert 符号、convert 变量与函数形状）、`test/ops_test.cpp` / `test/class_runtime_test.cpp`（`@op(Convert)` 注册与分派）、`test/exp_lowering_test.cpp`（位置数量 / 符号表）、新增 convert 端到端用例与示例；既有计数断言同步。
- **依赖**：无新增第三方依赖。
- **非目标**：隐式转换 / 自动强制转换、转换链、转换缓存、`commonExp` 转换语法、按可赋值性（非精确类型）匹配目标、`builtin.Int` / 其它内置类型的具体 Convert 实现、`__op_table` 对子类的 MRO 合并。
