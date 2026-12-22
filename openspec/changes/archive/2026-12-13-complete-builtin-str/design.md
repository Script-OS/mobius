# Design

## Context

`builtin.Str` 目前只有类型名：`mlir_exp.hpp` 的 `CommonExpId::Str` 仍是 `irLowerUnsupported`，runtime 没有 Str class、`$impl` 载荷或构造函数。`builtin.Int` 已提供可复用的模式：普通 class + `$impl` `biu_bytes` 载荷 + class `body[5]` 成员预填充 + `body[6]` 运算符表（见 [runtime/bigint.md](../../../docs/runtime/bigint.md)）。字符串字面量 token 包含引号与转义原文（`StrRE`），当前编译器没有解码器。迭代协议（[iter.md](../../../docs/grammar/iter.md)）要求对象在 **class 成员索引**中声明 `iter → builtin.Iterator`，迭代器的 class 成员索引声明 `next → Any` / `done → Bool`。

## Goals / Non-Goals

**Goals:**

- 新增可用的 `builtin.Str` class、默认可见导出与 `$impl` UTF-8 载荷。
- 提供 `Str.char` / `Str.order` 类方法，`dup` / `length` / `size` / `iter` 成员方法。
- 通过 `Compare` 提供六个比较运算符；通过独立内部迭代器提供只读 Unicode 迭代。
- 所有用户可调用函数描述名统一为小驼峰。
- 实现单/双引号字符串字面量的转义解码、UTF-8 校验与 lowering。
- 所有非法 Unicode / UTF-8 / 非 Str 输入走严格错误路径；`Str()` 为空串。
- 保持 `builtin.Int`、既有 `__op_table` / class 机制与 ABI 不变。

**Non-Goals:**

- 不实现 `Range`、格式化 / 解析、大小写、正则、Unicode 规范化或 grapheme cluster 计数；`length` 明确计数 **code point**。
- 不支持用户继承 / mixin `builtin.Str`；不提供 Str 的 `Index` / `Neg` 等其它算术 / 索引运算符。
- 不让 `Str` 自身充当迭代器（No `Str.next()` / `done()`）；迭代状态只存在于独立的迭代器对象。
- 不增加字符串与 Int 的隐式转换，或 UTF-16 / Latin-1 表示。
- 不改 tokenizer 的 StrRE；转义语法沿用既有词法。

## Decisions

### D1：新增 `str.c` / `str.h`，UTF-8 规则放共享 `utf8.h`

runtime 侧新增独立模块（类似 `bigint.c`），不把字符串逻辑塞进 `builtin.c`。`src/biu_rt/utf8.h` 提供零依赖的严格 UTF-8 解码 / 编码辅助（C / C++ 均可包含），供 runtime 与前端字面量解码共用，避免两边各写一套规则。

严格规则：拒绝孤立 continuation、过长编码（`C0/C1`）、代理区 `ED A0..BF`、超出 `U+10FFFF`（`F4 90+`）、截断序列与非最短形式。

### D2：`builtin.Str` 的 class / 成员布局与导出

- `builtin_var_enum.h` 尾部追加 `BIU_BUILTIN_STR`（下标 21），`BIU_BUILTIN_COUNT` 21 → 22；`builtin.c` closure 追加 `Str`，`import.hpp` 公开名表追加 `Str`；默认可见。
- Str class 对象容量 `BIU_CLASS_MEMBERS_BASE + 7`（base 8 + 6 个公开类成员 + 1 个隐藏迭代器 class 槽），`extendType == BIU_CLASS_EXTEND_TYPE`、`type → builtin.Class`；类名 `builtin.Str`。
- 实例成员（`body[3]` 索引表，槽序固定）：
  0. `$impl`：`biu_bytes`，UTF-8 字节串；空串长度 0。
  1. `dup`：每实例派生的函数对象。
  2. `length`：每实例派生的函数对象。
  3. `size`：每实例派生的函数对象。
  4. `iter`：每实例派生的函数对象，返回 `builtin.Str.Iterator`。
- 公开类成员（`body[7]` 索引表，值在 `body[8+]`，槽序固定；描述名即该成员的用户可调用函数名）：
  0. `char`：共享类方法 `builtin.Str.char`，`(code: Int) -> Str`。
  1. `order`：共享类方法 `builtin.Str.order`，`(character: Str) -> Int`。
  2. `dup`：实例方法原型 `builtin.Str.dup`，`(count: Int) -> Str`。
  3. `length`：实例方法原型 `builtin.Str.length`，`() -> Int`。
  4. `size`：实例方法原型 `builtin.Str.size`，`() -> Int`。
  5. `iter`：实例方法原型 `builtin.Str.iter`，运行期返回 `builtin.Iterator`；其类成员索引约束必须是 `builtin.Iterator`（迭代协议据此判定 Str 实现 `Iterable`）。函数描述的返回约束写 `Any`——`biu_call` 的接口返回校验只做实例级 duck-type，无法识别方法式 Iterator，实际返回由 `str_iter_native` 保证。
