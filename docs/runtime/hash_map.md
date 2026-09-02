# Mobius hash 表工具类（hash_map）参考

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt` 的 hash_map 工具组件）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biu_rt/hash_map.h` / `hash_map.c`；哈希算法（bytes 助手）`src/biu_rt/murmur/`（MurmurHash3，公共领域开源代码，**原样编入、不改动**，仅以 `-O2` 编译以满足其 C99 inline 语义，见 `CMakeLists.txt`）。
> 参考文章：Erik Corry, *Hash Maps That Don't Hate You*（The Toit Take, 2021-07-01），https://blog.toit.io/hash-maps-that-dont-hate-you-1a96150b492a —— 本文档为对该文章设计的具体落实（在用户约束下的改编，§2 对齐记录）。
> 运行时整体定位见 [runtime.md](runtime.md)；GC 对象底层结构与标记规则见 [gc.md](gc.md)；tuple 槽位 `biu_field` 编码约定见 [type_sys.md](../type_sys.md) §12。

---

## 1. 定位与设计约束

保序 hash 表工具类：GC 管理的、**严格保序**（遍历按插入顺序）的 hash 表，供 runtime 内部使用。接口 key 为**格式无关的 `biu_ptr`**（当前仅提供 `biu_bytes` 的哈希/判等 BIU_FN 助手），**NULL 也是有效 key**。当前消费方：`runtime_ctx.vtableCache`（全局 vTable 缓存，[type_sys.md](../type_sys.md) §9.4 / [call.md](call.md) §3）。

用户修订约束（编号沿用需求记录）与落实：

| # | 约束 | 落实 |
|---|---|---|
| — | 哈希用 murmur | `MurmurHash3_x86_32`（`src/biu_rt/murmur/`），开源代码不改动；封装于 bytes 哈希助手（§8） |
| — | 存储全部基于 GC | keys/values 为 `biu_tuple`、hashIndex/meta 为 `biu_bytes`、hashFn/eqFn 为 `biu_native`，全部挂于 map body |
| — | key 先支持 `biu_bytes` | 接口 key 为格式无关 `biu_ptr`；当前仅提供 `biu_bytes` 的哈希/判等 BIU_FN 助手（`biu_hash_map_hash_bytes` / `biu_hash_map_eq_bytes`，§8） |
| — | 哈希/判等算法可插拔 | **hash 在内部计算**（接口无 hash 参数），算法由 map body 中两个函数对象提供：hashFn（key 哈希）、eqFn（key 判等），均为标准 BIU_FN 签名（§6/§8） |
| — | 函数对象入 body | body 4 → **6 槽**（body[4] = hashFn、body[5] = eqFn，均为 `biu_native`）；**meta 保持 40 字节零改动** |
| — | 严格保序遍历 | 条目只追加、删除只置墓碑零搬移、遍历按物理序跳越墓碑段（§4/§6） |
| — | 墓碑可提升遍历速度 | 墓碑高 32 位 = 跳过数量，first/next 整体跳越墓碑段（§4） |
| ⑦ | 不存储 GCState | `create` / `set` / `get` / `contains` / `remove` 以 `runtime_ctx *` 为首参传入（state 经 `ctx->state` 取得，见 §8 ctx 契约）；纯访问函数不分配、不传 ctx |
| ⑧ | 数据全经 GC 对象 | 见上「存储全部基于 GC」；实现内无任何自定义结构体承载数据 |
| ⑨ | 无自定义 C 类型持有 GC 指针 | map 主对象即 `biu_object`，无句柄层、无自定义 C 结构体 |
| ⑩ | map 主对象为 `biu_object` | `extendType = BIU_HASH_MAP_EXTEND_TYPE`（9，与既有 1–8 互异），type/finalizer 均 NULL |
| ⑫ | 墓碑绝不用 NULL | keys 槽位 tag=2 编码墓碑（§4），NULL 保留为有效 key/值 |
| ⑬ | NULL 是有效 key | len=0 哈希 + 相等性单独判别（§5），经 hashFn/eqFn |
| ⑭ | 无位图 | 墓碑 = keys 槽位 `biu_field` tag 位（tag 0 正常值 / tag 2 墓碑），零额外存储 |
| ⑮ | meta 存于 `biu_bytes` | 单个 40 字节 biu_bytes，memcpy 按偏移读写，无 C 结构体、无 C 侧元数据变量 |
| ⑪ | 重读参考文章 | 对齐记录见 §2 |

