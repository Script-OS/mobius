# Proposal

## Why

`language-reference/src/appendix/feature-status.md` 仍列出四条会直接影响日常代码的限制：

- 5.2 第 3 条：`Self` 只在参数/返回/成员等约束或运算符实现中按上下文解析，类方法体中的 `Self` 不能正确取值。
- 5.3 第 1 条：没有 `Compare` 的类型（`Bool`、`None`、`List`、`Dict`、`Set`、无运算符实现的用户类等）执行 `==`/`!=` 会直接报运行期错误，连同一对象也无法比较。
- 5.3 第 8 条：`Dict` 的 `Key` 类型实参不参与键的类型检查，与 `List`/`Set` 的类型实参行为不一致。
- 5.3 第 9 条：函数类型字面量没有参数名，但函数类型兼容判定仍要求参数名一致；零参数函数与 `{ -> T}` 的参数表表示也不一致，导致 `f is {Int -> Int}` 等判定不可靠。

这些限制会让调用者被迫绕开语言本身（用 `is` 代替判等、避免在类方法体中使用 `Self`、避免用函数类型做约束），也使 `Dict{Key, Value}` 的 `Key` 约束形同虚设。它们集中属于类型、值和运行期协议语义，适合作为一个聚焦的后续变更一起修正；这是已归档的 `fix-feature-status-limitations` 之后仍明确记录在 feature-status 中的剩余项。

## What Changes

- **方法体中的 `Self`**：在具有当前类型上下文的用户函数体中（实例方法、`__init__`、类方法、`@op` 实现），`Self` 表达式及其形成的类型约束解析为当前原始 class；普通函数和没有自身 `Self` 上下文的嵌套函数仍保持无名 `type_var` 占位符。小写 `self` 的读取语义不变。**BREAKING**：方法体中依赖 `Self` 为占位符值的行为会改变。
- **相等/不等身份回退**：`==` / `!=` 优先使用可匹配的 `Compare`；当没有可匹配的 `Compare` 实现（或操作数为 `None`）时，按解包透明接口视图后的对象身份严格判定同一对象。`None == None` 为真、不同对象为假；`Compare` 实现自身出错时仍传播错误，不吞掉错误后回退；`<` / `<=` / `>` / `>=` 仍要求 `Compare`。**BREAKING**：原来报运行期错误的判等现在返回 Bool。
- **`Dict` 的 `Key` 类型检查**：所有接受 key 的操作在 Hashable 校验前检查 key 是否满足 `Key` 类型实参，失败时置错且不修改 Dict；`Dict{Any, ...}` 仍接受任意 key 类型。`Value` 的既有检查、容器键的 Compare/identity 查找协议保持不变。**BREAKING**：原先能写入的错误 Key 类型现在会被拒绝。
- **函数类型兼容**：当期望的函数类型参数没有名字时，兼容判定不比较参数名，按位置对应参数；无参数表与空参数表视为等价的零参数签名。参数数量、无默认值、参数逆变、返回协变等规则不变，接口方法签名的具名参数匹配仍按既有规则处理。**BREAKING**：原先判假的函数类型 `is` / 约束现在可能判真。
- 同步更新运行期测试、JIT 测试、实现文档、语言参考和 feature-status 中的旧限制说明。

## Capabilities

### New Capabilities

- `equality-identity-fallback`: 定义 `==` / `!=` 在没有可匹配 `Compare` 时按对象身份判定，以及 `Compare` 优先、错误传播和排序比较不回退的边界。
- `function-type-compatibility`: 定义无名参数函数类型的参数名忽略规则和零参数函数描述的统一表示。

### Modified Capabilities

- `self-keyword`: 增加具有当前类型上下文的函数体中 `Self` 表达式及约束的解析行为。
- `builtin-dict`: 增加 `Dict` 的 `Key` 类型实参参与键类型检查的行为。

## Impact

- 运行期：`src/biu_rt/ops.c`、`src/biu_rt/type_sys.c` / `type_sys.h`、`src/biu_rt/dict.c`，包括判等回退、函数类型兼容、`Self` 值解析和 Dict key 类型检查。
- 代码生成：`src/biuc/mlir_exp.hpp` / `mlir_util.hpp` 需要为方法体 `Self` 表达式接入当前函数对象的上下文。
- 测试：`test/ops_test.cpp`、`test/type_sys_test.cpp`、`test/exp_lowering_test.cpp`、`test/jit_run_test.cpp`、`test/dict_test.cpp` 及相关的类行为测试。
- 文档：`docs/type_sys.md`、`docs/grammar/exp.md`、`docs/grammar/class.md`、`docs/runtime/runtime.md`、`docs/runtime/dict.md`、`language-reference/src/` 中类型、表达式、内建类型、类和 feature-status 章节。
- 无新增依赖、无 CLI 或持久化格式变化；小写 `self`、接口方法签名规则以及 `Set`/`List`/`Dict` 的既有 Compare/identity 查找协议保持原有语义。
