# 迭代协议（Iterable / Iterator）

> 状态：**已实现**（`builtin.Iterable` / `builtin.Iterator` 两个接口对象、运行期三原语
> `biu_iter_new` / `biu_iter_done` / `biu_iter_next`、`for` 语句的驱动代码）。
> 相关：[loop.md](loop.md)（`forStmt` 语法与代码生成）、[../builtin.md](../builtin.md) §3
> （导出变量表）、[../type_sys.md](../type_sys.md) §12（接口对象布局）、
> `src/biu_rt/builtin_var_enum.h`（下标契约）、`src/biu_rt/ops.h` §12（原语契约）。

---

## 1. 两个接口

迭代协议由两个 builtin 接口描述，它们是 builtin 模块的第 16 / 17 个导出变量
（`BIU_BUILTIN_ITERABLE` / `BIU_BUILTIN_ITERATOR`，尾部追加，既有 0..15 的下标不变）：

| 接口 | 成员 | 成员「约束」槽（= 返回值类型） | 含义 |
|---|---|---|---|
| `builtin.Iterable` | `iter` | `builtin.Iterator` | 取该对象的实际迭代器 |
| `builtin.Iterator` | `next` | `Any` | 取下一个元素 |
| `builtin.Iterator` | `done` | `builtin.Bool` | 迭代是否**已经结束**（`True` = 结束） |

三个成员都是**零参数方法**。接口对象本身按 [../type_sys.md](../type_sys.md) §12 的布局构造：
`biu_object`、`extendType = BIU_INTERFACE_EXTEND_TYPE`、`type → builtin.Interface`、
`body[0]` = 完整类型名（`builtin.Iterable` / `builtin.Iterator`）、
`body[1]` = 描述表（`biu_tuple`，长度 2 的倍数：`value[2k]` = 成员名 `biu_bytes`、
`value[2k+1]` = `biu_field_create(约束, FIELD_TAG_CONST)`）、
`body[2]` = 方法参数签名表（两个接口都是零参数方法，每项为空参数表）。

### 1.1 方法成员的返回约束与参数签名

接口方法成员在描述表中的约束槽写**返回值类型**（`next → Any`、`done → Bool`、
`iter → Iterator`）；方法参数表另存在 `body[2]`（这里每项都是空表，因为三个方法都无参数）。
实例级判定（`biu_obj_is_type`）对方法成员检查实例成员是否为函数对象，并按参数数量/名字、
默认值、参数逆变、返回协变和 `Self` 解析比较完整签名；因此内建容器的 `iter` 与迭代器的
`next` / `done` 现在可以直接通过实例级接口判定。

协议原语仍按**两级**判定「obj 是否实现某接口」（`ops.c` 的 `ops_implements`）：

| 顺序 | 检查 | 比较的是 |
|---|---|---|
| ① | `biu_obj_is_type(ctx, obj, iface)` | 实例成员的**值** ↔ 属性约束 / 完整方法签名（字段式与方法式成员） |
| ② | `biu_type_is_type(ctx, class_of(obj), iface)` | 类成员索引表的**约束** ↔ 接口约束（class/type 侧既有兼容路径，`type_sys.c` 的 `biu_type_interface_check`） |

任一为真即视为实现。① 是普通实例的主路径；② 继续为类成员索引仍能表达接口约束的内建
容器与 class/type 侧判定提供兼容，故 `for` 的迭代对象/迭代器既可按完整方法签名通过，
也可按类成员表声明「`next` 的约束是 `Any`、`done` 的约束是 `Bool`」通过。

### 1.2 用 `interface` 声明这两个接口

**接口**和**类**都已可用（[interface.md](interface.md)、[class.md](class.md)），普通类
可通过 `C()` 实例化。下面的写法与 builtin 的两个接口对象**结构等价**：

```biu
interface Iterator:
    def next() -> Any
    def done() -> Bool

interface Iterable:
    def iter() -> Iterator
```