## 2. 参考文章对齐记录

重读 Erik Corry《Hash Maps That Don't Hate You》后的对齐结论（要点已写入 hash_map.c 顶部注释）：

| 文章设计 | 本文落实 |
|---|---|
| 紧凑字典：条目线性存储 + 独立桶索引，桶存条目下标 | keys/values 为 capacity 长度 tuple，条目按插入顺序**只追加**；hashIndex 桶数组存条目物理下标 |
| 删除置墓碑保持探测链完整、O(1) 零搬移 | 桶置 `DELETED`（保探测链）+ keys 槽位置 tag=2 墓碑；O(1)、保序零搬移 |
| 遍历跳越墓碑段 | 墓碑高 32 位 = 跳过数量，first/next 整体跳越 |
| 墓碑累积触发重建压缩 | `tombstones*2 > entriesLen && tombstones >= 8` → 压缩 |
| 负载因子触发扩容 | `entriesLen+1 > capacity*3/4` → 扩容 2 倍或压缩 |
| 文章用 NULL 表示墓碑 | **冲突点，以用户约束为准**（约束⑫⑬）：本实现墓碑绝不用 NULL，用 tag=2 编码 |
| 哈希码存于索引（省重复哈希） | **偏离点**：本实现桶直接存条目物理下标，探测时对候选键重新哈希——优先简单性与保序；容量较小（runtime 内部表）缓存压力非首要 |

## 3. 句柄与存储布局（全部 GC 对象）

map = `biu_object`：`createGCObject(state, pin, NULL, NULL, 6)`，`extendType = 9`，`type` / `finalizer` 均 NULL。body 槽位经 `object_set_field(..., FIELD_TAG_COMMON)` 写入。

| 槽位 | 宏 | 内容 |
|---|---|---|
| body[0] | `BIU_HASH_MAP_KEYS_FIELD` | `keys`：`biu_tuple`，长度 = capacity；槽位为 `biu_field` 编码：**tag 0 = 活条目**（键指针，可为 NULL）、**tag 2 = 墓碑**（非指针，高 32 位为跳过数量） |
| body[1] | `BIU_HASH_MAP_VALUES_FIELD` | `values`：`biu_tuple`，长度 = capacity；`value[i]` = 值（裸 `biu_ptr`，可为 NULL） |
| body[2] | `BIU_HASH_MAP_INDEX_FIELD` | `hashIndex`：`biu_bytes`，`uint32[capacity]` 桶数组（桶 → 条目物理下标） |
| body[3] | `BIU_HASH_MAP_META_FIELD` | `meta`：`biu_bytes`，40 字节内嵌全部元数据 |
| body[4] | `BIU_HASH_MAP_HASHFN_FIELD` | `hashFn`：`biu_native` 函数对象，`value` = key 哈希 BIU_FN 代码指针（body 槽追踪保活，value 不追踪） |
| body[5] | `BIU_HASH_MAP_EQFN_FIELD` | `eqFn`：`biu_native` 函数对象，`value` = key 判等 BIU_FN 代码指针 |

**meta biu_bytes 布局**（memcpy 按偏移读写；同 vTable 内嵌头部模式，见 type_sys.c §9.3）：

| 偏移 | 字段 |
|---|---|
| 0 | `uint32_t seed`（murmur 种子；4–7 为填充） |
| 8 | `size_t capacity`（2 的幂；keys/values/hashIndex 长度均 == capacity） |
| 16 | `size_t size`（存活条目数） |
| 24 | `size_t entriesLen`（物理条目数 = size + tombstones，只追加） |
| 32 | `size_t tombstones` |
| 40 | （`BIU_HASH_MAP_META_SIZE`） |