- `body[8 + 6]`（**隐藏槽 14**）存内部迭代器 class 对象（`builtin.Str.Iterator`）；不在类成员索引中暴露。
- `body[5]` 是成员预填充函数：为实例写入空 `$impl`，并从 class 的 `dup` / `length` / `size` / `iter` 原型**派生**带 `self = inst` 的函数对象写入实例槽。派生复用 `biu_func_obj_derive` 的语义（共享描述对象、写 self），但为避免 prefill 期间 `ops` 入口清掉既有错误，str.c 内按相同布局直接构造。
- `body[6]` 是 `__op_table`（长度 `BIU_OP_COUNT`）：登记 `Add`（`builtin.Str.add`）、`Compare`（`builtin.Str.compare`）、`Hash`（`builtin.Str.hash`），其它槽 NULL。`Compare` 不是类成员，只作为运算符表条目存在。

内部迭代器 class（`builtin.Str.Iterator`）：

- `extendType == BIU_CLASS_EXTEND_TYPE`、`type → builtin.Class`，容量 `BIU_CLASS_MEMBERS_BASE + 2`。
- 实例成员：`str`（Any，原 Str 引用）、`pos`（Int，当前 UTF-8 字节偏移）、`next`（派生函数对象）、`done`（派生函数对象）。
- 类成员：`next`（原型 `builtin.Str.Iterator.next`，`() -> Any`）、`done`（原型 `builtin.Str.Iterator.done`，`() -> Bool`）；类成员索引约束分别为 `Any` / `Bool`，使 `biu_iter_done` / `biu_iter_next` 的接口判定成立。
- `body[5]` 是它的 prefill；`body[6]` 为空 `__op_table`；`body[7]` 是 class 成员索引。

公开 API（`str.h`）：

```c
biu_ptr biu_str_class(runtime_ctx *ctx);
bool biu_str_is(runtime_ctx *ctx, biu_ptr obj);
const biu_bytes *biu_str_impl_of(runtime_ctx *ctx, biu_ptr obj);
biu_ptr biu_str_from_utf8(runtime_ctx *ctx, const char *data, size_t len);
biu_ptr biu_str_char(runtime_ctx *ctx, biu_ptr code);
biu_ptr biu_str_order(runtime_ctx *ctx, biu_ptr character);
biu_ptr biu_str_dup(runtime_ctx *ctx, biu_ptr self, biu_ptr count);
biu_ptr biu_str_length(runtime_ctx *ctx, biu_ptr self);
biu_ptr biu_str_size(runtime_ctx *ctx, biu_ptr self);
biu_ptr biu_str_add(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
biu_ptr biu_str_compare(runtime_ctx *ctx, biu_ptr left, biu_ptr right);
bool biu_str_hash32(runtime_ctx *ctx, biu_ptr self, uint32_t *out);
biu_ptr biu_str_iter(runtime_ctx *ctx, biu_ptr self);
bool biu_str_iter_done(runtime_ctx *ctx, biu_ptr it);
biu_ptr biu_str_iter_next(runtime_ctx *ctx, biu_ptr it);
```

`biu_str_create_class(state, classType, funcType, intClass, anyType)` 在 builtin init 中构造 Str class、其公开类成员原型、迭代器 class 与隐藏槽、Str prefill 和 `__op_table`；`builtin.c` 只负责调用与 closure 挂接。

### D3：UTF-8 载荷与构造函数的共同路径

`biu_str_fill_instance(ctx, inst, cls, data, len)` 是唯一的实例填充路径：验证 `data`（已是 UTF-8 的字节）→ 分配 `biu_bytes` 并复制（允许 `len == 0` 与内嵌 NUL）→ 写 `$impl` → 从 class 原型派生并写 `dup` / `length` / `size` / `iter` 四个方法函数对象。`Str()` 的 prefill 用空数据调用它；`biu_str_from_utf8` 先创建实例再调用它；`char` / `dup` / `Add` / 字面量生成字节后也走同一条路径。

`biu_str_impl_of` 只接受 **恰好** `builtin.Str` 实例（`biu_class_of(obj->type) == strClass`），要求 `$impl` 是 `biu_bytes`；是否验证 UTF-8 由调用方决定：

