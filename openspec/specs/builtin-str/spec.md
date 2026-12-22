# builtin-str Specification

## Purpose

`builtin-str` 定义 Mobius 的 UTF-8 字符串类型：`$impl` 字节载荷、`char` / `order` 类方法、`dup` / `length` / `size` / `iter` 成员方法、`Add` / `Compare` / `Hash` 运算符、只读迭代器协议，以及字符串字面量到 Str 的编译期解码、运行期构造与小驼峰函数描述名契约。

## Requirements

### Requirement: builtin.Str 是默认可见的 UTF-8 字符串 class

`builtin.Str` MUST 为默认可见的 class；`Str()` MUST 创建空字符串。实例 MUST 以 `$impl` 成员承载 `biu_bytes`，其内容 MUST 是规范 UTF-8；空字符串的 `$impl.size` MUST 为 0。实例 MUST 提供 `dup` / `length` / `size` / `iter` 成员方法与 `char` / `order` 类方法，并实现 `builtin.Iterable`。

#### Scenario: 空字符串与默认可见性

- **WHEN** 不导入 builtin 直接求值 `Str()` 并检查结果
- **THEN** 得到一个 `builtin.Str` 实例，`$impl` 是长度 0 的 `biu_bytes`，且 `length()` 与 `size()` 均返回 0

#### Scenario: 方法均可用

- **WHEN** 分别调用 `Str.char(65)`、`Str.order(s)`、`s.dup(2)`、`s.length()`、`s.size()`、`s.iter()`
- **THEN** 六次调用均能找到对应方法并返回各自规定的类型

### Requirement: Str 的用户可调用函数描述名首字母小写

`builtin.Str` 与内部迭代器暴露给语言层的**所有用户可调用函数**描述名 MUST 为 `owner.<lowerCamelCase>`：后缀首字符小写、其余词段保持大小写。内部 prefill 与 C 实现函数（`biu_str_*`）不属于此契约。

#### Scenario: 类方法与成员方法名

- **WHEN** 检查 `builtin.Str` 的类方法与成员方法描述名
- **THEN** 分别为 `builtin.Str.char`、`builtin.Str.order`、`builtin.Str.dup`、`builtin.Str.length`、`builtin.Str.size`、`builtin.Str.iter`

#### Scenario: 运算符实现名

- **WHEN** 检查 Str 的运算符实现描述名
- **THEN** 分别为 `builtin.Str.add`、`builtin.Str.compare`、`builtin.Str.hash`

#### Scenario: 迭代器方法名

- **WHEN** 检查内部迭代器的用户可调用方法描述名
- **THEN** 分别为 `builtin.Str.Iterator.next` 与 `builtin.Str.Iterator.done`

### Requirement: Str.char 从 Unicode 码点创建一个字符

`Str.char(code: Int) -> Str` MUST 把一个 Unicode scalar value 编码为一个 UTF-8 字符并返回新的 Str。负数、代理区 `U+D800..U+DFFF`、大于 `U+10FFFF` 的值、非 Int 输入 MUST 置运行期错误标志且不返回结果。

#### Scenario: ASCII 与多字节字符

- **WHEN** 调用 `Str.char(65)` 与 `Str.char(0x1F600)`
- **THEN** 前者是单字节 `A`（`size() == 1`），后者是 4 字节 UTF-8（`size() == 4`），且 `Str.order` 分别返回 65 与 `0x1F600`

#### Scenario: NUL 是合法字符

- **WHEN** 调用 `Str.char(0)`
- **THEN** 结果 `size() == 1`、`length() == 1`，内部字节为 `0x00`，不是空字符串

#### Scenario: 非法码点被拒绝

- **WHEN** 以 `-1`、`0xD800`、`0x110000` 或非 Int 值调用 `Str.char`
- **THEN** 调用失败并置运行期错误标志，不返回 Str

### Requirement: Str.order 返回首个 Unicode 码点

`Str.order(character: Str) -> Int` MUST 返回字符串中**第一个** Unicode 码点。空字符串、非法 UTF-8 载荷或非 Str 输入 MUST 置运行期错误标志且不返回结果。

#### Scenario: 首码点