不变量：
- `entriesLen == size + tombstones`（每次操作后成立）；
- `capacity` 为 2 的幂，桶位 = `h & (capacity - 1)`；
- 负载因子 3/4：`entriesLen <= capacity * 3 / 4`（保证探测恒遇 `EMPTY`）；
- keys/values/hashIndex 三者长度恒 == capacity。

## 4. 墓碑

### 4.1 编码（tag=2，无位图、零额外存储）

keys 槽位低 2 位为 tag（`biu_field` 编码，见 type_sys.md §12）：**tag 0 = 正常值**（活条目键指针，可为 NULL）、**tag 2 = 墓碑**。墓碑槽位**不是指针**：高 32 位 = **跳过数量**（自该槽起连续墓碑数，含自身），低 2 位 = 2。

```c
#define BIU_TUPLE_TAG_TOMBSTONE 2u            // runtime.h：tuple 槽位保留 tag（与 body 槽位 FIELD_TAG_* 独立约定）
#define BIU_HASH_MAP_TOMB_VALUE(skip) \
    ((biu_ptr)(((uint64_t)(uint32_t)(skip) << 32) | BIU_TUPLE_TAG_TOMBSTONE))
#define BIU_HASH_MAP_TOMB_SKIP(field) \
    ((size_t)((uint64_t)(field) >> 32))
#define BIU_HASH_MAP_IS_TOMB(field) \
    (biu_field_get_tag((biu_field)(field)) == BIU_TUPLE_TAG_TOMBSTONE)
```

限制：跳过数量为 uint32，要求 capacity < 2³²（需 2²⁹ 条以上条目才会触达，实际不可达）。

### 4.2 墓碑 tag=2 选型说明（简化 GC：与既有 tuple 用法零冲突）

用户指令：「将墓碑的tag值改成2,这样可以简化gc」。依据：

- **tag=2（`FIELD_TAG_REF`）在 tuple 槽位零使用**（grep 佐证：src 中仅 runtime.h 定义；测试中仅经 `object_set_field_unpin` 写 body 槽位，走 `GC_TYPE_OBJECT` 分支、与 tuple 分支无关）→ GC 步骤②按 tag=2 全局排除，对既有 tuple 取值（tag 0 裸指针 / tag 1 `FIELD_TAG_CONST` 带标记指针 / tag 3 全 F 哨兵）**零行为影响**。
- **tag=1（`FIELD_TAG_CONST`）在 tuple 槽位是既有契约**：`GC.TupleSlotBiFieldMarking` 断言「tag=1 带标记指针掩码后标记存活、tagged-NULL（原始值 0b01）掩码后 NULL 跳过」；`type_sys.c` 接口描述表填充路径经 `biu_field_get_tag` 保留约束 tag。tag=1 掩码后正常标记、不受本步影响——**相对 tag=1 墓碑方案的简化点**：原方案下 type_sys.c 保留 tag=1 的路径处于「未来 GC 接线时可能被步骤②跳过而误回收」的潜在边界，本方案该边界消除（tag=1 正常标记）。
- **新边界（如实记录）**：若未来代码向 tuple 槽位写 tag=2（`FIELD_TAG_REF`）活引用，会被步骤②跳过而可能被误回收——当前 grep 证实零使用，与 body 槽位的 `FIELD_TAG_REF`（数值同为 2）是**两套独立约定**：`BIU_TUPLE_TAG_TOMBSTONE` 只对 tuple 槽位生效（GC 的 `GC_TYPE_TUPLE` 分支），不影响 object body 槽位的标记（`GC_TYPE_OBJECT` 分支统一掩码后遍历，与 tag 值无关）。

### 4.3 作用（4 点）

1. **O(1) 删除、保序零搬移**：删除只置墓碑 + 桶置 `DELETED`，后续条目不动 → 遍历序（插入序）不变；
2. **探测链完整**：桶级 `DELETED` 哨兵保持探测链不中断（`EMPTY` 才终止探测），删除后同哈希键仍可找到；
3. **遍历与重建 O(1) 跳越墓碑段**：连续删除形成墓碑段，首墓碑的跳过数量让 first/next 整体跳越；**重建拷贝活条目时同样按跳过数量批量跳越**（同 `TOMB_SKIP` 机理，见 §6）——约束「墓碑可提升遍历速度」的机理；
4. **断引用后可回收**：删除即断键/值引用（values 槽置 NULL、键从活条目区移除），墓碑本身非指针不被 GC 追踪 → 被删对象经 GC 回收。

