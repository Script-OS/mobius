# builtin.Str（UTF-8 字符串）

> 状态：**已实现**。`builtin.Str` class、`$impl` UTF-8 载荷、`char` / `order` 类方法、
> `dup` / `length` / `size` / `iter` 成员方法、`Add` / `Compare` / `Hash` 运算符、
> 只读 Unicode 迭代器与字符串字面量 lowering。
>
> 相关：[builtin.md](../builtin.md) §3（导出变量）、[iter.md](../grammar/iter.md)
> （迭代协议）、[exp.md](../grammar/exp.md) §9（表达式求值）、`src/biu_rt/str.h` /
> `str.c` / `utf8.h`。

---

## 1. 模块与布局

新增 runtime 模块：

| 文件 | 内容 |
|---|---|
| `src/biu_rt/utf8.h` | 严格 UTF-8 解码 / 编码辅助（C / C++ 共用、零依赖） |
| `src/biu_rt/str.h` | Str / 迭代器布局常量与公开 C API |
| `src/biu_rt/str.c` | Str class、方法、运算符、迭代器与预填充 |

> 头文件命名为 `str.h`（不是 `string.h`）：runtime 的 include 路径包含
> `src/biu_rt`，名为 `string.h` 会遮蔽 C 标准库头。

`builtin.Str` 是普通 class（`extendType == BIU_CLASS_EXTEND_TYPE`、`type → builtin.Class`），
实例容量 **5**，class 容量 **`BIU_CLASS_MEMBERS_BASE + 7`（15）**。

### 1.1 实例成员（`body[3]`，槽序固定）

| 槽 | 名称 | 值 |
|---|---|---|
| 0 | `$impl` | `biu_bytes`，规范 UTF-8；空串 `size == 0` |
| 1 | `dup` | 每实例派生的函数对象（成员方法） |
| 2 | `length` | 每实例派生的函数对象 |
| 3 | `size` | 每实例派生的函数对象 |
| 4 | `iter` | 每实例派生的函数对象（返回迭代器） |

### 1.2 公开类成员（`body[7]`，值在 `body[8..13]`）

| 槽 | 名称 / 函数描述名 | 签名 |
|---|---|---|
| 8 | `char` / `builtin.Str.char` | `(code: Int) -> Str` |
| 9 | `order` / `builtin.Str.order` | `(character: Str) -> Int` |
| 10 | `dup` / `builtin.Str.dup` | `(count: Int) -> Str`（实例方法原型） |
| 11 | `length` / `builtin.Str.length` | `() -> Int`（实例方法原型） |
| 12 | `size` / `builtin.Str.size` | `() -> Int`（实例方法原型） |
| 13 | `iter` / `builtin.Str.iter` | `() -> Iterator`（实例方法原型） |

- `char` / `order` 是共享类方法；`dup` / `length` / `size` / `iter` 是原型，实例预填充时
  派生带 `self = inst` 的函数对象。
- `iter` 的**类成员索引约束**是 `builtin.Iterator`（迭代协议据此判定 `Iterable`）；其
  函数描述返回约束实际写 `Any`——`biu_call` 的接口返回校验只做实例级 duck-type，
  方法式 Iterator 只能在类成员级识别；实际返回由 `str_iter_native` 保证是迭代器。
- `body[5]` = Str 成员预填充函数（名 `builtin.Str.__prefill`，内部函数，不属于用户可调用
  函数的小驼峰契约）；`body[6]` = `__op_table`（见 §3）；`body[7]` = 类成员索引。

### 1.3 隐藏迭代器 class（`body[14]`）

内部 class `builtin.Str.Iterator`（不导出）：

- 实例容量 4：`str`（原 Str）、`pos`（Int，UTF-8 字节偏移）、`next`、`done`。
- 类成员：`next`（`() -> Any`）、`done`（`() -> Bool`）；class 成员索引约束分别
  `Any` / `Bool`，使 `biu_iter_done` / `biu_iter_next` 的接口判定成立。
- 方法描述名：`builtin.Str.Iterator.next` / `builtin.Str.Iterator.done`。
- `Str` class 的隐藏槽 `body[14]` 持有该 class；不进入类成员索引。

## 2. 构造与预填充

- `Str()`：`biu_new` 调用 Str prefill，写入空 `$impl` 并派生四个实例方法。
- `biu_str_from_utf8(ctx, data, len)`：校验 UTF-8 → 创建实例 → `$impl` 复制字节
  （允许 `len == 0` 与内嵌 NUL）→ 派生方法。返回对象未 pin。
- `$impl` 内容必须为规范 UTF-8；顶层 API 拒绝非法序列。
- `$impl` 缺失 / 非 `biu_bytes` 时，需要载荷的操作置错；`size()` 只读取
  `$impl.size`，不承诺验证完整 UTF-8。

## 3. 方法

