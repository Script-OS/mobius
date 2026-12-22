# Design

## Context

`biu_hash_map` 已提供 GC 管理、严格保序的 hash 表：`biu_hash_map_create(ctx, pin, seed, hashFn, eqFn)`、set/get/contains/remove/size/first/next/key_at/value_at。它把 key 的哈希/判等工作交给 body 中的 `hashFn`/`eqFn`（标准 `BIU_FN`，`hashFn(ctx,map,(key,))` 返回低 32 位哈希，`eqFn(ctx,map,(stored,search))` 非 NULL 表示相等），本身不嵌入具体 key 算法。`builtin.List` 已给出 builtin 泛型 class、prefill、Index ref、隐藏迭代器和 GC/错误测试的模板。

当前没有 `builtin.Hashable` 接口对象；本 change 把 Hashable 作为**协议条件**处理（见 D2），不新增 builtin 导出类型。

## Goals / Non-Goals

**Goals**

- 新增 `builtin.Dict{Key, Value}`：`$impl` hash map、两参数 `spec_desc`、6 个 lowerCamelCase 方法、Index ref、key 迭代器。
- `Dict{Key, Value}()` 与 `Dict{}()`（默认 `Any`）合法；`Dict()` 失败；Key 运行时 Hashable 校验。
- `insert` 重复报错；`remove` 返回 Value/None；Index 缺 key 读 None、写 upsert；`find` 按插入顺序与 Compare/identity；迭代按插入顺序返回 key。
- 错误路径不修改 Dict，两轮 GC 后对象仍可用。

**Non-Goals**

- 不新增 `builtin.Hashable` / `builtin.Dict.Iterator` 的公开导出变量（迭代器 class 仍隐藏）。
- 不改变 `biu_hash_map` 的存储/墓碑/保序算法、`builtin.List`、泛型默认值或 `biu_new` 的既有泛型规则。
- 不改变 Key/Value 约束为特殊类型（约束槽仍 Any，Hashable 逐 key 运行期校验）；Key/Value 默认值均为 Any。
- 不支持源码级 Dict 字面量、排序、并发修改或迭代期间修改的快照语义。

## Decisions

### D1：class / 实例布局与导出

- 导出下标 **24**，`BIU_BUILTIN_COUNT` **25**；`builtin.c` 构造 `builtin.Dict` class 与隐藏 `builtin.Dict.Iterator` class；`dict.c` 提供 `biu_dict_create_class`。
- Dict class 容量 `BIU_CLASS_MEMBERS_BASE + 7`：`body[8+0..5]` 为 `insert`/`remove`/`size`/`has`/`find`/`iter` 原型，`body[14]` 为隐藏迭代器 class。
- 实例容量 7：槽 0 `$impl`（hash map），槽 1..6 为 6 个派生方法。
- 迭代器实例槽 `dict=0,pos=1`；迭代器 class 的 `next`/`done` 在 `BIU_CLASS_MEMBERS_BASE+0/1`，容量 `BIU_CLASS_MEMBERS_BASE+2`。
- `spec_desc` 2 项：`Key` / `Value`，约束槽均 `Any`，默认槽均注册返回 `Any` 的 native 工厂（`Dict{}()` ≡ `Dict{Any, Any}()`）。
- `prefill`：建 `biu_hash_map_create(ctx, pin=false, seed=0, dict_key_hash, dict_key_eq)`，写 `$impl`；没有 `$size` 槽（size 用 `biu_hash_map_size`）。Dictionary instance type is the type_spec.

### D2：Hashable 协议与 key 哈希/判等

**Hashable**（本 change 口径，非 builtin 对象）：

- Key 的 class MUST 在 `__op_table[Hash]` 有可调用实现；每次 key 操作经 `biu_call_op_at(ctx, BIU_OP_IDX_HASH, key, NULL)` 得到 `builtin.Int`，取低 32 位（无 limb → 0）。
- 相等性：先判同一指针；否则尝试 `biu_compare(ctx, EQ symbol, stored, search)`；Compare 不可用（`ctx->error` 新置）时恢复调用前错误并回退 identity；Compare 可用时以 True 为相等、False 为不等。
- 预检 `dict_key_hashable`：Hash 调用成功且结果为 Int；失败置错、Dict 不变。
- `hashFn` / `eqFn` 由 `hash_map` 以 `(ctx, map, args)` 调用；二者不修改 map、Hash 对同一 key 稳定。