- **WHEN** 对 `'éx'` 调用 `Str.order`
- **THEN** 返回 `0xE9`，而不是后续 `x` 的码点

#### Scenario: 空串与非法输入

- **WHEN** 对 `''`、非法 UTF-8 字符串或非 Str 值调用 `Str.order`
- **THEN** 调用失败并置运行期错误标志

### Requirement: length 与 size 分别返回码点数与字节数

`length() -> Int` MUST 返回 Unicode 码点数量，允许 O(n) 复杂度；`size() -> Int` MUST 返回 UTF-8 字节数量，应为 O(1)。两者 MUST NOT 修改实例。

#### Scenario: 多字节字符

- **WHEN** 对 `'é'` 与 `'😀a'` 分别调用 `length()` 和 `size()`
- **THEN** `'é'` 得到 1 与 2，`'😀a'` 得到 2 与 5

#### Scenario: 空串与 NUL

- **WHEN** 对空字符串和 `Str.char(0)` 调用 `length()` / `size()`
- **THEN** 空串为 0 / 0，NUL 字符串为 1 / 1

### Requirement: dup 重复构造新字符串

`dup(count: Int) -> Str` MUST 返回当前字符串重复 `count` 次的新 Str；`count == 0` MUST 返回空字符串。负 count、长度溢出或分配失败 MUST 置运行期错误且不返回结果；原实例 MUST NOT 被修改。

#### Scenario: 正常重复

- **WHEN** 对 `'ab'` 调用 `dup(3)`
- **THEN** 得到 `'ababab'`（`size() == 6`、`length() == 6`），原实例不变

#### Scenario: 零次与非正计数

- **WHEN** 对任意 Str 调用 `dup(0)`，或对 Str 调用 `dup(-1)`
- **THEN** `dup(0)` 返回空字符串；`dup(-1)` 失败并置运行期错误标志

### Requirement: Add 拼接两个字符串

`Add` MUST 把两个 Str 的 UTF-8 字节按左、右顺序拼接为一个新 Str；任一侧不是 Str 或分配失败 MUST 置运行期错误且不返回结果。`builtin.Str` MUST NOT 提供其它算术或索引运算符；比较由独立的 `Compare` 要求覆盖。

#### Scenario: 拼接与空串

- **WHEN** 求值 `'abc' + 'def'` 与 `'' + 'x'`
- **THEN** 分别得到 `'abcdef'` 与 `'x'`，且输入实例不被修改

#### Scenario: 非 Str 与未实现运算符

- **WHEN** 求值 `'a' + 1`，或对 Str 求值 `Neg` / `Index`
- **THEN** 运算失败并置运行期错误标志，不返回结果

### Requirement: Str 经 Compare 提供六个比较运算符

`builtin.Str` MUST 通过 `Compare` 协议实现 `<`、`<=`、`>`、`>=`、`==`、`!=`。`Compare(left, right)` MUST 按 Unicode 码点序列的字典序返回负数 / 零 / 正数 Int：前缀较短者小于较长者，码点序列完全相同才相等。非法 UTF-8 或非 Str 操作数 MUST 置运行期错误且不返回结果。

#### Scenario: 字典序与相等

- **WHEN** 比较 `'a'` / `'b'`、`'abc'` / `'abd'`、`'ab'` / `'abc'`、`'é'` / `'é'`、`'é'` / `'e'`
- **THEN** 依次得到小于、小于、小于、相等、大于；六个比较运算符据此返回对应的 `builtin.Bool`

#### Scenario: 比较错误

- **WHEN** 以非 Str 操作数或非法 UTF-8 载荷求值任一比较运算符
- **THEN** 运算失败并置运行期错误标志

### Requirement: Str 提供只读 Unicode 迭代器

`builtin.Str` MUST 实现 `builtin.Iterable`；`iter()` MUST 每次返回一个从首字符开始的新迭代器。迭代器 MUST 实现 `builtin.Iterator`：`done()` 返回 `builtin.Bool` 表示是否耗尽，`next()` 返回下一个 Unicode 码点的**单字符 Str**。迭代 MUST NOT 修改原 Str；多个迭代器 MUST 相互独立；耗尽后调用 `next()` MUST 置运行期错误。

