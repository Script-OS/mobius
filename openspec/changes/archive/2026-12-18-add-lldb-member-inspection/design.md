# Design

## Context

阶段 2 的 `add-lldb-variable-inspection` 已提供 `biu build -g` 的调试 metadata、帧/closure 的只读读取口和 LLDB 插件 `biu vars` / `biu print` / `biu frames`；本 change 只在其上增加 class 实例成员读取。阶段 2 change 尚未归档，但工作区已有其运行时 ABI 与插件实现，因此后续任务以该实现为前置条件。

实例成员在运行期已有完整数据：

- class 对象 `body[3]` 是合并后的实例成员索引表（偶数长度 tuple，`[name, typeConstraint]` 重复；基类按 mixin 顺序合并，同名项由派生类覆盖）；
- 实例 `body[k]` 对应索引表第 k 项的值（可能是带 field tag 的槽）；
- 实例的 `type` 指向 class 或类型特化对象，`biu_class_of(instance->type)` 可解析到原始 class；
- `body[7]` 的类成员索引表属于类方法/嵌套类型，不属于实例成员，本 change 不读取。

当前缺少的是把实例值连接到 class 索引表的只读调试 API，以及插件命令。插件现有代码通过 `var_desc` 读取词法变量，但还没有取得变量原始值指针和枚举成员的能力。

## Goals / Non-Goals

**Goals:**

- 在 `debug.h/.c` 增加只读、零 GC 分配的实例数据成员读取 ABI。
- 插件新增 `biu members <name>`，并扩展 `biu print <name>.<member>`。
- 支持普通 class 实例、mixin/继承合并后的字段，以及 `None` 约束字段的识别。
- 为运行时和 LLDB 集成测试覆盖字段、排除方法、继承、错误路径及无副作用。

**Non-Goals:**

- 不读取实例方法、隐式 `__init__`、class 对象上的类成员（classmethod / 嵌套类型）或 module 成员。
- 不支持多级成员路径（`p.child.x`）、任意表达式求值、成员赋值或方法调用。
- 不新增编译期 metadata，不改变 class/实例内存布局或默认构建产物。
- 不对泛型/类型特化实例的成员约束做完整类型实参消解；类型列按成员索引表中的运行期约束显示。

## Decisions

### 1. 从运行期 class 成员索引表读取成员，不新增编译期 metadata

成员名、类型约束和槽位都在运行期 class 对象中。插件只需要取得实例值指针，再通过 class 索引表定位字段；因此无需让编译器输出 class 成员清单，也不改变现有 metadata schema。用户 class 的定义与 mixin 合并走同一运行期路径；内建 class 实例（`builtin.Int` / `builtin.Str` 等）只暴露内部槽位，不作为成员视图入口。

备选方案：把每个 class 的字段表写入调试 metadata。会重复运行期已有数据，并需要额外维护 class 与运行期对象的对应关系；本 change 不采用。

### 2. 数据成员判定方法

读取口只暴露**实例数据成员**。对一个普通实例：

1. 实例必须是普通用户 class 实例（`GC_TYPE_OBJECT`、`extendType == 0`）；通过 `biu_class_of(instance->type)` 找到 class，class 名不以 `builtin.` 开头，并拥有合法的合并实例成员索引表。
2. 遍历合并后的索引表；类型约束非空（包括约束为 `Any`）的项是字段。
3. 类型约束为空时，只有槽值为空且名字不是 `"__init__"` 的项是 `None` 类型字段；槽值非空的方法项和隐式空 `__init__` 都排除。该方法不需要识别函数对象：普通方法填充后槽值非空，而未定义 `__init__` 的占位槽为空且名字固定。
4. 枚举顺序遵循合并成员索引表顺序；按名读取只匹配保留下来的数据成员。

这一规则不依赖编译器 metadata，并能覆盖 `let x: None`。`let`/`const` 的类型约束在语法上必写，因此字段通常有非空约束；空约束字段只能承载 `None`，所以“空约束 + 空槽值”足以判定 `None` 字段。

备选方案：把所有实例成员（含方法）都列入 `biu members`。实现最简单，但会把 `__init__` 和方法混入“成员变量”输出，偏离本 change 目标；本 change 选择数据成员过滤。

### 3. 只读运行时 ABI

在现有 `debug.h` 上追加（不改变已有函数）：