### D3：方法语义

- `insert`：校验 Key Hashable + Value 约束；`contains` 为真 → 置错（重复 key）且不改写；否则 `set`。返回 None。
- `remove`：校验 key；`contains` 为假 → 返回 NULL（None，不置错）；否则读 value、`remove`，返回被删 value（可为 NULL）。
- `size`：O(1) `biu_hash_map_size`。
- `has`：校验 key / Hashable；返回 `builtin.Bool.True/False`。
- `find`：按 `first/next` 插入顺序扫描 values；Compare EQ 优先，失败/不可用清错误并回退 identity；命中返回 key；无命中 NULL。
- 方法 native 描述参数使用 `Any`（实例方法无法解析 named `Key`/`Value`），native 内手工取 type_spec 两参数并校验。

### D4：Index ref

`Dict.__op_table[Index]` 条目为 `(Self, Key) -> builtin.Dict.index`，返回 ref：

- getter：校验 dict / `$impl` / key Hashable；`biu_hash_map_get` 返回 NULL（缺失或值为 None 都返回 None，不置错）。
- setter：校验 key Hashable + Value 约束；`biu_hash_map_set` 新增或覆盖；失败置错。
- getter/setter 为内部 native 函数对象 + closure `(dict,key)`；复用 `biu_ref_new` / `biu_ref_resolve` / `biu_ref_assign` 与 `biu_call_op_at_keep_ref` 的既有生成路径。
- 生成端普通读取 `biu_ref_resolve`；赋值目标 keep-ref；无需新增 codegen 原语。

### D5：迭代器

`iter()` 返回隐藏 `builtin.Dict.Iterator`：初值 `pos = biu_hash_map_first($impl)`；`done` 判断 `pos == BIU_HASH_MAP_NPOS`；`next` 读 `key_at(pos)` 后 `pos = next(pos)`。空 Dict 立即 done；按插入顺序返回 key，不返回 value。迭代期间修改 Dict 未定义（hash_map 重建/墓碑会使物理位置失效）。

### D6：错误、GC 与测试

- 非 Dict、`$impl` 非 hash map、malformed map、Key 非 Hashable、Value 约束失败、重复 insert、OOM → 置错并返回 NULL/false；失败不改表。
- hash map 及 key/value 子对象随实例可达；class / 方法 / Index ref / iterator 两轮 GC 后仍可用。
- 测试：`Dict.ClassObject` / `Storage` / `Methods` / `Index` / `Iterator` / `Find` / `Errors` / `GC`；`ExpLowering.JitDict`；builtin/import/iter/ops 计数。
- 文档：`docs/runtime/dict.md`，同步 builtin/runtime/layout/iter/roadmap/PROJECT_OVERVIEW。

## Risks / Trade-offs

- **Hashable 不是一等接口**：`Key` 的 `spec_desc` 约束只能写 Any，Hashable 在每次 key 操作运行期校验；这弱化了静态类型约束，但避免为不存在的 Hashable 接口伪造成员协议。文档必须明确。
- **Compare fallback**：Compare 失败时恢复旧错误并回退 identity，必须与 `find`/List 的“清错后回退”区别记账，避免把真正的 Compare 错误吞掉后继续误判。
- **Hash 结果低 32 位**：Hash 协议要求稳定非负 Int；取低 limb 的 32 位；无 limb = 0。`hash_map` 只接收低 32 位，需在 dict hashFn 内转换。
- **迭代期间修改**：hash_map 不允许；Dictionary 只承诺顺序与只读 key，不提供快照；文档明确未定义。
- **全局计数**：新增导出 25，所有 hard-coded 24 的测试/文档必须同步；`Dict` class 的隐藏迭代器不增加 closure 变量。

## Migration Plan

1. 新增 `dict.h`/`dict.c`、class/prefill/hidden iterator、hash/eq callbacks。
2. 接 builtin 导出 / import / CMake；更新计数。
3. 实现 Index ref 与方法；补 C 测试与 JIT。
4. 更新文档/计数；全量回归后归档。

回滚删除 Dict 导出、`dict.*`、CMake 源与测试；`hash_map` 与既有 builtin 不变。
