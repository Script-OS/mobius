# Mobius GC 参考

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt` 的 GC 组件）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biu_rt/gc/`（`gc.h` / `gc.c` / `mm.h` / `mm.c` / `queue.h` / `queue.c`），动态库目标 `biu_rt`。
> 运行时整体定位见 [runtime.md](runtime.md)；特殊类型对象布局（虚拟栈帧 / closure / var_desc / 函数对象）见 [layout.md](layout.md)；函数描述对象 / 参数描述对象等类型系统对象见 [type_sys.md](../type_sys.md)；函数调用协议（BIU_FN / runtime_ctx / biu_call）见 [call.md](call.md)；builtin 内置模块（一般对象布局、builtin 中的对象、两个标准接口）见 [builtin.md](../builtin.md)；语言前端文档见 [tokenizer.md](../grammar/tokenizer.md)、[parser.md](../grammar/parser.md)、[macro.md](../grammar/macro.md)、[module.md](../module.md)。

---

## 1. 定位与设计约束

GC（垃圾回收）是 `biu_rt` 运行时**第一个实现的组件**：为编译后的 `.biu` 程序提供自动内存管理。

- **基于 mimalloc**：所有分配经 mimalloc 完成，GC 堆使用独立 `mi_heap_t`（per-heap 隔离，见 §7）。
- **单线程隔离模型**：每个逻辑执行单元持有独立的 `GCState`（见 §6），GC 对象**不跨线程共享**；队列、标记、清扫全部面向单 GCState 的私有堆。这与 mimalloc 的 per-heap 设计天然契合——多线程未来通过「多 GCState」扩展（§9），而非堆内并发。
- **标记-清扫（mark-sweep）+ 三色标记（tri-color marking）**：见 §3。
- **与 C ABI 集成**：对象头 `gc_head` 直接内嵌在对象内存首部（§2.1），无独立句柄层；`biu_ptr` 即对象指针。

---

## 2. 对象底层结构

> 本文档是 GC 底层类型结构的**唯一解释位置**；[runtime.md](runtime.md) 只做概述与交叉引用，不展开结构定义。

### 2.1 对象头 `gc_head` 与 `biu_ptr`

```c
typedef struct
{
    struct
    {
        uint8_t mark : 2; // MarkType：三色标记值（见 §3.1）
        bool unpin : 1;   // pin 标记：true = 不被 GC 回收（见 §4）
    } gcInfo;
    uint8_t type;         // GCType（见 §2.3）
} gc_head;

typedef gc_head *biu_ptr; // 一切 GC 对象指针的统一类型
```

- 对象头是**每个 GC 对象内存布局的第一个成员**，任何 `biu_ptr` 解引用即可读取 `gcInfo` 与 `type`。
- `mark` 是 2 位字段，取值见 §3.1 编码表；`unpin` 为 1 位布尔。
- 位域与 `type` 之后即各类型的专属负载（§2.2）。

### 2.2 六类型结构表

| 类型 | C 结构 | 负载说明 |
|---|---|---|
| `GC_TYPE_NATIVE`（0） | `biu_native` | **非 GC 指针**：`uintptr_t value` 直接存原始值（如内建函数句柄、外部资源指针），GC 不遍历 |
| `GC_TYPE_BYTES`（1） | `biu_bytes` | **GC 连续内存**：`size_t size` + 柔性数组成员 `uint8_t value[]`（字节块，如字符串/字面量存储），GC 不遍历 |
| `GC_TYPE_TUPLE`（2） | `biu_tuple` | **定长 GC 指针数组**：`size_t size` + 柔性数组 `biu_ptr value[]`，每个元素都是被引用对象（哨兵除外，§3.4） |
| `GC_TYPE_REF`（3） | `biu_ref` | **getter/setter 代理对**：`biu_ptr getter`、`biu_ptr setter`，两个成员均按子引用遍历（§3.4）。语言层语义见 [grammar/ref.md](../grammar/ref.md)：getter 是**取值函数**，其返回值**不得**为 `biu_ref`（`biu_ref_resolve` 显式拒绝，代理链必须有终点）；构造/解引用原语见 `ops.h` §10 |
| `GC_TYPE_OBJECT`（4） | `biu_object` | **通用对象**：`extendType` / `size` / `type` / `finalizer` / 柔性数组 `biu_field body[]`（§2.2.1） |
| `GC_TYPE_IFACE`（5） | `biu_iface` | **对象 cast / 接口约束视图**：`biu_bytes *vTable`（方法表）+ `biu_object *data`（被包装对象）+ `biu_object *interfaceType`（语言层视图的接口类型，可为 NULL），三者均按子引用遍历（§3.4）；vTable 可为**任意** `biu_bytes`，其头部后引用计数槽（`uint32_t refcount`，位于 `field_index[]` 之前）编码：bit 31 = cache-managed 标志 + 低 31 位引用计数（[type_sys.md](../type_sys.md) §9.2） |