- `biu_debug_var_value_ptr(var_desc)`：返回归一化后的变量原始值指针，供插件取得实例对象；
- `biu_debug_member_supported(value)`：判断值是否为带合法实例成员表的普通 class 实例；
- `biu_debug_member_count(value)`：数据成员数；
- `biu_debug_member_name(value, index)` / `biu_debug_member_type(value, index)` / `biu_debug_member_value(value, index)`：字段名、约束文本、值文本。

按名读取（`biu print p.x`）由插件在读取口枚举的字段名中匹配；不额外引入 C 字符串查找函数，保持 ABI 面最小。

所有入口都只读、不分配 GC 对象、不修改 `ctx->exception`；类型/值格式化继续复用现有 `debug.c` 的静态缓冲与格式化助手。非法实例、非法索引或畸形成员表返回空/0，不崩溃。已有的 `debug.h` 符号和元数据字段不作修改。

备选方案：在插件里直接读取 `biu_object`、`biu_tuple` 和 class 成员表。可少写几个导出符号，但会把 GC tag、类型特化和布局细节复制到 Python，且难以保证读取无副作用；本 change 不采用。

### 4. 插件解析与命令语义

- `biu members <name>`：用现有 `biu print <name>` 的词法解析逻辑找到变量 `var_desc`，调用 `biu_debug_var_value_ptr`，再枚举数据成员；逐行输出 `name.member: type = value`。
- `biu print <name>`：无点号时保持原行为；有一个点号时拆成基变量与成员，基变量仍按现有作用域/closure 规则解析，成员只查数据成员，输出 `name.member: type = value`。
- 多个点号、空基变量/空成员、空白字符按明确用法/错误拒绝；成员不存在或值不是 class 实例时给出清晰错误。
- `biu vars`、`biu frames`、不带点的 `biu print` 以及错误语义不变。

插件只依赖现有 LLDB Python API 与导出的只读符号；不在目标进程内构造 `biu_bytes` 或调用语言层 `biu_get`，因此不产生 GC 分配或语言异常。

### 5. 值与类型格式化复用阶段 2 规则

成员值的显示与 `biu vars`/`biu print` 完全一致：`None`、任意精度 `builtin.Int`、转义字符串、其他值的类型/地址摘要；成员类型从 class 索引表约束经现有 type 文本助手渲染。成员值槽先经 `biu_slot_ptr` 归一化 field/GC 标签。

### 6. 验证与文档

- 运行时 C++ 测试：构造带字段、继承/mixin、方法、`None` 字段和不同类型值的 class 实例，验证成员枚举/按名读取/格式化、非法值和索引、无 GC 分配和异常保持。
- LLDB 集成测试：在 `.biu` 类实例上验证 `biu members p`、`biu print p.x`、方法/缺失成员/非实例/多级路径错误，以及现有 `biu vars`/`biu frames`/`biu print p` 回归。
- 更新 `docs/runtime/debug.md`、`docs/debugging.md`、`tools/lldb/README.md`、`docs/roadmap.md` 和项目概览中的测试/行数。

## Risks / Trade-offs

- **方法/字段分类依赖空约束 + 槽值是否为空**：当前 class 成员索引对方法写 NULL 约束，而字段约束必写；因此普通方法填充后槽值非空、`__init__` 占位为空、`None` 字段为空且名字非 `__init__`。若未来允许“无约束字段持有非 None 值”，会被当前规则误判为方法。缓解：测试覆盖 `None` 字段和 `let callback: Any = someFunc`；接口可在未来演进为显式成员种类标记。
- **类型特化实例的约束文本**：原始 class 成员索引中的约束可能保留 `TypeVar` 占位符，成员类型列不保证已代入类型实参。缓解：在文档和非目标中说明；值读取不受影响，后续可在 class 索引层补充填充约束。
- **方法被排除后用户仍可能尝试读取方法**：`biu print p.method` 会给出“找不到数据成员”类错误。缓解：命令帮助/文档明确成员命令只读数据成员；方法支持作为后续 change。
- **成员表/实例槽可能畸形**：运行时必须做边界和类型检查，返回空/不支持而不崩溃；现有调试口径要求无异常、无 GC 分配。
- **输出路径前缀与现有变量名规则**：成员路径是新增语法，但只支持一级，且基变量仍走既有查找；避免把点号当作任意表达式解析。

## Migration Plan

本 change 是只读增量，不改变编译器 metadata、默认构建、class 布局或既有命令，因此无需迁移。实现可独立回退：删除新增的调试 ABI 导出、插件成员命令与对应测试/文档即可；阶段 2 行为不受影响。

## Open Questions

无。
