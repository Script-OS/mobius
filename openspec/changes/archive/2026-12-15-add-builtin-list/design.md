# Design

## Context

`builtin.Int` / `Str` / `Float` 已提供普通 class + `$impl` 载荷、函数描述名、`__op_table`、`TypeSpec` 泛型与 `ref` 协议。List 需要组合这些既有能力，并补两处基础能力：

1. 泛型 class 的 `Elem` 类型参数与运行期元素校验；
2. `Index` 返回 ref 时的读/写生成路径（普通读取解 ref，赋值目标保持 ref）。

既有 `Index` 生成只把 `biu_call_op_at` 的结果压栈；`biu_ref_assign` 已能把 ref 交给 setter。List 必须让 `Index` 在两种上下文中有不同处理，否则读取会得到 ref、赋值会先解 ref 而失败。

## Goals / Non-Goals

**Goals**

- `builtin.List` 泛型 class，`Elem` 类型参数，默认可见导出下标 23（`BIU_BUILTIN_COUNT` 24）。
- `$impl` 元素 `biu_tuple` + `$size` Int；初始容量 4，满时翻倍，低水位自动减半。
- 迭代器、Index ref 读写、push/pop/insert/remove/splice/find/size。
- 小驼峰函数描述名、错误/GC 纪律、完整测试与文档。

**Non-Goals**

- 不实现 List 字面量、切片、排序、深拷贝、线程安全或并发修改检测。
- 不实现 `List` 的 `Compare` / `Hash` / `Convert` 重载。
- 不改变 Convert 协议、既有非 List 类型的 Index 值语义；`Index` 读取解 ref 只对实际返回 ref 的实现生效（非 ref 原样返回）。
- 不引入隐式 `Elem` 推断；`List()` 裸构造不合法，必须 `List{Elem}()`。

## Decisions

### D1：`list.h` / `list.c` 与 class 形状

新增 `src/biu_rt/list.h`（布局常量 / C API）与 `list.c`（class、prefill、方法、Index、迭代器）。List class 由 builtin init 手工构造（与 Str 一致，不依赖 `biu_class_new` 的源码定义路径）：

- class 容量 `BIU_CLASS_MEMBERS_BASE + 9`（17）：8 个公开方法原型占 `body[8..15]`，隐藏迭代器 class 占 `body[16]`。
- 实例容量 10：`$impl`、`$size`、`push`、`pop`、`insert`、`remove`、`splice`、`find`、`size`、`iter`。
- `body[2]` = 泛型 spec_desc：`[("Elem", Any, NULL)]`；`body[3]` = 实例成员索引；`body[5]` = prefill；`body[6]` = `__op_table`（仅 Index）；`body[7]` = 类成员索引。
- 内部 `builtin.List.Iterator` class：实例 `list` / `pos` / `next` / `done`，类成员 `next` / `done`，容量 10；同样有 prefill 派生方法。
- `builtin.List` 导出下标 23，closure 追加 `List`；`import.hpp` 公开名表追加 `List`。

### D2：Elem 与存储

- `Elem` 是 `TypeVar`，class `body[2]` 的 spec_desc 由 builtin init 创建；`biu_type_spec` 负责生成 `List{Elem}` 类型特化。
- `$impl` 是元素 tuple；`tuple.size` 即容量，`$size` 是独立 `builtin.Int`，值 `[0, capacity]`。空 List 的 `$impl` 有 4 个 NULL 槽、`$size = 0`。
- 所有元素槽都存放 `biu_field`；未使用槽为 NULL（不是 `builtin.None` 实体）。
- `List()`（裸 class）在 prefill 时拒绝；`List{Elem}()` 的实例 `type` 是 type_spec，prefill 从 `type` 的分层实参读 Elem。
- 因为 `biu_call` 对实例方法的 named `Elem` 不做 env 解析，方法描述的参数 / 返回约束使用 `Any`；所有写入方法在 native 内用 `biu_obj_is_type(value, Elem)` 手动校验。这样 `Elem` 约束在行为上成立，同时不依赖实例方法描述的类型特化解析。
- `splice` 的 `elements` 必须是 `List`，且其 Elem 与目标 Elem 等价（双向 `biu_type_is_type`；NULL/None 单独处理）。

### D3：容量与增长/收缩

- 初始容量 4；push/insert 前若 `size == capacity`，新容量 = capacity × 2，分配新 tuple，拷贝 `size` 个元素，替换 `$impl`，旧 tuple 交给 GC。
- pop/remove/splice 提交后若 `size <= capacity / 4` 且 capacity > 4，新容量 = capacity / 2（不低于 4）；分配新 tuple，拷贝 `size` 个元素，替换 `$impl`。
- 增容必须在写入前完成；减容失败（OOM）保留原存储并置错。`$size` 的更新使用新 `biu_int_from_u64` 结果，先构造成功再提交。
- 删除 / 移动元素时把空出的槽写 NULL，避免继续持有已删除对象。

### D4：方法语义