与文章对照：文章「墓碑不是条目」+「紧凑存储、删除零搬移」+「遍历跳越」三点一致；「墓碑不用 NULL」为对文章（用 NULL 标记墓碑）的用户约束改编。

## 5. NULL key 语义

- NULL 是有效 key，判别完全交给 hashFn/eqFn（bytes 助手语义）：`biu_hash_map_hash_bytes` 对 NULL key 按 len=0 哈希（`MurmurHash3_x86_32(NULL, 0, seed)`——len=0 不解引用 key（无块、无尾处理），安全）；`biu_hash_map_eq_bytes` 判别 NULL==NULL 相等、一 NULL 一非 NULL 不等、两个非 NULL 按 `size` + `memcmp` 内容相等；
- 键存储：活条目槽位 tag 0、指针为 0（`biu_field_create(NULL, 0) == 0`）——**NULL key 与「空槽」不冲突**（空槽由桶 `EMPTY` 表示，不体现在 keys 槽位）；
- `get` 返回 NULL 可能是「不存在」或「值为 NULL」→ 存在性用 `contains` 判别；`key_at` 对 NULL key 条目返回 NULL（有效）。

## 6. 算法

- **哈希（内部计算，经 hashFn）**：`h = hashFn(ctx, map, (key,))`——callee = 被操作 map（读 meta seed）、args 为 1 槽 `biu_tuple (key,)`（NULL key 合法）、**返回低 32 位 = 哈希**；`args` 元组每次调用分配并挂载 `ctx->callerFrame->value[BIU_FRAME_ARGS]`（GC 保护，`biu_run_prefill` 先例），调用后复位 NULL；桶位 = `h & (capacity - 1)`。bytes 场景 hashFn = `biu_hash_map_hash_bytes`（`MurmurHash3_x86_32(key, len, seed)`，seed 读自 meta 偏移 0）；
- **探测**（probe，查找/插入共用）：线性探测；`EMPTY` 终止、`DELETED` 记录首个洞、命中返回条目物理下标；**候选键判等经 eqFn**：`eqFn(ctx, map, (存储键, 搜索键))`——args 为 2 槽 `biu_tuple`（槽 0 = 存储键、槽 1 = 搜索键，均可能为 NULL），同样挂载调用后复位；**非 NULL = 相等、NULL = 不等**（bytes 场景 eqFn = `biu_hash_map_eq_bytes`）；eqArgs 分配失败（OOM）→ 返回 false、表不变；防御性上限 = capacity（负载 3/4 保证恒有 `EMPTY`，上限不可达）；
- **set**：命中 → 仅更新 value（键对象保持原样、位置不变）；未命中 → 追加到物理末尾（**严格保序、不复用洞**），桶复用探测路径首个 `DELETED`；`entriesLen+1 > capacity*3/4` → 重建（`size+1` 仍超新容量 3/4 则扩容 2 倍，否则仅压缩）；
- **remove**：探测命中 → 桶置 `DELETED` + keys 槽置 `TOMB_VALUE(S)` + values 槽断引用（置 NULL，NULL 是合法值、与墓碑无关）；`S = 1 + (后继槽是墓碑 ? TOMB_SKIP(后继) : 0)`——O(1) 只写自身跳过数量、**不更新前驱**（前驱的过时跳过数量仍安全：落点落在段内，落点处再按自身跳过数量跳，总跳越量不变量成立；`TombstoneSkipAdjacent` 测试覆盖）；`tombstones*2 > entriesLen && tombstones >= 8` → 压缩重建（失败无碍：删除已完成，仅墓碑增多）；
- **clear**：槽全 NULL（tag 0）、桶全 `EMPTY`、meta 计数归零（保留存储与 seed）；
- **遍历**：`first` 返回首个活条目物理下标（空表 `NPOS`）；`next(idx)` 自 idx+1 起按 `TOMB_SKIP` 跳越墓碑段；遍历期间不得 set/remove/clear（重建会重编号）；下标仅对当前状态有效；
- **重建**（rebuild，扩容/压缩共用）：新建 pin=false 的 keys/values/hashIndex/meta → 按物理序压缩拷贝活条目（**墓碑段按 `TOMB_SKIP` 批量跳越**，同遍历机理——压缩重建时墓碑可占 entriesLen 半数以上，逐槽扫描纯浪费）→ **活条目经 hashFn 重哈希**（hashFn 契约：对同一 key 结果稳定）→ 重建索引 → memcpy 写 meta → `object_set_field` 换入；中途分配失败：已建对象未接线即不可达 → 交 GC 回收，返回 false、**表保持原状**。
- **hashFn/eqFn 契约（文档化）**：两函数均**不得修改被操作 map**（探测/重建过程依赖表中数据稳定）；hashFn 对同一 key 的结果须稳定（rebuild 重哈希依赖）；函数内可安全分配（args 挂载保护，见 §7）。