```c
typedef struct
{
    gc_head head;
    uintptr_t value;
} biu_native;

typedef struct
{
    gc_head head;
    size_t size;
    uint8_t value[];      // 分配尺寸：sizeof(biu_bytes) + size
} biu_bytes;

typedef struct
{
    gc_head head;
    size_t size;
    biu_ptr value[];      // 分配尺寸：sizeof(biu_tuple) + size * sizeof(biu_ptr)
} biu_tuple;

typedef struct
{
    gc_head head;
    biu_ptr getter;
    biu_ptr setter;
} biu_ref;

typedef struct
{
    gc_head head;
    uint16_t extendType;  // 扩展类型标识：0 = 普通对象；非 0 = 扩展对象（module 等，见 [layout.md](layout.md) §6）；与 GC 标记无关——全部对象统一遍历（§3.4）
    uint32_t size;        // body 字段数
    biu_ptr type;         // 类型对象引用（extendType == 0 时遍历）
    BIU_FN finalizer;     // 终结器（三参 BIU_FN，见 §2.5 与 call.md §2.2），回收前调用（可为 NULL）
    biu_field body[];     // 分配尺寸：sizeof(biu_object) + size * sizeof(biu_field)
} biu_object;

typedef struct
{
    gc_head head;
    biu_bytes *vTable; // vTable 可为任意 biu_bytes（gc_test 以小 bytes 代 vTable）；计数槽（头部后）uint32_t = cache-managed 标志 + 引用计数（type_sys.md §9.2）
    biu_object *data;
    biu_object *interfaceType; // 语言层接口约束视图的接口类型；手工/旧视图为 NULL
} biu_iface;
```

#### 2.2.1 `biu_object` 的构造形态与 GC 标记

- **普通对象**（`createGCObject` 创建，`extendType == 0`）：`type` 指向类型对象；`body[0..size)` 是 `biu_field` 标记指针数组。
- **扩展对象**（`createInternalObject` 创建，`extendType != 0`）：`type == NULL`、`size == 1`，`body[0]` 存扩展体指针。
- **GC 标记对两者一视同仁**：MARK 阶段对全部 `GC_TYPE_OBJECT` 统一遍历 `type` + `body[0..size)`（§3.4）——`extendType` 与可达性无关。module 对象（`extendType != 0`、`body[0]`=biu_bytes 名、`body[1]`=closure 变量环境，见 [layout.md](layout.md) §6）即依赖此语义。
- **扩展对象约束**：`createInternalObject` 的 `body[0]` 扩展体指针若为**原生指针**（非 GC 对象），统一遍历下该对象在收集期间**不得可达**（否则原生指针被当作 GC 指针遍历，解引用即 UB）；module 对象 `body[0]` / `body[1]` 均为 GC 对象，不受此限（§9）。

### 2.3 `GCType` 枚举对应表

```c
typedef enum
{
    GC_TYPE_NATIVE, // 0
    GC_TYPE_BYTES,  // 1
    GC_TYPE_TUPLE,  // 2
    GC_TYPE_REF,    // 3
    GC_TYPE_OBJECT, // 4
    GC_TYPE_IFACE,  // 5
} GCType;
```

`gc_head.type` 即此枚举；`releaseGCItem` 与标记遍历按此分派（§3.4、§4.2）。

### 2.4 `biu_field` 标记指针（对象字段）

`biu_object.body[]` 的元素是 **标记指针**：指针值 + 2 位 tag 打包在 `uintptr_t` 中。

```c
typedef uintptr_t biu_field;

#define BIU_FIELD_TAG_MASK ((uintptr_t)0b11)
#define BIU_FILED_PTR_MASK ~BIU_FIELD_TAG_MASK

#define biu_field_get_tag(value) ((uintptr_t)(value) & BIU_FIELD_TAG_MASK)
#define biu_field_get_ptr(value) ((uintptr_t)(value) & BIU_FILED_PTR_MASK)
#define biu_field_create(ptr, tag) (biu_field_get_ptr(ptr) | biu_field_get_tag(tag))

typedef enum
{
    FIELD_TAG_COMMON, // 0：普通引用
    FIELD_TAG_CONST,  // 1：常量引用
    FIELD_TAG_REF,    // 2：ref 语义引用
} biu_field_tag;
```

- 取字段指针时须用 `biu_field_get_ptr` **清除低 2 位**（`object_get_field` 宏即此封装）。
- GC 遍历对象 body 时按 `biu_field_get_ptr` 后的指针处理，tag 不参与可达性判定。

### 2.5 函数指针类型 `BIU_FN`

```c
// runtime.h：前置声明 runtime_ctx（完整定义见 call.h），随后定义标准函数接口
typedef struct runtime_ctx runtime_ctx;
typedef biu_ptr (*BIU_FN)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args);
```

