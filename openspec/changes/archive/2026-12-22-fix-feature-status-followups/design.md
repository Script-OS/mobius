# Design

## Context

动机见 `proposal.md`；行为契约见本变更的四个 delta spec。当前实现有以下约束：

- `Self` 表达式在 `src/biuc/mlir_exp.hpp` 的 `irLowerSelf` 中直接调用 `biu_self_type_var`，始终生成无名 `type_var`。函数对象已经携带 `self` / `self_type` 槽，参数、返回和成员约束也已有基于 `biu_func_obj_self_source` 与 `biu_self_type_of` 的运行期解析；方法体中的表达式求值没有使用这套上下文。
- 生成用户函数体时 `IrGenState::inDefBody` 为真；但嵌套 `def` 的约束表达式会使用**外层函数体状态**求值。若是简单地在用户函数体中解析所有 `Self`，嵌套函数声明中的 `Self` 会错误地继承外层方法的类型上下文。
- `biu_compare`（`src/biu_rt/ops.c`）当前先拒绝 NULL 操作数，再通过 `biu_call_op` 分派 `Compare`。`biu_call_op` 对“没有匹配实现”和“实现执行失败”都只表现为错误，无法在调用后安全区分；运算符匹配逻辑位于 `src/biu_rt/type_sys.c`。
- `Dict` 运行期已经从实例 `type_spec` 读取 `Key` / `Value`，也存在 `dict_value_type_ok`；key 路径目前只调用 `dict_key_hashable`。公开 key 入口包括 `insert` / `put` / `remove` / `has` 和 Index ref 构造。
- 函数类型字面量由 `biu_func_type_new` 构造，参数名槽为 NULL；零参数 `def` 的 `arg_desc` 为 NULL，而零参数函数类型字面量的参数表是空元组。`biu_func_desc_is_type` 当前要求参数名逐项相等，并把 NULL 参数表与非 NULL 空参数表视为不等。

## Goals / Non-Goals

**Goals:**

- 方法体（实例方法、`__init__`、类方法、`@op` 实现）中的 `Self` 表达式和依赖它的类型约束解析为当前原始 class；普通函数与无自身 Self 上下文的嵌套函数保持占位符。
- `==` / `!=` 在没有可匹配 `Compare` 或操作数为 `None` 时按对象身份判定；已有 `Compare` 的优先级和错误传播不变；排序比较不回退。
- `Dict` 的 `Key` 类型实参参与所有接受 key 的操作，并在 Hashable 校验之前检查。
- 函数类型兼容在目标函数类型无参数名时不比较参数名；零参数函数与零参数函数类型等价。
- 测试、`docs/`、语言参考和 feature-status 同步反映新行为。

**Non-Goals:**

- 不增加容器或用户类的深度/结构相等；不新增 `Hash`，不改变 `Bool` 作为容器键的限制。
- 不把 `Self` 改造成可捕获、可遮蔽的普通变量；嵌套函数不继承外层方法的 Self 上下文，方法默认值表达式、类/函数声明点约束、模块初始化和类预填充的 `Self` 占位符语义不在本次方法体解析范围内。
- 不改变小写 `self`、接口方法签名的具名参数匹配规则，也不改变 `List` / `Set` 的元素类型检查或 `Dict` / `Set` 既有的 Compare/identity 键查找协议。
- 不改变类型系统对象布局、调用协议 ABI、函数类型对象布局或现有语法。

## Decisions

### 1. 方法体 Self 通过运行期函数对象上下文解析

在 `ops` 增加 `biu_self_type_value(ctx, callee)` 原语，接收当前 callee：若 callee 是函数对象且 `biu_func_obj_self_source(callee)` 给出 `self` / `self_type`，则用 `biu_self_type_of` 得到当前原始 class 并返回；否则返回 `biu_self_type_var` 创建的无名 `type_var` 占位符。结构查询使用不会对非函数 callee 报错的 helper（不使用会对非函数参数置错的 `biu_callee_self_context`，因为模块初始化、预填充等生成上下文会传入非函数 callee）。

代码生成在 `IrGenState` 增加“当前是否允许把 `Self` 解析为运行期当前类型”的标志，默认 false；只在用户 `def` 函数体状态设为 true。`irLowerSelf` 在允许时调用新原语，否则继续调用 `biu_self_type_var`。这样：

- 方法体直接使用 `Self`、`let x: Self`、`x is Self`、`Box{Self}` 等表达式都得到当前原始 class（泛型特化类按既有 `biu_self_type_of` 规则取原始 class）。
- 普通函数体虽然允许解析，但其函数对象没有 `self` / `self_type`，原语自动回退为占位符。
- 函数/方法声明点的参数、返回、类型参数约束在定义点求值，必须保存占位符而非当场解析。`irGenerateDef` 在定义点装配期间临时关闭该标志；嵌套 `def` 的约束使用外层函数体状态求值时也会被关闭。类/接口/枚举等嵌套类型定义的声明点表达式采用同样的关闭/恢复边界，避免外层方法的 `Self` 泄漏到成员或接口约束中。
- 默认值 thunk、类预填充、模块初始化和宏入口没有用户函数体状态，继续产生占位符；嵌套函数体拥有自己的状态，但函数对象没有 Self 上下文，最终仍得到占位符。

备选方案：在函数入口把 `Self` 物化为隐藏局部变量并让闭包捕获。该方案需要改词法绑定、遮蔽与捕获分析，并会让嵌套函数自然捕获外层类，违背本次确定的嵌套函数边界；不采用。只在约束检查点解析也不是好选择，因为 `Self` 作为独立值、类型实参和 `is` 右操作数会出现不一致语义。