- `size` 只返回 `$impl.size`（O(1)，不做 UTF-8 解码）。
- `length`、`order`、`dup`、`Add`、`Compare`、`Hash`、`iter` 的推进严格验证所需 UTF-8；失败置错。
- `Str()` / `char` / `dup` / `Add` / 字面量构造保证新实例载荷合法。

### D4：方法与错误语义

- `char(code)`：读取 Int 的非负幅值；要求 `<= 0x10FFFF` 且不在 `D800..DFFF`；用 `utf8.h` 编码为 1..4 字节；非 Int / 负数 / 代理 / 越界 → 错误。
- `order(character)`：严格解码首个码点；空串 / 非法 UTF-8 / 非 Str → 错误。为满足“非法 UTF-8 载荷拒绝”，先验证完整载荷再取首码点；代价 O(n) 但语义明确。
- `length(self)`：严格解码并计数全部码点（O(n)）。
- `size(self)`：`$impl.size` 转 Int（O(1)）；不验证 UTF-8。
- `dup(count)`：count 非负、可转为 `size_t`、`len * count` 不溢出且分配成功；`count == 0` 直接返回空串；保留输入。
- `Add`：两个 Str 载荷严格验证；`left.size + right.size` 不溢出；复制后构造新实例；不修改输入。
- `iter(self)`：返回一个新的迭代器实例（`str = self`、`pos = 0`），不改原 Str。
- 所有失败置静态错误哨兵（与 bigint 模式一致），不返回结果；入口不清既有 `ctx->error`（除 ops 入口约定外，本模块不主动清）。

### D5：Compare 协议与六个比较运算符

- `biu_str_compare(left, right)`：严格验证两侧 Str 与 UTF-8；按 **Unicode 码点序列字典序** 比较，返回 `-1` / `0` / `1` 的新 `builtin.Int`。前缀较短者小于较长者，码点序列完全相同才相等。
- `biu_str_compare` 的函数描述名为 `builtin.Str.compare`；`__op_table[BIU_OP_IDX_COMPARE]` 登记 `(Self, Self, fnCompare)`；`biu_compare` 负责六个比较符号到 `Compare` 的分派与 Int 符号到 Bool 的映射，Str 不单独登记六个槽位。
- 非法载荷 / 非 Str → 错误，不返回 Int。

### D6：Hash 协议

`Hash` 返回 `builtin.Int`，算法固定为 **MurmurHash3 x86_32，seed 0**，输入为完整 UTF-8 字节串（空串也合法）。结果 `[0, 2^32)`，与 `$impl` 容量、实例身份、GC 周期无关。`biu_str_hash32` 返回 bool + out，native 包装用 `biu_int_from_u64` 构造 Int。

### D7：只读 Unicode 迭代器

- `Str.iter()` 每次返回一个**新的**迭代器实例；原 Str 只被引用，不被修改。
- 迭代器 `done()`（描述名 `builtin.Str.Iterator.done`）：`pos >= str.$impl.size`；返回 `builtin.Bool.False` / `True` 锚点。
- 迭代器 `next()`（描述名 `builtin.Str.Iterator.next`）：若 `done()` 为真 → 错误；否则从 `pos` 严格解码一个 Unicode 码点，构造仅含该码点的 Str（复用 `biu_str_from_utf8`），更新 `pos += 该码点字节数`，返回该 Str。迭代器实例的 `pos` 是唯一可变状态。
- 多个迭代器各自持有 `pos`，互不影响；`for` 通过既有 `biu_iter_new` / `biu_iter_done` / `biu_iter_next` 驱动。
- `Str` 只在 class 成员索引声明 `iter → Iterator`；迭代器 class 只在 class 成员索引声明 `next → Any` / `done → Bool`，满足 `ops_implements` 的类成员检查。
- 空串迭代器立即 `done() == True`；耗尽后 `next()` 错误。

### D8：字符串字面量 lowering

新增前端解码器（`src/biuc/string_literal.hpp` 或 `mlir_exp.hpp` 内部辅助）：