- **旧两参格式（`args` + `context`）已弃用并移除**——当前唯一的标准函数接口即上述三参形式。
- `BIU_FN` 同时用作 `biu_object.finalizer`（§2.2）与函数描述对象中的实际函数指针 / 默认值工厂（见 [call.md](call.md) §2；函数描述对象 / 参数描述对象布局见 [type_sys.md](../type_sys.md) §2 / §4）。
- 函数调用协议的完整定义（参数语义、调用方/被调用方职责、`runtime_ctx`、`biu_call`）见 **[call.md](call.md)**。
- **终结器调用形态**（`releaseGCItem`，§4.2）：GC 回收对象时以 `obj->finalizer((runtime_ctx *)context, (biu_ptr)obj, (biu_ptr)state->emptyTuple)` 调用——`ctx` 为 `GCCollect` / `GCLoop` 传入的 `context` 参数**透传**（`runtime_ctx *`；调用方应提供非 NULL 的运行时上下文，终结器可据此访问调用信息；`context` 为 NULL 则终结器收到 NULL，属调用方责任）、`callee` 为被终结的对象本身、`args` 为 `GCState` 持有的固定空 `biu_tuple`（协议要求 args 非 NULL，见 [call.md](call.md) §2.2）。

### 2.6 规划中的模块创建 API

`runtime.h` 声明（尚未实现）：

```c
biu_ptr biu_runtime_create_module(uint32_t size, void *context) asm("biu_runtime$create_module");
```

- 规划用于从编译产物创建运行时 module 对象；`asm` 标签固定导出符号名 `biu_runtime$create_module`（C ABI 无名称修饰）。
- 因含 GNU `asm` 扩展，相关翻译单元需以 **gnu17**（而非严格 c17）编译（见 §6.4）。
- module 对象布局与编译产物入口约定见 [layout.md](layout.md) §6（宏 `BIU_MODULE_*` 定义于 `layout.h`）。

---

## 3. 三色标记算法（修正后语义）

### 3.1 颜色编码表

```c
enum MarkType
{
    GC_UNMARK_0,  // 0 = 周期 0 的白（未标记）
    GC_UNMARK_1,  // 1 = 周期 1 的白（未标记）
    GC_MARKED_0,  // 2 = 周期 0 的黑（本周期已标记）
    GC_MARKED_1,  // 3 = 周期 1 的黑（本周期已标记）
    GC_MARKING = 0b01, // 颜色翻转掩码（低 1 位 = 周期位）
    GC_MARK = 0b10,    // 标记位
};
```

设当前周期计数器为 `cw`（`currentWhite`，取值 0 或 1），则：

| 颜色 | 值 | 判定 |
|---|---|---|
| 白（本周期未标记） | `cw` | `(mark ^ cw) == 0` |
| 灰（待遍历） | `cw ^ GC_MARKING` | `(mark ^ cw) == GC_MARKING` |
| 黑（本周期已标记） | `cw ^ GC_MARK` | `(mark ^ cw) == GC_MARK` |

> **命名说明（重要）**：`currentWhite` 的字段名具有迷惑性——它**不是**「当前白色值」，而是**双缓冲周期计数器**：每轮收集开始时 `cw ^= GC_MARKING` 翻转，白色/灰色随周期互换取值，黑色位（`GC_MARK`）与周期位相互独立。**字段名保持源码原样**，语义以上表为准。

### 3.2 核心判定

- **存活判定（本周期被标记为黑）**：

  ```c
  (mark ^ cw) == GC_MARK    // 即 mark == cw ^ GC_MARK
  ```

- **清扫谓词（回收条件）**：

  ```c
  (mark ^ cw) != GC_MARK && unpin
  ```

  即：本周期**未被标记为黑**（白 / 灰 / 旧黑，§3.5）**且**未 pin 的对象才回收。

- **赋灰**（`gc_gray`，按用户指定语义）：

  ```c
  void gc_gray(GCState *state, biu_ptr ptr)
  {
      if (ptr != NULL && (ptr->gcInfo.mark ^ state->currentWhite) != GC_MARK)
      {
          ptr->gcInfo.mark = state->currentWhite ^ GC_MARKING; // 显式赋灰
          LockFreeEnQueue(state->grayQueue, ptr);
      }
  }
  ```

  对一切**非黑色**对象（白 / 灰 / 旧黑）**显式赋灰并入灰队列**；**黑色对象（本周期已标记）跳过**。

### 3.3 阶段机

```
BLANK → PREPARE → MARK → SWEEP → BLANK
```

每轮 `GCCollect(state, context)` 执行：

1. **翻转周期**：`cw = cw ^ GC_MARKING`（`currentWhite` 更新，全部旧白/旧灰随之变为新周期语义下的旧值）。
2. **PREPARE（`gc_prepare_step`）**：扫描对象登记表（非 PERFECT_HEAP：`objectQueue`；PERFECT_HEAP：`mi_heap_visit_blocks`），对 **`unpin == false`（pinned）的对象重新赋灰并入灰队列**——根对象由此每轮被重标、永不回收（§4.1）。
3. **MARK（`gc_mark_step`）**：从灰队列 BFS——弹出灰对象，**涂黑**（`mark = cw ^ GC_MARK`），再按类型遍历其子引用赋灰（§3.4）；灰队列清空即标记完成。
4. **SWEEP（`gc_sweep_step`）**：遍历对象登记表，对满足清扫谓词（§3.2）的对象调用 `releaseGCItem`（含 finalizer，§4.2）；存活对象进入新登记表（非 PERFECT_HEAP 为对象交换，PERFECT_HEAP 为堆内原地处理，§5）。
5. 回到 BLANK。