## 7. GC 语义

- map 整体为 `biu_object`（`GC_TYPE_OBJECT` 分支统一遍历 body，见 [gc.md](gc.md) §3.4）；body 槽位掩码后追踪 keys/values/hashIndex/meta/hashFn/eqFn 六个子对象；
- **keys 槽位**（`GC_TYPE_TUPLE` 分支五步，见 gc.md §3.4）：活条目 tag 0 → 掩码 → 键指针（NULL key → 0 → 跳过）；**墓碑 tag 2 → 掩码前按 tag 排除**（墓碑不是指针，掩码后高 32 位会变形为垃圾指针）；tag=1 `FIELD_TAG_CONST` 带标记指针 → 掩码后正常标记（既有契约，见 §4.2）；
- **values 槽位**为裸指针 → 正常追踪（NULL 跳过）；**hashIndex/meta** 为 `biu_bytes` → 不追踪（值语义）；**hashFn/eqFn 槽位**为 `biu_native` 指针 → 正常追踪（map 保活即保活两个函数对象）；`biu_native.value`（BIU_FN 代码指针）不追踪——与既有原生函数表示一致（type_sys.c `biu_func_obj_native`）；
- **hash/eq 调用中的 args 元组**：`map_hash` / `probe` 内分配的 hashArgs/eqArgs 在调用 hashFn/eqFn 前挂载 `ctx->callerFrame->value[BIU_FRAME_ARGS]`、调用后复位 NULL——函数内若触发 GC，key 仅经该挂载存活（GC 保护）；函数内再分配的对象同理；
- **持有方责任**：map 须被持有方保持可达（`create(pin=true)` 或挂被追踪对象）；无显式释放 API——断链后由 GC 整体回收（map → 6 子对象 → 活条目键/值链）；墓碑键/值断引用后经 GC 回收；**绝不直接调用 `releaseGCItem`**（清扫期函数）。

## 8. API

```c
biu_object *biu_hash_map_create(runtime_ctx *ctx, bool pin, uint32_t seed, BIU_FN hashFn, BIU_FN eqFn);
bool        biu_hash_map_set(runtime_ctx *ctx, biu_object *map, biu_ptr key, biu_ptr value);
biu_ptr     biu_hash_map_get(runtime_ctx *ctx, biu_object *map, biu_ptr key);
bool        biu_hash_map_contains(runtime_ctx *ctx, biu_object *map, biu_ptr key);
bool        biu_hash_map_remove(runtime_ctx *ctx, biu_object *map, biu_ptr key);
void        biu_hash_map_clear(biu_object *map);
size_t      biu_hash_map_size(biu_object *map);
size_t      biu_hash_map_first(biu_object *map);
size_t      biu_hash_map_next(biu_object *map, size_t idx);
biu_ptr     biu_hash_map_key_at(biu_object *map, size_t idx);
biu_ptr     biu_hash_map_value_at(biu_object *map, size_t idx);
// —— 格式助手（标准 BIU_FN；biu_bytes 场景显式传给 create）——
biu_ptr     biu_hash_map_hash_bytes(runtime_ctx *ctx, biu_ptr callee, biu_ptr args); // 返回低 32 位 = 哈希
biu_ptr     biu_hash_map_eq_bytes(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);   // 非 NULL = 相等
```