1. 取 `irExpText(node, 0)` 的带引号原文，剥外层单/双引号。
2. 按 tokenizer 已允许的转义解码：`\\ \' \" \a \b \t \n \v \f \e \r \0`、`\xHH`、`\uHHHH`、`\UHHHHHHHH`。
3. `\xHH` 产生一个原始字节，最终整体交给 `utf8.h` 严格校验（因此可以用多个 `\x` 组合合法序列）；`\u` / `\U` 必须产生合法 scalar，代理 / 越界在编译期报错。
4. 生成 `biu_str_from_utf8(ctx, ptr, len)` 调用；`irStringPtr` 负责 module 级常量（其额外 NUL 不参与长度），显式传 `len` 以支持内嵌 NUL。
5. 解码失败抛出带源码位置的编译错误；`ExpLowering.UnsupportedNodes` 移除 Str，新增非法字面量编译错误用例。
6. 所有会执行含字面量模块的 JIT 符号表加入 `biu_str_from_utf8`（至少 class_runtime / decorator / def / enum / exp_lowering / interface / int 的 map）；新增 `ExpLowering.JitStrLiteral` 或 `ClassRuntime.JitStrMethods` 及 `grammar_test/exp/demo_str.biu`。

### D9：用户可调用函数描述名的小驼峰契约

所有语言层可调用函数使用 `owner.<lowerCamelCase>`，后缀首字符小写、其余词段保持大小写：

- `builtin.Str.char` / `order` / `dup` / `length` / `size` / `iter`
- `builtin.Str.add` / `compare` / `hash`
- `builtin.Str.Iterator.next` / `done`

`builtin.Str.__prefill` 是内部预填充实现，不暴露给语言层调用；C 实现函数使用 C 约定的 snake_case（`biu_str_from_utf8` 等），两者都不属于该小驼峰契约。测试必须逐项断言上述完整描述名，避免实现阶段重新引入 PascalCase。

### D10：测试与文档分层

- 新 `test/string_test.cpp`：class 形状 / 空构造、UTF-8 编解码、char/order、length/size、dup、Add/Compare/Hash、`iter` / `done` / `next`、多迭代器独立、非法载荷 / 非 Str / GC。
- `test/builtin_test.cpp`：closure 22 变量、Str class 实例/类成员、默认可见。
- `test/iter_test.cpp`：真实 Str 的 `Iterable` / `Iterator` 判定与按字符迭代。
- `test/exp_lowering_test.cpp`：字面量 lowering 结构、转义、非法编译期错误、JIT；含 `for c in s` 的端到端。
- 计数相关测试（builtin / iter / ops / import）与 `docs/PROJECT_OVERVIEW.md` 同步。
- 新增 `docs/runtime/string.md`；更新 `docs/builtin.md`、`docs/runtime/runtime.md`、`docs/runtime/layout.md`、`docs/grammar/exp.md`、`docs/grammar/iter.md`、`docs/roadmap.md`。

## Risks / Trade-offs

- **UTF-8 校验在 `length` / `order` / `Add` / `Compare` / `Hash` / 迭代推进上是 O(n)** → 这是正确性代价；`size` 保持 O(1) 且明确不解码，符合用户要求。
- **每个 Str 实例派生 4 个方法函数对象，迭代器实例再派生 2 个** → 增加实例分配但保持“成员方法调用”语义与独立状态；描述对象共享。
- **隐藏迭代器 class 槽位** → 不在类成员索引暴露，但必须由 `string_test` 与 `docs/runtime/string.md` 固化槽位；修改布局要同步 prefill / iter。
- **字面量 `\xHH` 可构造非法 UTF-8** → 解码后整体严格验证，非法序列编译期报错；不做单字节替换。
- **JIT 符号表遗漏 `biu_str_from_utf8`** → 所有含字面量的 JIT 测试会报未解析符号；任务列出全部 map 并跑全量 JIT。
- **函数描述名漂移** → 测试逐项断言 `builtin.Str.*` / `builtin.Str.Iterator.*` 的小驼峰名称；内部 C 函数不参与。
- **`Str` 作为 builtin 导出下标尾追加** → 既有 0..20 下标不变；`builtin_var_enum.h` / `import.hpp` / 计数测试三处必须同步。
- **`Str` 自身不是 Iterator** → 用户不能直接 `s.next()`；必须 `s.iter()` 后使用迭代器，避免在原串上隐式保存可变位置。

## Migration Plan

1. 新增 `utf8.h`、`str.h/.c`，接入 CMake 与 builtin init；同时构造隐藏迭代器 class。
2. 实现 class / prefill / 方法 / Add/Compare/Hash 与迭代器，并补测试。
3. 实现字面量解码与 lowering，更新 JIT 符号表。
4. 更新文档与计数，跑全部单元 / JIT / `openspec validate --strict`。
5. 回滚：移除 Str 导出与 str.c 接入、恢复 `builtin_var_enum` / import / builtin.c 与 lowering，无数据迁移。

## Open Questions

无。