### 2. Compare 可用性与身份回退分离

在 `type_sys` 把“查找匹配的运算符实现”和“实际调用实现”拆开，提供无副作用查询 `biu_op_has_impl`：返回是否找到匹配实现，并对畸形 `__op_table` 等结构错误保留置错；无匹配不置错。`biu_call_op_at_impl` 复用同一查找逻辑，保证查询与实际分派不会出现匹配条件漂移。

`biu_compare` 对 `==` / `!=` 采用以下顺序：

1. 操作数已经解包透明接口视图；
2. 任一操作数为 `None` 时直接按身份得出 Bool（两者均 `None` 为相等，否则不等）；
3. 否则查询 `Compare`：无匹配实现则按两侧已解包指针的身份得出 Bool；有匹配实现则走既有 `biu_call_op` 调用；
4. 查询报告结构错误、或已匹配的 `Compare` 调用出错时直接传播错误，不进入身份回退。

排序比较（`<`、`<=`、`>`、`>=`）保持现有路径，仍拒绝 `None` 或无匹配 `Compare` 的情况。选择该方案是因为 `biu_call_op` 的错误状态是粘性的，不能在失败后可靠判断是“没有实现”还是“实现本身失败”；把回退放在 `biu_compare` 也不会改变容器键使用的独立 Compare/identity 查找协议。`None` 被定义为身份可判定的值，因此 `None == None` 为真；`None` 与带回退前 Compare 语义的数值类型比较不会调用该类型的 `Compare`。

### 3. 函数类型兼容按目标侧无参数名放宽

修改 `biu_func_desc_is_type` 时只影响函数描述对象之间的兼容判定：

- 把缺失参数表视为空参数表，统一零参数签名的表示；非空但畸形的参数表仍视为不兼容/错误。
- 当目标/期望侧（`is` 右操作数或约束类型，即比较的 `base`）的参数名槽为 NULL 时，不比较该位置的参数名，参数按位置对应；目标侧有参数名时继续要求名称一致。
- 参数数量、双方无默认值、参数约束逆变、返回约束协变不变；接口实例方法签名的独立完整签名比较继续要求参数名按序一致，不通过本次修改放宽。

不在 `biu_func_new` 或 `biu_func_type_new` 中统一参数表表示，因为那会改变调用装配、布局以及既有测试对零参数表的观察；统一只发生在兼容比较层。也不把“忽略参数名”扩展到所有函数描述比较，避免削弱具名函数描述之间的既有约束。

### 4. Dict Key 类型检查放在 key 类型检查 helper 中

新增与 `dict_value_type_ok` 对称的 `dict_key_type_ok`，使用现有 `dict_param_types` 取得实例 `Key` 类型后用 `biu_obj_is_type` 检查。调用点覆盖 `biu_dict_insert`、`biu_dict_put`、`biu_dict_remove`、`biu_dict_has` 和 `biu_dict_index`（Index ref 构造）；Index setter 经 `biu_dict_put` 再次经过同一 helper。检查顺序统一为 Key 类型 → Hashable →（需要时）Value 类型。

不把 `Key` 类型放进类级方法参数约束，因为内建方法原型在类定义期生成，`Key` 是每个 `Dict{Key, Value}` 实例的 type_spec 实参，无法在原型中固定；与 `List` / `Set` 一样在内建 native 中做运行期检查。`Key` 为 `Any` 时自然通过，`find(value)` 接收 value 而不接收 key，不新增 Key 类型检查。

## Risks / Trade-offs

- [方法体 `Self` 现在解析为 class 会改变既有可观察结果] → 在语言参考和 feature-status 中明确标注行为变化，新增方法体与本地约束测试，并保持小写 `self` 和声明点约束的原有语义。
- [`Self` 解析泄漏到嵌套函数声明或嵌套类型约束] → `resolveSelfExpr` 默认 false，只在用户函数体设置 true，并在 def/class/interface/enum 的定义点求值期间关闭；增加嵌套函数声明与普通函数的回归测试。
- [Compare 可用性查询与真实分派不一致时可能错误回退] → 把匹配阶段抽成单一 helper，让 `biu_call_op` 与查询共用；覆盖左右表反射、畸形表、匹配但执行失败以及 `None` 的用例。
- [身份回退会吞掉 `Compare` 实现错误] → 只在无匹配或操作数为 `None` 时回退；匹配后调用出错直接传播；无匹配查询不置错。
- [函数类型跳过参数名检查可能接受过宽的签名] → 仅当目标侧无参数名时跳过，并保留数量、默认值、逆变/协变与具名目标侧的检查；接口方法签名规则单独验证不回归。
- [Dict key 类型检查改变错误优先级或拒绝先前可接受的 key] → 在 feature-status 和语言参考中说明；统一先检查 Key 类型再检查 Hashable；对所有 key 入口和 `Dict{Any, ...}` 加测试。
- [Container Compare/identity 查找协议与新 `==` 语义不一致] → 本次明确只改语言 `==` / `!=`，不改变容器键协议，并在设计文档、规范和测试中固定这一边界。

## Migration Plan

没有持久化数据或运行时格式迁移。行为变化会在一次实现中完成：先增加运行期原语、查询 helper 和类型检查，再更新代码生成与测试，最后同步 `docs/`、语言参考和 feature-status。用户代码若依赖旧的 `Self` 占位符、无 Compare 时抛错、函数类型判定失败或 `Dict` 接受错误 Key 类型，需要按新语义审计；接口方法签名、小写 `self`、容器键查找和既有类型特化规则不需要迁移。