### 3.4 灰队列不变量与子引用遍历规则

**灰队列不变量**：灰队列（`grayQueue`）中**每个元素必为灰色**（`mark == cw ^ GC_MARKING`）。`addGCItem`（§4.3）、PREPARE（pinned 对象）与 `gc_gray` 三个入队入口都先赋灰再入队；MARK 弹出后立即涂黑，出队元素不再是灰色但已离开队列——不变量始终成立。

MARK 阶段按类型遍历子引用（全部经 `gc_gray` 赋灰入队）：

| 类型 | 子引用 |
|---|---|
| `GC_TYPE_TUPLE` | `value[0..size)` 全部元素（按「哨兵[原始值] → 墓碑 tag[原始值] → 掩码 → NULL[掩码后] → gc_gray」五步顺序处理，见下） |
| `GC_TYPE_REF` | `getter`、`setter` |
| `GC_TYPE_OBJECT` | `type` + `body[0..size)` 各字段（经 `biu_field_get_ptr` 取指针）；与 `extendType` 无关——全部对象统一遍历（§2.2.1） |
| `GC_TYPE_IFACE` | `vTable`、`data`、`interfaceType` |
| `GC_TYPE_NATIVE` / `GC_TYPE_BYTES` | 无（值语义，不持 GC 引用） |

**tuple 槽位处理顺序（哨兵 → 墓碑 → 掩码 → NULL → gc_gray）**：`gc_mark_step` 的 `GC_TYPE_TUPLE` 分支对**每个槽位**按以下固定顺序处理（接口描述表在 tuple 槽位存放 `biu_field`——低 2 位为 tag，见 [type_sys.md](../type_sys.md) §12；该顺序同时满足 `biu_call` 装配期全 F 哨兵、hash_map 墓碑（[hash_map.md](hash_map.md)）与 tagged-NULL 三种槽位值）：

1. **哨兵判断（基于原始未掩码值）**：`value[i] == BIU_PTR_UNFILLED`（全 F，`(biu_ptr)UINTPTR_MAX`）→ 跳过本槽位。该值用于 `biu_call` 装配期标记 tuple 槽位「未填」（见 [call.md](call.md) §4.1 步骤 4），绝非合法 GC 指针——mm 堆分配按 8 字节对齐，`0xFF..FF` 不可能是堆内地址。**必须先用原始值判断**：掩码会破坏全 F 哨兵模式（`0xFF..FF & ~0b11 = 0xFF..FFFC` 既非 NULL 也非哨兵），若先掩码再判哨兵会误入 `gc_gray`，对垃圾指针解引用即 UB。
2. **墓碑 tag 排除（基于原始未掩码值）**：`biu_field_get_tag(value[i]) == BIU_TUPLE_TAG_TOMBSTONE`（tag = 2）→ 跳过本槽位。墓碑槽位**不是指针**：低 2 位为 tag=2，高 32 位是 hash_map 的跳过数量（见 [hash_map.md](hash_map.md) §墓碑），掩码后会成为垃圾指针（高 32 位 + 低 2 位清零）——**必须先按 tag 排除再掩码**。该 tag 由 hash_map 删除操作写入（`BIU_HASH_MAP_TOMB_VALUE`），与 body 槽位的 `FIELD_TAG_CONST/REF`（tag 1/2）是**两套独立约定**（`BIU_TUPLE_TAG_TOMBSTONE` 定义于 runtime.h，见 §2.4）。tag=2（= `FIELD_TAG_REF`）在 tuple 槽位**零使用**（grep 佐证：src 仅 runtime.h 定义、测试仅写 body 槽位）→ 本步对既有 tuple 取值（tag 0 裸指针 / tag 1 `FIELD_TAG_CONST` 带标记指针 / tag 3 全 F 哨兵）**零行为影响**：tag=1 带标记指针（`test/gc_test.cpp` `GC.TupleSlotBiFieldMarking` 合成用例与 `type_sys.c` 接口描述表填充路径，经 `biu_field_get_tag` 保留约束 tag）掩码后正常标记、不受本步影响（选型说明见 [hash_map.md](hash_map.md) §4.2）。
3. **掩码**：`biu_ptr p = (biu_ptr)biu_field_get_ptr(value[i])`，清除低 2 位 tag（可读写性标记）。
4. **NULL 判断（基于掩码后值）**：`isPtrNone(p)` → 跳过本槽位。NULL 判断必须在掩码**之后**：tag 非 0 的 NULL 指针（如 tag=1 ptr=0 → 原始值 `0b01`，`FIELD_TAG_CONST` tagged-NULL，既有契约）≠ 0，裸值判断会漏判——掩码后为 0 才能正确识别（「先处理掩码再判断是否是 NULL」）。
5. **标记**：`gc_gray(state, p)`。