| 维度 | `builtin.*` | 源码 `interface` | 是否一致 |
|---|---|---|---|
| 成员名 | `next` / `done`；`iter` | 同 | ✓ |
| 约束槽（= 返回值类型） | `Any` / `Bool`；`builtin.Iterator` | `Any` / `Bool`；`Iterator` | ✓ |
| 方法签名表 | 两个零参数方法的空参数表 | 同 | ✓ |
| 成员 tag | 全部 `FIELD_TAG_CONST`（`mkIfaceDesc` 硬编码） | `iFunc` 恒只读 → `FIELD_TAG_CONST` | ✓ |
| 对象形状 | `type → builtin.Interface`、`extendType = 7`、`body[0]` 名、`body[1]` 描述表、`body[2]` 签名表 | 同 | ✓ |

**结构等价 ≠ 同一个对象**。有三点要注意：

1. `body[0]` 存的是**裸名** `"Iterator"`（builtin 是 `"builtin.Iterator"`）——仅影响内省显示。
2. 模块级声明会**遮蔽**同名内置导出变量。`biu_iter_new` 判定时用的是
   `biu_builtin_var_at` 的**内置锚点**，所以自定义接口对象要驱动 `for` 并不参与判定；
   该流程检查的是 `builtin.Iterable` / `builtin.Iterator` 锚点，成员名与方法签名必须与其
   一致：`next() -> Any`、`done() -> Bool`、`iter() -> Iterator`。
3. 用户类实例可以定义同名方法并用完整方法签名通过接口判定；方法体可以通过小写 `self`
   读取实例状态，因此按实例保存迭代位置的用户类迭代器不再受“没有隐式 self”阻碍。
   `self` 仍不是接口方法签名的一部分（不增加参数），`for` 仍要求 `iter` / `next` / `done`
   的接口签名与 builtin 锚点一致。

---

### 1.3 builtin.Str 的只读迭代器

`builtin.Str` 是首个**真实**实现 `Iterable` 的 builtin 类型（见 [runtime/string.md](../runtime/string.md) §5）：

- `Str.iter()` 每次返回一个新的内部 `builtin.Str.Iterator`；原 Str 只读，迭代状态只在迭代器的 `pos` 中。
- 迭代器 method 的函数描述返回约束与 class 成员索引都声明 `next → Any`、`done → Bool`，方法签名表为零参数；`next()` 返回下一个 Unicode 码点的**单字符 Str**，`done()` 在 `pos >= $impl.size` 时为 `True`。
- 空串立即结束；耗尽后调用 `next()` 报错；多个迭代器互不影响。

```biu
for c in 'aé😀':
    # c 依次是 'a'、'é'、'😀'，每次为单码点 Str
    pass
```

`for` 仍走 `biu_iter_new` → `biu_iter_done` → `biu_iter_next` 三原语，不新增生成期特例。

### 1.4 builtin.List 的迭代器

`builtin.List` 的 `iter()` 返回内部 `builtin.List.Iterator`（`list` / `pos`）；`next()` 返回当前位置元素并前移，`done()` 按当前 `$size` 判断。List 的 `iter` 是实例方法，函数描述返回约束为 `builtin.Iterator`，可经实例级完整签名判定实现 `Iterable`；`for x in list` 走同一三原语。

```biu
for x in List{Int}():
    # 空 List 立即结束
    pass
```

### 1.5 builtin.Dict 的迭代器

`builtin.Dict` 的 `iter()` 返回隐藏的 `builtin.Dict.Iterator`（`dict` / `pos`）；`next()` 按插入顺序返回 key，`done()` 在 hash map 无更多活条目时结束。`for k in dict` 走同一三原语；迭代期间修改 Dict 未定义。

```biu
let d: Any = Dict{Int, Str}()
for k in d:
    pass
```

## 2. 运行期三原语（`ops.h` §12）

`for` 的代码生成只发射三次固定调用，全部按「对象 + 方法」在 C 侧闭合——生成代码里
没有任何方法名字符串常量、也没有成员名查找。