| 方法 | 语义 | 错误 |
|---|---|---|
| `char(code)` | 把 Unicode scalar 编码成单字符 Str（1..4 字节） | 负数 / 代理区 / `>U+10FFFF` / 非 Int |
| `order(character)` | 严格解码并返回第一个码点 | 空串 / 非法 UTF-8 / 非 Str |
| `length()` | 严格解码并计数 Unicode 码点，O(n) | 非法 UTF-8 / 非 Str |
| `size()` | `$impl.size`，O(1)，不解码 | 非 Str / 非 bytes |
| `dup(count)` | 重复 `count` 次；0 → 空串 | 负数 / 长度溢出 / 分配失败 / 非法 UTF-8 |
| `iter()` | 新建独立迭代器（`pos = 0`） | 非法 UTF-8 / 非 Str |

## 4. 运算符

`__op_table`（长度 `BIU_OP_COUNT`）只登记：

| 索引 | 描述名 | 协议 |
|---|---|---|
| `BIU_OP_IDX_ADD` | `builtin.Str.add` | `(Self, Self) -> Self`，UTF-8 字节拼接 |
| `BIU_OP_IDX_COMPARE` | `builtin.Str.compare` | `(Self, Self) -> Int`，Unicode 码点字典序；前缀较短者更小 |
| `BIU_OP_IDX_HASH` | `builtin.Str.hash` | `(Self) -> Int`，MurmurHash3 x86_32（seed 0，UTF-8 字节），`[0, 2^32)` |

六个比较运算符（`<` / `<=` / `>` / `>=` / `==` / `!=`）经 `biu_compare` 映射到 `Compare`，
不单独占槽位。Str 不提供 `Index` / `Neg` 等其它运算符。

## 5. 只读 Unicode 迭代器

- `Str` 实现 `builtin.Iterable`（class 成员索引 `iter → Iterator`）。
- `iter()` 每次返回**新的** `builtin.Str.Iterator`；多个迭代器各自持有 `pos`，互不影响。
- `done()`：`pos >= str.$impl.size`，返回 `builtin.Bool`。
- `next()`：严格解码 `pos` 处一个码点，构造仅含该码点的 Str，`pos += 码点字节数`，
  返回该 Str。`pos` 是迭代器唯一可变状态；原 Str 只读。
- 空串迭代器立即 `done() == True`；耗尽后 `next()` 置错。
- `for c in s` 通过既有 `biu_iter_new` / `biu_iter_done` / `biu_iter_next` 驱动。

## 6. 字符串字面量

`CommonExpId::Str` 在 `src/biuc/mlir_exp.hpp` 中解码为 `biu_str_from_utf8(ctx, ptr, len)`：

- 剥外层单/双引号；支持 `\\ \' \" \a \b \t \n \v \f \e \r \0 \xHH \uHHHH \UHHHHHHHH`。
- `\xHH` 产生原始字节，最终整体交给 `utf8.h` 严格校验（可用多个 `\x` 组合序列）。
- `\u` / `\U` 必须是合法 Unicode scalar；代理 / 越界 / 非法 UTF-8 在编译期报错。
- `irStringPtr` 的额外 NUL 不参与长度；显式传 `len`，支持内嵌 NUL。
- JIT 符号表加入 `biu_str_from_utf8`；`grammar_test/exp/demo_str.biu` 覆盖字面量、转义、
  方法、比较、拼接与 `for` 迭代。

## 7. 错误与 GC

- 入口不清既有 `ctx->error`；失败置静态错误哨兵、返回 `NULL` / `false`，不修改输入。
- 非法 Unicode / UTF-8 / 非 Str / 非 bytes / 长度溢出 / 分配失败 → 错误。
- Str class、方法原型、运算符实现、迭代器 class 与字面量构造入口在至少两轮 GC 后仍可用。
- 返回的新 Str / Int 未 pin（与 `biu_int_*` 一致），调用方须在下一次分配前挂接。

## 8. 测试

新增 `test/string_test.cpp`：

| 用例 | 覆盖 |
|---|---|
| `Str.Utf8` | ASCII / 多字节 / NUL / 过长 / 代理 / 越界 / 截断 / 编码 |
| `Str.FromUtf8` | 空串 / NUL / 多字节 / 非法 UTF-8 |
| `Builtin.StrClass` | class 形状、5 实例 / 6 类成员、隐藏迭代器 class、描述名、`Str()` |
| `Str.CharOrder` | ASCII / 多字节 / NUL / 首码点 / 全部错误路径 |
| `Str.LengthSizeDup` | 码点数 / 字节数 / 重复 / 负数 / 零 |
| `Str.AddCompareHash` | 拼接、六比较符、字典序、Hash 范围 / 等值 / 错误、描述名 |
| `Str.Iterator` | 空串 / 多字节 / NUL / 多迭代器 / 耗尽 / 原 Str 不变 / ops 三原语 |
| `Str.Errors` | 非 Str / 缺失 / 非 bytes / 非法 UTF-8 |
| `Str.GC` | 两轮 GC 后方法 / 运算符 / 迭代器 |

JIT：`ClassRuntime.JitStrIteration`（`Str.char` + `for`）、`ExpLowering.JitStrLiteral`
（字面量 / 转义 / 方法 / 比较 / 拼接 / `for`）、`ExpLowering.StrLiteralErrors`（编译期拒绝）。