普通 tuple 槽位存真实 GC 指针（8 字节对齐，低 3 位为 0），掩码透明无副作用。装配中的 `final` 自步骤 4 起经 `callerFrame->value[BIU_FRAME_ARGS]` 挂载、每轮收集可达（见 [call.md](call.md) §4.1），但一经 `createGCTuple` 即入灰队列（`addGCItem`），装配期触发 GC 时 `gc_mark_step` 弹出并遍历 final 自身槽位，未填哨兵仍必被触及；`BIU_FAIL` 后遗弃的 `final`（挂载已复位）亦需约 2 个周期才被回收——两种情形下标记遍历都必须显式跳过哨兵。哨兵仅可能作为 tuple 槽位值被触及，排除逻辑因此置于其唯一出现位置的遍历处（`GC_TYPE_TUPLE` 分支），与 NULL 过滤同构；`gc_gray` 为纯赋灰原语（§3.2 定义即不含哨兵判断），不再感知装配期语义。

### 3.5 旧黑回收（跨周期语义推演）

对象在周期 N 存活（被涂黑 `mark == cw_N ^ GC_MARK`）。周期 N+1 起 `cw` 翻转，若对象**不再可达**：

- 它不在灰队列（上一周期已清空）、未被 PREPARE 重标（未 pin）、MARK 也不再达它 → `mark` 停留在旧黑值；
- 新周期下 `(mark ^ cw) != GC_MARK`（旧黑 ≠ 新黑）→ 若 `unpin == true`，**SWEEP 即回收**——旧黑对象**延迟一个周期回收**，不依赖显式翻白。

两模式（非 PERFECT_HEAP / PERFECT_HEAP）在修正后语义完全统一（§5）。

> **测试基准**：`test/gc_test.cpp`（Catch2，10 用例，oracle 本节）覆盖 cw 翻转生命周期、对象创建字段与初始灰、两周期回收（finalizer 计数）、首轮保护与多周期精确回收（c2/c3/c4）、可达性链与各类型标记传播、pin-unpin 协议、堆占用记账（基线含固定 emptyTuple，见 §6.1）、extendType 统一遍历（module 布局的 GC 语义，§2.2.1）、**tuple 槽位 biu_field 标记顺序回归**（① 全 F 哨兵槽位掩码前排除，不产生 `0xFF..FFFC` 误标；② hash_map 墓碑槽位（tag=2、高 32 位跳过数量）掩码前按 tag 排除，不产生垃圾指针标记；③ tagged 指针槽位（tag=1 `FIELD_TAG_CONST`）掩码后标记存活；④ tagged-NULL 槽位（tag=1 ptr=0 → 原始值 0b01）掩码后 NULL 判断生效不标记不崩溃，见 [hash_map.md](hash_map.md) GC 语义）。终结器为三参 `BIU_FN`（[call.md](call.md) §2.2），每个 GC 用例的每次终结器调用都验证 `ctx` 即 `GCCollect` 传入的 `context`、`args` 非 NULL（GC 以 `(context, obj, emptyTuple)` 调用）。

---

## 4. pin / unpin 与构造协议

### 4.1 pin 语义

- **`unpin == false`（pinned）= 根对象**：PREPARE 每周期将其赋灰入队 → MARK 重涂黑 → 永不回收；同时 sweep 谓词也要求 `unpin == true` 才回收（双保险）。
- **`unpin == true`（未 pin）= 普通对象**：由引用关系决定存活，失联后下一周期回收。

### 4.2 unpin 途径

- **`unpinGCItem(item)`**：宏，直接置 `((biu_ptr)item)->gcInfo.unpin = true`。
- **`object_set_field_unpin(obj, field, item, tag)`**：写字段 + 同时 `unpinGCItem(item)`——**构造完成、首次存入父对象字段时解除保护**的标准写法。

### 4.3 构造协议（首周期保护）

`addGCItem`（非 PERFECT_HEAP）在对象创建时：

```c
#define addGCItem(state, item, pin)                         \
    (item)->gcInfo.unpin = !pin;                            \
    (item)->gcInfo.mark = state->currentWhite ^ GC_MARKING; \
    LockFreeEnQueue(state->objectQueue, (item));            \
    LockFreeEnQueue(state->grayQueue, (item))
```

- 新对象**入灰队列** → 首个收集周期内必被涂黑存活——在「真正构造完成并被其他对象第一次引用」之前不被错误回收（**入队即保护，这是有意设计**）。
- 对象完全构造完成时**显式 unpin**（`object_set_field_unpin` 首次存入父字段 / `unpinGCItem`），此后由引用关系管理。
- 跨周期构造的场景（构造时间超过一个收集周期）须用 `pin=true` 创建，构造完成后 unpin。
- 注意：非 PERFECT_HEAP 下 `pin` 参数只决定初始 `unpin` 位；PERFECT_HEAP 下语义不同（§5）。

