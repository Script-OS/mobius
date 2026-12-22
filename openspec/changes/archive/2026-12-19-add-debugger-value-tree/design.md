# Design

## Context

`add-debugger-service` 已经提供了 stop 内引用表、语言帧/作用域/变量查询和 `debug_children(value_reference)`，但子值读取只通过 user class 专用的 `biu_debug_member_*` 实现。运行时自己的新 ABI 使插件不需要理解 Python/LLDB 侧的真值布局，stop 生命周期和只读约定也已固定。

运行时已经具备可只读遍历的结构：List 的 `$impl` tuple 与 `$size`、Dict/Set 的保序 hash map、Str 的 UTF-8 `$impl`、内建 Iterator 的容器/位置槽、函数对象的描述对象/closure/self、closure tuple、class 对象的 mixin 表、type_spec 的 raw 类型与分层实参。缺口是统一的只读子值读取面和插件侧的统一展开，而不是引入新的语言语义。

`add-debugger-service` 尚未归档，因此 `debugger-service` 主 spec 尚不存在；本 change 的 spec delta 以该活动 change 的 delta 为直接基线。实施/归档顺序要求先归档 `add-debugger-service`，见 Migration Plan。

## Goals / Non-Goals

**Goals:**

- 用通用只读 ABI 统一 user class、容器、字符串、迭代器、函数/closure、class/type_spec 的子值读取。
- 让 `debug_children` 按值引用按需展开上述值，保持 stop 作用域、稳定顺序和递归展开。
- 让类型/值显示递归保留类型特化实参；保持异常安全、无 GC 分配、无用户代码执行。
- 保持旧 `biu_debug_member_*` 和现有类成员命令的 class-only 语义，同时让结构化服务提供更广的值树。

**Non-Goals:**

- 不新增 Mobius 表达式求值、Watch、变量写入、方法调用或容器元素求值。
- 不实现 VSCode/CodeLLDB 值面板、DAP 适配器或原生 Variables/Scopes 注入。
- 不把函数参数/返回签名、函数默认值、class 成员索引表等类型元数据伪装成值子值。
- 不引入完整 DWARF 变量/类型 DI，不修改语言布局或调试 metadata schema。
- 不暴露内部实现对象（如 hash map 本身、var_desc、frame、`$impl` 字段）作为用户可见数据。

## Decisions

### 1. 运行时提供统一值子值 API，插件不读取运行时内存布局

新增只读 ABI（具体声明放在 `src/biu_rt/debug.h`）：

```c
int biu_debug_value_has_children(biu_ptr value);
size_t biu_debug_value_child_count(biu_ptr value);
const char *biu_debug_value_child_name(biu_ptr value, size_t index);
const char *biu_debug_value_child_type(biu_ptr value, size_t index);
const char *biu_debug_value_child_value(biu_ptr value, size_t index);
biu_ptr biu_debug_value_child_value_ptr(biu_ptr value, size_t index);
```

- `has_children` 用于插件判断 `variablesReference`，尽量使用 O(1) 的长度/存在性检查；`child_count` 只在真正展开或需要计数的场景调用。
- 返回文本沿用现有 debug 静态缓冲约定；每个 child 查询独立使用 name/type/value 缓冲，调用方必须立即消费。
- `child_value_ptr` 只在子值对应真实运行时值时返回非 NULL；函数/class/type 的展示型元数据、字符串字符等合成分支返回 NULL，因而不会获得可继续展开的引用。
- 复用现有 `biu_debug_member_*` 作为 user class 子值路径；新增通用 API 是超集，不改变旧 ABI 的语义。
- 不在 Python 插件里读取 `biu_object`/`biu_tuple` 字段或解析 hash map/UTF-8 字节。若插件直接读布局，会把 GC/布局/类型特化内部细节变成调试 Python 的 ABI，并可能漏过运行期校验；集中到 C 运行时的只读读取面便于测试无 GC/异常约束。

### 2. 值分类与子值模型

通用 API 内部按运行时对象种类分派，子值顺序固定：

| 值种类 | 子值 |
|---|---|
| user class 实例 | 继续使用现有数据成员过滤/顺序；方法、隐式 `__init__` 和内置 class 内部槽不进入 |
| `builtin.List` | 按索引 `[0]`、`[1]`… 取 `$impl[0..$size)` 元素 |
| `builtin.Dict` | 按 hash map 插入顺序，每个条目展开为 `[i].key`、`[i].value` |
| `builtin.Set` | 按 hash map 插入顺序，元素名为 `[0]`、`[1]`… |
| `builtin.Str` | 按 Unicode scalar 解码，字符名为 `[0]`、`[1]`…；字符是展示型子值（type=`builtin.Str`，值带引号转义），没有子值引用 |
| 内建 Iterator | `container`（真实容器值）和 `position`（真实位置值，若有）；读取不推进、不写回 |
| 函数对象 | 定义点 `closure`（真实 closure 值，若有）和绑定的 `self`（真实值，若有） |
| closure | 每个有名字的 var_desc 绑定（真实 var_desc 值）和 `<parent>`（真实父 closure，若有） |
| class 对象 | 每个 mixin 的 `mixin[i]`（展示型类型子值） |
| type_spec | `raw` 类型和 `typeArg[layer][i]` 实参（展示型类型子值） |
| 其他/畸形/标量 | 无子值或安全错误；不得返回内部槽伪数据 |

- List/Set/Dict 的顺序不允许排序或依赖对象地址；hash map 使用已有的保序只读遍历（跳过墓碑）。
- 所有真实子值保留其运行时指针，插件据此继续递归展开；展示型类型子值的 `child_value_ptr` 为 NULL，类型文本承担其内容。
- 子值 `type` 对真实值使用运行时实际类型显示（与现有 fallback 类型格式化一致）；class 字段/closure 绑定沿用 var_desc 的声明约束；展示型类型分支使用稳定的标签（`type`/`closure` 等），由文档与插件 README 说明。