| 方法 | 描述名 | 行为 |
|---|---|---|
| push | `builtin.List.push` | 追加 Elem，None |
| pop | `builtin.List.pop` | 删除末尾并返回该元素；空 → 错误 |
| insert | `builtin.List.insert` | `index ∈ [0,size]`，右移后插入 Elem，None |
| remove | `builtin.List.remove` | `index ∈ [0,size)`，左移后返回该元素 |
| splice | `builtin.List.splice` | `index ∈ [0,size]`、`n >= 0`；删除 `min(n, size-index)` 后插入 elements，返回被删元素的新 List |
| find | `builtin.List.find` | 返回首个匹配索引或 -1；先 Compare EQ，失败/不可用回退 identity |
| size | `builtin.List.size` | 返回 `$size`（O(1)） |
| iter | `builtin.List.iter` | 返回新的内部 Iterator |

- `splice` 的 `index > size` / 负 `index` / 负 `n` / 错误 Elem → 错误；`n` 超过剩余长度时截断；`elements` 为自身时先复制元素元组。
- `find` 对每个元素：identity 相同立即命中；否则尝试 `biu_compare` 的 EQ，成功且为 true 命中，成功且为 false 继续；失败时清除该次错误并视为 identity 不匹配。这样的 fallback 是 spec 明确选择的行为。
- 所有方法返回新对象（pop/remove/splice 的结果）或 None；输入 List 的 `$impl`/`$size` 只在成功路径修改。

### D5：Index ref 与生成端

- `List.__op_table[Index] = (Self, Int, builtin.List.index)`；描述名 `builtin.List.index`，返回约束 `Any`。
- `list_index` 校验 List / Int / 边界，返回 `biu_ref_new(ctx, getter, setter)`：
  - getter 经 closure 取 list/index，重新校验边界，返回 `$impl[index]`；
  - setter 取 `value`，校验 Elem，重新校验边界，写入 `$impl[index]`；不修改 size。
  - getter/setter 是内部 native 函数对象（`builtin.List.__index_get` / `__index_set`），closure 保存 `(list, index)`；不进入用户函数名契约。
- 生成端 `irLowerIndex` 增加 `keepRef` 参数：
  - 普通表达式读取：`biu_call_op_at` 后调用 `biu_ref_resolve`；
  - `irLowerExp(keepRef=true)` 允许 `Index` 直接返回 ref；
  - `irLowerAssignTarget` 对 `Index` 走 keep-ref（与 Ref / FuncCall 同档），由 `biu_ref_assign` 调 setter。
- 非 List 的 Index 若返回值不是 ref，`biu_ref_resolve` 原样返回，不改变既有行为。
- Index 越界在创建 ref 时立即报错；已有 ref 在 List 收缩后再次 get/set 时重新校验并报错。

### D6：迭代器

- `builtin.List.Iterator` 实例槽 `list` / `pos` / `next` / `done`；`pos` 为 Int。
- `done`：`pos >= list.$size`；`next`：若 `pos >= size` 错误，否则返回 `$impl[pos]` 并 pos++。
- `iter()` 每次创建独立迭代器；原 List 不修改；size 变化按调用时当前 size 读取。
- `iter` 类成员索引约束 = `builtin.Iterator`；函数描述返回 `Any`（与 Str 相同的 `biu_call` 实例级返回校验限制）。

### D7：错误与 GC

- 所有入口不清既有 `ctx->error`；失败置静态哨兵、返回 NULL，不修改 List。
- 非 List / `$impl` 非 tuple / `$size` 非 Int / `0 <= size <= capacity` 不满足 / 非法索引 / 错误 Elem → 错误。
- List class、方法原型、Index 函数、迭代器 class、已有 ref 在至少两轮 GC 后可用；ref 的 getter/setter closure 持有 list/index，GC 遍历 closure/tuple 保活。
- 方法返回值未 pin；调用方按既有纪律挂接。

### D8：测试与文档

- 新 `test/list_test.cpp`：class/泛型/容量、push/pop/insert/remove/splice、find Compare/identity/fallback、Index ref 读/写/越界、迭代器、Elem 错误、GC。
- `test/exp_lowering_test.cpp` / `test/assign_test.cpp`：Index 普通读取解 ref、`list[i] = v` 经 setter、`ref(list[i])` 保持 ref；JIT 端到端。
- `test/builtin_test.cpp` / `iter_test.cpp` / `ops_test.cpp` / `import_test.cpp`：closure 24、List class、公开名、计数。
- 新增 `docs/runtime/list.md`；更新 builtin / runtime / layout / exp / iter / assign / roadmap / PROJECT_OVERVIEW。

## Risks / Trade-offs

- 泛型 Elem 的方法描述使用 Any、native 手动校验：行为满足约束，但描述对象本身不声明 Elem；文档与测试必须明确，这是 `biu_call` 实例方法不解析 named typevar 的既有限制。
- Index 读取解 ref 会影响所有 Index 实现，但非 ref 结果原样返回；需全量回归既有 Index 使用。
- 自动收缩增加分配与拷贝；只在低水位触发，且不自动收缩到 4 以下。
- find 的 Compare 失败回退 identity 会吞掉该次比较错误；这是用户明确选择的语义，测试覆盖 Compare 不可用与 identity 命中。
- `List{Elem}` 的 type_spec / prefill / 迭代器 / ref 组合路径较长；需专门的 JIT 与 GC 用例。

## Migration Plan

1. 新增 List 模块 / class / 导出 / 泛型 spec_desc。
2. 实现存储、容量、push/pop/insert/remove/splice/find/size。
3. 实现迭代器与 Index ref，接入生成端 keepRef/resolve。
4. 更新计数、测试、文档；回滚删除 List 导出与模块接入，不影响既有类型。