### 4.4 `releaseGCItem`（回收执行）

按 `type` 分派释放（尺寸与分配严格一致，保证 mm 记账正确，§7）：

| 类型 | 释放尺寸 |
|---|---|
| NATIVE | `sizeof(biu_native)` |
| BYTES | `sizeof(biu_bytes) + size` |
| TUPLE | `sizeof(biu_tuple) + size * sizeof(biu_ptr)` |
| REF | `sizeof(biu_ref)` |
| OBJECT | 先调用 `finalizer(context, obj, emptyTuple)`（非 NULL 时；`ctx` 为 `GCCollect` / `GCLoop` 传入的 `context` 透传，三参 BIU_FN 调用形态见 §2.5 与 [call.md](call.md) §2.2），再 `sizeof(biu_object) + size * sizeof(biu_field)` |
| IFACE | `sizeof(biu_iface)` |

> **IFACE 分支的 vTable 引用计数接线**（[type_sys.md](../type_sys.md) §9.4）：回收 iface 时，若其 `vTable` 与 `runtime_ctx->vtableCache` 中某条目值**指针等值**（只做指针比较、绝不解引用——sweep 按分配序处理，死亡的非缓存 vTable 可能已先被释放），则 `biu_vtable_release`，rc 归 0 时 `biu_hash_map_remove` 移除条目（save/restore `callerFrame->value[BIU_FRAME_ARGS]` 保护在飞挂载）。
> **context 契约**：GCCollect / GCLoop 的 `context` 在「可能有 iface 被回收」时须为 `runtime_ctx *`（且 `ctx->vtableCache` 非 NULL）；context 为 NULL / 非 runtime_ctx 时仅跳过引用计数维护（条目不删、rc 不减），正确性不受损（缓存命中仍返回正确 vTable）。当前测试面：gc_test 的 iface 全 pin（永不触发本分支）；layout_test 传 NULL（早退）；type_sys_test 新 GC 用例传 `&f.ctx`。

---

## 5. `PERFECT_HEAP` 宏

`gc.h` 中 `// #define PERFECT_HEAP` 默认**关闭**（可解除注释或 `-DPERFECT_HEAP` 编译开启）。

| 维度 | 非 PERFECT_HEAP（默认） | PERFECT_HEAP |
|---|---|---|
| 对象登记 | `objectQueue` 显式登记表 | 无登记表，`mi_heap_visit_blocks` 直接扫描 GC 堆 |
| `addGCItem` | 设 mark/unpin + 双队列入队 | **空操作**：对象由 `mm_alloc*`（calloc 清零）获得 `mark == 0`、`unpin == false` |
| 新对象默认状态 | 灰 + 由 `pin` 参数决定 unpin | **默认 pinned**（`unpin == false`），必须显式 unpin 才可回收 |
| PREPARE / SWEEP | 遍历 `objectQueue` | 在 `mi_heap_visit_blocks` 回调中完成 |
| 前提约束 | — | `GCState` 必须离 GC 堆（默认堆分配，§6.1）；sweep 在 visit 回调内释放块需 bring-up 验证 |

> 修正后的清扫谓词（§3.2）使两模式行为统一：默认模式 `pin=false` 对象与 PERFECT_HEAP 显式 unpin 对象都按「未标记为黑即回收」处理。

---

## 6. `GCState` / `CState` / `GCLoop` 与线程模型

### 6.1 `GCState` 字段表

```c
typedef struct
{
    mm_heap_ptr heap;       // GC 对象堆（独立 mi_heap_t，hook = mmGCHook）
    mm_heap_ptr queueHeap;  // 队列节点堆（hook = NULL）
#ifndef PERFECT_HEAP
    ATOMIC(Queue *) objectQueue; // 对象登记表（见 §8.2；非 PERFECT_HEAP 下 SWEEP 原子换表）
#endif
    Queue *grayQueue;       // 灰队列（工作队列，见 §8.2）
    ATOMIC(uint8_t) stage;          // GCStage（BLANK/PREPARE/MARK/SWEEP）
    ATOMIC(uint8_t) currentWhite;   // 双缓冲周期计数器（§3.1）

    cnd_t gcCond;  mtx_t gcCondMtx;   // mmGCHook 阈值唤醒（分配增长 → 触发收集）
    ATOMIC(size_t) lastSize;          // 上次收集时的堆用量
    ATOMIC(size_t) gcSize;            // 当前堆用量（hook 写入）

    cnd_t loopCond;  mtx_t loopCondMtx; // GCLoop 停止协议（§6.3）

    biu_tuple *emptyTuple;  // 固定的空 biu_tuple（createGCState 时创建并 pin 固定）：
                            // 终结器（biu_object.finalizer）的 args 参数——调用协议要求
                            // args 非 NULL（见 call.md §2.2；无引用方，必须 pin 固定，
                            // 否则两个周期后即被回收）
} GCState;
```