### 3. 类型特化实参显示

修改运行期类型显示辅助逻辑，使 `BIU_TYPE_SPEC_EXTEND_TYPE` 不再只递归 raw 名称，而同时输出实际实参；单层类型形如 `builtin.List<builtin.Int>`，多层实参按类型定义顺序以连续的尖括号组展示（`raw<layer0 args><layer1 args>...`），嵌套类型实参在参数位置递归展开。

- 需要受控递归深度和已访问对象保护，防止畸形/循环类型导致无限递归；超限安全回退，不分配 GC。
- 该显示函数同时服务于变量类型、成员类型和值 fallback，因此结构化服务与现有命令的类型文本保持一致。
- 不改变类型对象、实例类型身份或判定语义，只改调试显示。变量名、值摘要、成员集合和错误语义不变。

### 4. 插件侧引用模型与 class-only 命令隔离

- `_has_children` 改为调用 `biu_debug_value_has_children`；变量节点为所有可展开值分配值引用，不仅限 user class。
- `debug_children` 通过通用 `child_count`/`child_name`/`child_type`/`child_value`/`child_value_ptr` 构造 `_VariableRecord`；有真实指针且仍有子值的节点继续分配值引用，合成叶节点引用为 0。
- 值引用继续由 stop 表管理，不引入新句柄类型；stop 切换清理逻辑不变。旧引用失效测试覆盖容器/函数等新值类型。
- 类成员命令 `biu members` / `biu print p.x` 继续使用 `biu_debug_member_supported/count/name/type/value/value_ptr` 的 class-only 路径，不因为通用值树有了容器子值而接受非 class 基变量。结构化服务的 `debug_variables`/`debug_children` 使用通用子值路径，因此服务可提供比命令更多的子值树；命令的变量/成员结果仍与服务一致。
- `biu vars` 等命令的变量集合、遮蔽、成员过滤和错误路径不变；泛型类型的文本显示更新（见上）。

### 5. 只读、异常安全与性能边界

- 所有新读取面保持纯查询：不调用 `createGC*`、不执行 `BIU_FN`/方法/用户算子、不写帧/closure/var_desc、不改变 `runtime_ctx.exception`。
- 需要查询长度/类型/UTF-8 的路径只读既有对象字段；若必须借用会置错 helper，调用前保存、返回前恢复 exception（沿用现有 `debug_format_value` 的纪律）。
- 字符串/容器子值按需遍历；`has_children` 不做完整字符计数（空/非空可先用载荷长度判断），`child_count`/子值查询才枚举。大容器/长字符串不在暂停时预先建完整树。
- 父 closure、类型实参等分支只在按需展开时读取；不做自动深拷贝或递归求值。

### 6. 验证策略

- 运行时 Catch2 测试直接构造 List/Dict/Set/Str/iterator/function/closure/class/type_spec 和多层类型特化对象，覆盖 child_count、顺序、名称/类型/值/指针、嵌套展开、畸形/越界、异常保持与 GC 用量不增长。
- 生成/赋值类型测试覆盖泛型类型显示、嵌套实参、深度/循环保护，并确认旧 `biu_debug_var_type`/成员类型行为在普通类型上不变。
- LLDB Python 集成测试通过 `debug_children` 覆盖容器、字符串、迭代器、函数/closure、class/type_spec 与泛型类型文本；复用 stop 失效测试，并检查现有 class-only 命令仍按旧错误/文本语义工作。
- 全量构建、`ctest --output-on-failure`、严格 OpenSpec 校验和 `PROJECT_OVERVIEW` 计数/行数对照作为收尾。

## Risks / Trade-offs

- **调试 ABI 与运行时布局耦合**：新增子值读取面依赖 List/Dict/Set/hash map/iterator/函数/类型对象的内部布局。缓解：布局读取集中在运行时 C 实现，复用类型系统/hash map/UTF-8 helper；用测试锁定行为，而不是把布局暴露给 Python。
- **大容器/长字符串导致停顿**：按需展开避免预先建造完整树；`has_children` 使用低成本判断，字符计数仅在展开时做。极端大值仍可能产生很多子节点，这是调试器 UI 的消费策略问题。
- **类型显示递归爆炸/环**：用深度上限和 visited 保护；超限回退安全文本，不改变类型判定。
- **命令文本兼容性**：泛型类型文本会变化，已作为本 change 的有意行为记录；变量查找、成员枚举、投影值和错误保持。对依赖旧 `type` 字符串的外部脚本需要更新。
- **未同步的基线 spec**：归档顺序错误会使本 change 的 `MODIFIED Requirements` 无法合并。必须在实施/归档前先归档 `add-debugger-service`，使 `debugger-service` 主 spec 生效。
- **未建模元数据的边界**：函数签名/默认值和 class 成员索引表不进入值树，可能导致“完整”预期偏差；文档与测试明确这些仍由独立的类型/表达式能力承担。

## Migration Plan

1. 归档前置：归档 `add-debugger-service`，同步/确认 `openspec/specs/debugger-service/spec.md`，使本 change 的 modified delta 有基线。
2. 先新增只读运行时 ABI 与测试，再接入插件；旧 `biu_debug_member_*` 和命令可独立回归。
3. 完成文档、全量测试与严格校验；本 change 的归档在基线 change 之后执行。
4. 回滚只需撤销新增 ABI/插件子值扩展与类型显示改动；不涉及语言语义、运行时对象布局、metadata 或编译产物迁移。