| 函数 | 语义 |
|---|---|
| `create` | 空表；ctx 须非 NULL（state 经 `ctx->state` 取得；create 不调用 BIU_FN）；失败（OOM / hashFn 或 eqFn 为 NULL / ctx == NULL）返回 NULL 且已分配对象交 GC。hashFn/eqFn 为 key 哈希/判等函数（标准 BIU_FN，见下「格式助手」）；`hashFn`：callee = 被操作 map（读 meta seed）、args = (key,) 1 槽、返回低 32 位 = 哈希；`eqFn`：callee = 被操作 map、args = (存储键, 搜索键) 2 槽、非 NULL = 相等。pin=true 时每轮 PREPARE 重新置灰、不被清扫（挂 GCState/全局的场合用 pin=true；否则由持有方保持可达） |
| `set` | key 可为 NULL（格式无关 `biu_ptr`）；命中仅更新 value（键对象保持原样、位置不变）；未命中追加（严格保序、不复用洞）；失败（OOM / 入参非法 / ctx 契约违反）返回 false |
| `get` | key 可为 NULL；返回 NULL = 不存在或值为 NULL（存在性用 `contains` 判别） |
| `contains` | key 可为 NULL |
| `remove` | key 可为 NULL；false = 键不存在或入参非法 |
| `clear` | 清空（保留存储）：槽全 NULL、桶全 `EMPTY`、meta 计数归零 |
| `size` | 存活条目数 |
| `first` / `next` | 保序遍历：`first` 返回首个活条目物理下标（空表 `NPOS`）；`next` 返回 idx 之后的下一活条目下标；墓碑段整体跳越 |
| `key_at` / `value_at` | 活条目键/值；NULL key 条目 `key_at` 返回 NULL（有效）；值可为 NULL |
| `hash_bytes` | bytes 哈希助手：callee 为合法 map 时读 meta seed（否则 seed=0 降级）；args = (key,) 1 槽；NULL key 按 len=0 哈希；非 NULL key 须为 `biu_bytes`（类型不符按 len=0 防御处理）；`size > INT_MAX` → 返回 NULL（低 32 位 = 0，murmur 长度参数为 int 的上限检查） |
| `eq_bytes` | bytes 判等助手：args = (a, b) 2 槽；NULL==NULL 相等、一 NULL 一非 NULL 不等；两个非 NULL `biu_bytes` 按 `size` + `memcmp` 内容相等（类型不符 → 不等） |

入参校验：map==NULL 或 `extendType != BIU_HASH_MAP_EXTEND_TYPE` → false/NULL；**ctx 契约**：`create` 仅需 `ctx != NULL`（state 经 `ctx->state` 取得；不调用 BIU_FN）；基于 key 的操作（set/get/contains/remove）要求 `ctx != NULL` 且 `ctx->callerFrame != NULL`（内部 hash/eq 调用需把 args 元组挂载到 `callerFrame->value[BIU_FRAME_ARGS]`；帧 ≥ `BIU_FRAME_VAR_BASE` = 3，`biu_frame_create` 已强制）→ 违反返回 false/NULL；create 另拒 NULL hashFn/eqFn。key 格式由调用方与 hashFn/eqFn 一致保证（当前提供 bytes 助手；非 bytes key 经自定义函数对象即可用，见 §10 FormatAgnosticKeys）。

## 9. 现状与后续