> **`ATOMIC(T)` 宏**：`gc.h` 顶部按语言定义——C 为 `_Atomic(T)`、C++ 为 `std::atomic<T>`（C++20 下 libstdc++ 的 `<stdatomic.h>` 不映射 C 原子类型，故测试以 C++ 包含该头时走 `std::atomic` 分支）。上述字段全部声明为原子类型，`atomic_load/store` 等操作不再落在非原子对象上。

- `GCState` 本身**从默认堆分配**（`mm_default_alloc`），不是 GC 对象；`heap->hook_ctx` 在**任何 GC 堆分配之前**挂好（否则首次分配触发 `mmGCHook` 时解引用 NULL 崩溃，也违反 PERFECT_HEAP「堆上只有 GC 对象」的约束）。
- `createGCState()` 无参：每线程 / 每逻辑单元一个，对象不跨 GCState 共享。
- **`emptyTuple`**：`createGCState` 末尾以 `createGCTuple(ret, true, 0)` 创建并 **pin 固定**（`size == 0`、槽位为空）；`releaseGCState` 无需显式释放（`mm_release_heap` 整体释放 GC 堆）。终结器若将其存入可达位置亦无害（固定单例）。它是 `createGCState` 在 GC 堆上的**第一笔分配**，堆占用记账的基线即包含它。

### 6.2 `mmGCHook` 与收集触发

- `mmGCHook(size, ctx)` 的 `size` 参数 = **操作后 `heap->used` 总量**（mm 层语义，§7.3）。
- 触发条件：`size >= lastSize * 2`（阈值启发式，`lastSize` 初始 0 → 首次分配即触发；属设计如此，非缺陷）→ 写 `gcSize` 并 `cnd_signal(gcCond)`。
- `GCLoop` 收到信号后：`gcSize < lastSize * 2` 则跳过（虚假/滞后信号），否则 `lastSize = gcSize` 并执行 `GCCollect`。

### 6.3 `GCLoop` 与停止协议

- `GCLoop(state, context)` 是**实际执行标记/回收的循环**：先以 1s 轮询窗口等待 `loopCond`（停止信号）；收到即 `cnd_signal(loopCond)` 应答并退出；超时则在 `gcCond` 上等待最多 `GC_MAX_SPAN`（120s），超时/被唤醒后按 §6.2 决定是否 `GCCollect`。
- **停止协议**：`releaseGCState` 先 `cnd_signal(loopCond)`，再**有界** `cnd_timedwait`（1s）等待应答——`cnd_signal` 不排队，无条件 `cnd_wait` 会在 GCLoop 未运行/已退出时永久挂起；因此使用带超时的轮询窗口。
- **C11 线程原语约束**：`cnd_timedwait` / `cnd_wait` **必须持有关联互斥锁**（`mtx_lock` 之后调用）——当前实现全部先 `mtx_lock` 再等待。
- **现状**：当前仍为**单线程直接调用 `GCCollect`** 的使用方式；`GCLoop` 独立线程化及 `releaseGCState` 对 GCLoop 线程的 join 属未来多线程工作（§9）。
- 链接：`cnd_*` 需要 `-pthread`；16 字节原子 CAS 需要 `-latomic`（§8.1）。

### 6.4 编译要求

- GC 相关翻译单元使用 **gnu17**（`-std=gnu17`）：`runtime.h` 的 `asm("biu_runtime$create_module")` 是 GNU 扩展，严格 `-std=c17` 编译失败。module 入口宏（`BIU_MODULE_INIT_FN` / `BIU_MODULE_MACRO_FN`，见 [layout.md](layout.md) §6）同样以 **asm 标签**重命名导出符号（`asm(BIU_MODULE_INIT_SYMBOL(name))` / `asm(BIU_MODULE_MACRO_SYMBOL(name))`，与 `biu_runtime$create_module` 同机制），要求 gnu 方言（测试以 gnu++20 编译）。
- 动态库 `biu_rt` 链接 `mimalloc` 与 `atomic`（`target_link_libraries(biu_rt PRIVATE mimalloc atomic)`），头文件搜索路径含 `src/biu_rt`（`gc.h` 依赖 `runtime.h`）。

---

## 7. mm 封装（内存分配层）

### 7.1 `mm_heap` 结构

```c
typedef struct
{
    ATOMIC(size_t) used;    // 已分配总量记账（原子，见 §7.3）
    mm_hook hook;           // 分配/释放钩子（可为 NULL）
    void *hook_ctx;         // 钩子上下文（GCState*）
    mi_heap_t *impl;        // 底层 mimalloc 堆
} mm_heap;
```

### 7.2 默认堆 vs GC 堆

- **默认堆**（`mm_default_alloc/free/...`）：直接走 `mi_malloc` 等全局 mimalloc API——用于 `GCState` 本身、`mm_heap` 结构等**非 GC 对象**。
- **GC 堆**（`mm_alloc/mm_free/...`）：走 `mi_heap_*` 系列，绑定 `mm_heap->impl`——**只存放 GC 对象**（PERFECT_HEAP 的前提）。
- **队列堆**（`queueHeap`）：也是 `mm_heap`，但 hook = NULL，只存队列节点（§8）。