#### Scenario: for 按字符迭代

- **WHEN** 对 `'aé😀'` 执行 `for c in s`
- **THEN** 依次得到三个单字符 Str（`a`、`é`、`😀`），每次 `length() == 1`，且原 Str 的 `length()` / `size()` 不变

#### Scenario: 空串与耗尽

- **WHEN** 对 `''` 取迭代器并调用 `done()`，或对已耗尽迭代器再调用 `next()`
- **THEN** 空串的 `done()` 为 `True`；耗尽后的 `next()` 失败并置运行期错误标志

#### Scenario: 多个迭代器独立

- **WHEN** 对同一 Str 调用两次 `iter()` 并交错推进
- **THEN** 两个迭代器各自从首字符开始，位置互不影响

### Requirement: Hash 对 UTF-8 字节返回稳定 32 位 Int

`Hash` MUST 返回 `[0, 2^32)` 范围内的 `builtin.Int`，算法为 MurmurHash3 x86_32（seed 0），输入为完整 UTF-8 字节串。数学内容相同的 Str MUST 得到相同哈希；哈希 MUST 与 `$impl` 容量、实例身份与 GC 周期无关。

#### Scenario: 范围与相等性

- **WHEN** 对空串、ASCII、多字节与含 NUL 的 Str 分派 `Hash`
- **THEN** 每次结果都是非负 Int 且小于 `2^32`；内容相同的两个实例哈希相等

#### Scenario: 稳定性与错误输入

- **WHEN** 对同一 Str 连续分派 `Hash` 或经历两轮 GC 后再次分派；或以非 Str 分派
- **THEN** 前者每次哈希相同；非 Str 失败并置运行期错误标志

### Requirement: 字符串字面量构造 Str 并严格校验 UTF-8

源码中的单/双引号字符串字面量 MUST 降级为 `builtin.Str`。编译器 MUST 解码 `\\`、`\'`、`\"`、`\a`、`\b`、`\t`、`\n`、`\v`、`\f`、`\e`、`\r`、`\0`、`\xHH`、`\uHHHH`、`\UHHHHHHHH`，并把最终字节序列校验为 UTF-8；允许内嵌 NUL。非法码点或非法 UTF-8 字节序列 MUST 在编译期报错。

#### Scenario: 基本字面量与转义

- **WHEN** 求值 `'a\n\t\x41\u0041'`
- **THEN** 得到包含 `a`、换行、制表、`A`、`A` 的 Str；`'\xC3\xA9'` 得到 `'é'`

#### Scenario: 内嵌 NUL 与空字面量

- **WHEN** 求值 `'\0'` 与 `''`
- **THEN** 前者 `size() == 1`、`length() == 1`；后者是空字符串

#### Scenario: 非法字面量在编译期失败

- **WHEN** 编译包含 `'\uD800'`、`'\U00110000'` 或 `'\xFF'` 的源码
- **THEN** 编译期报错，不生成运行期 Str

### Requirement: 非法载荷与对象生命周期

所有需要解码、比较、重复、拼接或迭代 Str 字节的操作 MUST 拒绝非 Str 值、`$impl` 非 `biu_bytes` 或载荷不是合法 UTF-8 的实例；`size()` 只读取 `$impl.size`，不承诺验证完整 UTF-8。失败 MUST 置运行期错误、不返回结果且不修改输入。Str class、方法原型、运算符实现与字面量构造入口 MUST 在至少两轮完整 GC 后保持可用。

#### Scenario: 畸形载荷被拒绝

- **WHEN** 宿主构造 `$impl` 为缺失 / 非 bytes / 非法 UTF-8 的 Str 实例并调用任一需要解码的方法或运算符
- **THEN** 调用失败并置运行期错误标志

#### Scenario: 两轮 GC 后仍可用

- **WHEN** 对同一 Str 执行 `length`、`Compare`、`Add`、`Hash`，并创建迭代器取一个字符，经两轮完整 GC 后再次执行
- **THEN** 结果与 GC 前一致，且 class / 方法 / 运算符 / 迭代器均仍可解析