| 原语 | 签名 | 语义 |
|---|---|---|
| `biu_iter_new` | `biu_ptr (ctx, obj)` | 取迭代器：`obj` 实现 `Iterator` → 原样返回；否则实现 `Iterable` → 调一次 `iter()`；都不满足 → 置错 + `NULL` |
| `biu_iter_done` | `bool (ctx, it)` | 调 `it.done()` 并**严格真值化**：恰为 `builtin.Bool.True` → `true`、`.False` → `false`、其它 → 置错 + `false`；`it == NULL` → 直接 `true`（见下） |
| `biu_iter_next` | `biu_ptr (ctx, it)` | 调 `it.next()`，返回元素（`Any`，可为 `NULL` = `builtin.None`） |

三条纪律：

1. **`iter()` 只调一次**：在进入循环**之前**（[loop.md](loop.md) §4 的入口块），结果存进
   一个**隐藏帧槽**（不绑名字、语言层不可见），之后每轮只看这个槽。
2. **`self` 槽只读、不复制函数对象**：函数对象的 `body[BIU_FUNC_OBJ_SELF_FIELD]` 在
   **初始化**时填充（实例构造路径 `biu_new` 给 `__init__` 挂实例，`type_sys.c` §7），
   调用过程（`biu_call`）只读取它来解析 `Self` 约束、**从不修改**。因此本组原语直接调用
   成员取到的**那个**函数对象——既不复制，也不写 self 槽
   （`[iter]` 的 `Iter.NoFunctionObjectCopy` / `Iter.SelfSlotReadOnly` /
   `Iter.SelfStaysUnsetWhenUninitialized` 守护这条不变量）。
3. **`done == true` 表示结束**：`for` 的条件块把 `biu_iter_done` 的结果直接当
   `cf.cond_br` 的条件，**真 → 退出**。

### 2.1 为什么 `it == NULL` 判「已结束」

`biu_iter_new` 失败（对象不满足任一接口、缺方法、成员不是函数对象、`iter()` 调用失败）时
返回 `NULL` 并置 `ctx->error`，但生成代码不在语句之间检查错误——它会继续进入条件块。
若此时 `biu_iter_done(NULL)` 返回 `false`，循环就会对着 `NULL` 反复调 `next()`，形成
**死循环**。因此 `biu_iter_done` 对 `NULL` 直接返回 `true`：循环立刻退出，错误仍由
`biu_iter_new` 留在 `ctx->error` 上（ops.h §8 的「只置不清」纪律）。

### 2.2 错误文案（`ctx->error` 非空，运行期语义）

| 情形 | 触发点 |
|---|---|
| 不满足 `builtin.Iterable` / `builtin.Iterator` 约束 | `biu_iter_new` |
| `iter` / `next` / `done` 成员缺失 | `biu_iter_new` / `biu_iter_done` / `biu_iter_next` |
| 成员存在但不是函数对象 | 同上 |
| `done()` 的返回值不是 `builtin.Bool` | `biu_iter_done` |

---

## 3. `for` 如何驱动协议

```
<入口>: <迭代对象表达式> → biu_iter_new → 存隐藏帧槽 H; cf.br ^cond
^cond : biu_iter_done(H) → cf.cond_br ^exit, ^body        # true（已结束）→ 退出
^body : biu_iter_next(H) → biu_var_def(迭代变量) → 语句体 → cf.br ^cond
^exit :
```

细节见 [loop.md](loop.md) §4/§5：迭代变量是**函数栈帧的局部变量**（`moduleScope = false`
+ 一层块作用域），只在语句体内可见。

---

## 4. 断言入口（测试）

`test/iter_test.cpp`（标签 `[iter]`）用**真实的** builtin init 入口构造 builtin 模块，
因此断言的是仓库里真正生效的接口对象；mock 迭代器 / 可迭代对象由夹具构造（`next` /
`done` / `iter` 三个 mock 函数按类成员表声明约束）。覆盖：接口对象结构与方法签名表（下标、
名字、`extendType`、描述表逐项、零参数签名）、`List` 实例对 `Iterable` / 迭代器对
`Iterator` 的实例级完整签名判定、`biu_iter_new` 三条通路、`done` 的严格真值化、`next`
取值、缺方法 / 非函数对象 / 非 Bool 的错误路径、以及 self 槽纪律（不复制函数对象、不改写
self 槽：初始化填什么调用就读什么）。