### 7.3 钩子语义与记账

- `mm_alloc` / `mm_alloc_aligned`：`used += size`（`atomic_fetch_add`），分配成功后调用 `hook(操作后 used 总量, hook_ctx)`。
- `mm_free`：`mi_free` 后 `used -= size`，同样触发 hook。
- `mm_realloc` 系列：按新旧尺寸差增减 `used`。
- `mmGCHook` 即 GC 堆的钩子（§6.2）；队列堆钩子为 NULL（不触发收集）。

---

## 8. 队列（无锁 Michael–Scott）

### 8.1 节点与 16 字节 CAS

```c
typedef struct
{
    struct QueueNode *ptr;   // 后继节点指针
    uintptr_t counter;       // ABA 防护计数（每次推进 +1）
} QueueCountPtr;

typedef struct QueueNode
{
    ATOMIC(QueueCountPtr) next;
    void *data;              // 载荷（GC 对象指针 / 队列内部哨兵为 NULL）
} QueueNode;
```

- `QueueCountPtr` 为 16 字节：`head` / `tail` / `next` 均声明为 `ATOMIC(QueueCountPtr)`，**整个 (ptr, counter) 对作为单一原子单元**，推进都经 `atomic_compare_exchange_strong`（**16 字节 CAS**，CPU 无 `cmpxchg16b` 时回退 libatomic 锁实现）→ 需链接 **`-latomic`**（`biu_rt` 与 `unit_test` 均已链接）。
- counter 不再单独原子：它只在 CAS 的整个 16 字节值中随 ptr 一起读改写（ABA 防护），无独立访问路径。
- `Queue` 结构：`head`（哨兵）、`tail`、`heap`（节点分配堆），`head` / `tail` 亦为 `ATOMIC(QueueCountPtr)`。

### 8.2 两个队列的职责

| 队列 | 用途 |
|---|---|
| `objectQueue`（非 PERFECT_HEAP） | **对象登记表**：`addGCItem` 登记每个对象；PREPARE 扫它找 pinned 对象，SWEEP 遍历它回收/迁移 |
| `grayQueue` | **标记工作队列**：`addGCItem` / PREPARE / `gc_gray` 入队灰色对象，MARK 出队遍历（§3.3） |

### 8.3 算法要点

- **`LockFreeEnQueue`**：分配节点 → 在 `tail` 所指哨兵后 CAS 链入（`tail.ptr->next: {NULL,c} → {n,c+1}`）→ CAS 推进 `tail`；`tail` 落后时先帮推 `tail`（标准 MS 帮助协议）。
- **`LockFreeDeQueue`**：`head` 稳定时——`head == tail && next == NULL` → 空队列返回 NULL；`head == tail && next != NULL` → 帮助推进 `tail` 后重试；`head != tail` → 取 `head.ptr->next` 的 data，CAS 推进 `head` 成功后释放旧头节点并返回；`head` 不稳定则重试。
- **简单版 `EnQueue` / `DeQueue`**（`queue.c`）：非并发用法；`DeQueue` **跳过哨兵**（返回首个真实节点的 data，推进 head 并释放旧头）。GC 路径当前只用 `LockFree*` 版本。
- 哨兵不变量：队列头节点恒为哨兵（`data == NULL`）；`releaseQueue` 仅在 `head == tail`（空）时释放。

> **测试基准**：`test/queue_test.cpp`（Catch2，7 用例 / 1035 断言，oracle 本节）覆盖空队列、FIFO、哨兵复位与复用、releaseQueue 契约及顺序压力。**无跨线程用例**——`LockFree*` 出入队内部的节点分配走 `q->heap`，而 mimalloc 堆仅限创建线程使用，跨线程共享同一队列即未定义行为（§1 单线程隔离模型）。

---

## 9. 已知限制与待办

> 本节的待办事项已统一收录于 [roadmap.md](../roadmap.md)（总表），随实现进度同步更新。

- **PERFECT_HEAP 默认关闭**：开启路径（`mi_heap_visit_blocks` 内释放块）尚未经 bring-up 验证，后续按 §5 注意事项验证后默认开启。
- **GCLoop 尚未独立线程化**：当前单线程直接调用 `GCCollect`；`GCLoop` 独立线程 + `releaseGCState` 负责 join 属多线程工作（§6.3）。
- **多 GCState 扩展**：跨线程共享对象暂不支持（§1 单线程隔离模型）；未来按每线程 GCState 扩展。
- **扩展对象（`createInternalObject`）的 `body[0]` 指针约束**：统一遍历（§3.4）下 `body[0]` 会被当作 GC 指针遍历——若存原生扩展体指针，该对象在收集期间不得可达（或须存放 GC 指针）；module 对象（`body[0]`=biu_bytes、`body[1]`=closure，均为 GC 对象）不受此限。扩展对象机制的后续设计须纳入此约束。
- **`biu_runtime_create_module` 未实现**：仅声明导出符号（§2.6）。