- **已实现**：§1-§8 全部功能；测试见 §10。
- **vTable 缓存已接线**：`runtime_ctx.vtableCache` = 本工具类实例（pin=true，`biu_runtime_ctx_init` 初始化时立即分配），键 = fromType+toType 指针拼接的 `biu_bytes`，值 = 对应 vTable；消费方为 `biu_vtable_get` 与 `releaseGCItem` 的 IFACE 分支（引用计数 retain/release/条目移除，见 [type_sys.md](../type_sys.md) §9.4）。
- **moduleCache 同机制接线**：`runtime_ctx.moduleCache` = 本工具类实例（pin=true，`biu_runtime_ctx_init` 同步分配），按模块名段分层的嵌套表（键 = `biu_bytes` 段名，值 = size-2 `biu_tuple` 条目）；消费方为 `biu_module_cache_put` / `biu_module_cache_get`（见 [call.md](call.md) §3.1）。
- **范围边界**：不改 type_sys.c 的接口描述表填充路径（其 tag=1 约束 tag 掩码后正常标记、不受墓碑影响，见 §4.2）；GC 接线（GCLoop 进运行时）后按 §4.2 新边界（tuple 槽位 tag=2 活引用）评估。

## 10. 测试基准

`test/hash_map_test.cpp`（Catch2，27 用例；断言全部经宏 `IS_TOMB` / `TOMB_SKIP` / `TOMB_VALUE`，tag 值自动一致）：

创建与空表（CreateEmpty：body 6 槽 + body[4]/body[5] 为 `biu_native` 且 `value == (uintptr_t)` 传入助手）；插入/读取/包含（SetGetContains）；保序（SetOrder）；更新不动位（UpdateExisting）；NULL key（NullKeySemantics、NullKeyAndEmptyBytesCoexist）；NULL 值（NullValueSemantics）；删除置墓碑（RemoveTombstone：`IS_TOMB && TOMB_SKIP == 1`）；删除不存在（RemoveAbsent）；删除后重插（ReinsertAfterRemove）；跳过数量合并/相邻（TombstoneSkipMerge、TombstoneSkipAdjacent）；清空（Clear）；扩容（Grow，1000 键）；墓碑压缩（TombstoneCompaction：entriesLen < 100、tombstones ≤ 1、`entriesLen == size + tombstones` 物理一致性——最后一次删除的边界墓碑不满足 `2 > 11` 压缩阈值）；**重建批量跳越（RebuildBatchSkipsTombstones：含过时跳过数量的墓碑段 [0..3] skip=[1,3,2,1] → 新插入触发压缩重建 → 按 `TOMB_SKIP` 批量跳越、活条目保序压缩、计数一致、压缩未扩容）**；GC 存活/回收/整体回收（GCKeepsLiveEntries、GCCollectsRemovedItems、DropReclaimsAll）；碰撞压力（CollisionStress）；GC 后遍历稳定（IterationStableAcrossGC）；入参非法（InvalidInput：NULL map / NULL ctx / 无 callerFrame 的 ctx / 错误 extendType / create 传 NULL hashFn 或 eqFn → NULL / 超大 size key 直调 `hash_bytes` 返回 NULL）；**hashFn 契约（HashFnContract：callee == map、args == (key,) 1 槽、返回低 32 位被用作桶位）**；**eqFn 契约（EqFnContract：callee == map、args == (存储键, 搜索键)、非 NULL = 相等、命中路径被调用，eqCalls 精确计数）**；**格式无关 key（FormatAgnosticKeys：biu_tuple 作 key + 指针低位 hash + 恒等判等 → insert/get/contains/remove 全链路）**；**同桶满负载（ConstantHashCollision：hash 恒返回常量 → 64 键同桶线性探测 → 扩容 ≥ 128、遍历序、删 16 后链上查找仍正确）**；**hash/eq 内 GC（HashEqSurviveGC：函数内 GCCollect×2 → 搜索键仅经 callerFrame 挂载存活、intact 校验、遍历与 body 函数对象经多轮 GC 后仍可用）**。

配套回归：`test/gc_test.cpp` `GC.TupleSlotBiFieldMarking`（[gc.md](gc.md) §3.5）覆盖 tuple 槽位五步顺序——① 全 F 哨兵掩码前排除；② 墓碑槽位（tag=2、高 32 位跳过数量）掩码前按 tag 排除；③ tag=1 带标记指针（`FIELD_TAG_CONST`）掩码后标记存活；④ tag=1 tagged-NULL（原始值 0b01）掩码后 NULL 判断生效。
