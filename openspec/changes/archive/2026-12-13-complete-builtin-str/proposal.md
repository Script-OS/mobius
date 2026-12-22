# Proposal

## Why

`builtin.Str` 目前只是类型名占位：runtime 没有 Str class / `$impl` 载荷，字符串字面量在求值 lowering 中仍被标为 `Str（builtin.Str 未定义）`，语言层无法进行文本拼接、比较、长度计算、字符码点转换或按字符迭代。补全 Str 是让文本操作、后续格式化 / 解析 / 正则等能力可用的基础。

## What Changes

- 新增 `builtin.Str` class（默认可见导出）：
  - 实例承载成员 `$impl`，值为 `biu_bytes`，内容为规范 UTF-8 字节串；空字符串的 `$impl.size == 0`。
  - `Str()` 构造空字符串，并为实例安装成员方法。
- 新增类方法：
  - `Str.char(code: Int) -> Str`：把一个 **Unicode scalar value** 编码成 UTF-8 单字符字符串。
  - `Str.order(character: Str) -> Int`：返回首个 Unicode 码点。
- 新增成员方法：
  - `dup(count: Int) -> Str`：重复当前字符串 `count` 次（0 → 空串）。
  - `length() -> Int`：Unicode 码点数量（O(n)，不是字节数）。
  - `size() -> Int`：UTF-8 字节数（O(1)）。
  - `iter() -> Iterator`：返回从首字符开始、**不修改原 Str** 的只读迭代器。
- 新增运算符：
  - `Add`：两个 Str 拼接为新 Str。
  - `Compare`：按 Unicode 码点字典序比较，六个比较运算符（`<` / `<=` / `>` / `>=` / `==` / `!=`）统一经该协议。
  - `Hash`：对 UTF-8 字节做 MurmurHash3 x86_32（seed 0），返回 `[0, 2^32)` 的 Int。
  - `Index` / `Neg` 等其它运算符不为 Str 提供实现。
- 迭代协议：`builtin.Str` 实现 `builtin.Iterable`；`iter()` 每次返回一个独立的 `builtin.Iterator`，`done()` 表示结束，`next()` 返回下一个 Unicode 码点的单字符 Str。多个迭代器互不影响，原 Str 只读；耗尽后调用 `next()` 报错。
- 函数描述名统一小驼峰：本 change 新增的**所有用户可调用函数**使用 `owner.<lowerCamelCase>`——`builtin.Str.char` / `order` / `dup` / `length` / `size` / `iter`，运算符实现 `builtin.Str.add` / `compare` / `hash`，迭代器方法 `builtin.Str.Iterator.next` / `done`。C 实现函数仍按 C 约定使用 snake_case，内部 prefill 不属于用户可调用函数。
- 字符串字面量 lowering：单/双引号字面量解码转义（`\\ \' \" \a \b \t \n \v \f \e \r \0 \xHH \uHHHH \UHHHHHHHH`）后构造 Str；字面量最终字节必须是合法 UTF-8，允许内嵌 NUL。
- 严格错误策略：非法 Unicode scalar（负数 / 代理区 / `> U+10FFFF`）、空串 `order`、非法 UTF-8 载荷、负 `dup` 计数、溢出 / 分配失败、非 Str 操作数一律 `ctx->error` + 无结果；失败不修改输入。
- 同步补齐 builtin 导出计数、公开名表、文档与测试（含 JIT 字符串字面量 / 方法 / 运算符端到端）。

## Capabilities

### New Capabilities

- `builtin-str`: `builtin.Str` 的 UTF-8 表示、类方法 / 成员方法、Add/Compare/Hash 运算符、只读迭代器协议、字符串字面量 lowering、严格错误语义与小驼峰函数描述名契约。

### Modified Capabilities

无。其它 builtin 类型（尤其 `builtin.Int`）的既有行为不变。

## Impact

- **新增**：`src/biu_rt/str.c` / `str.h`（Str class、只读迭代器 class、UTF-8 编解码、方法、Compare/Add/Hash）、`src/biu_rt/utf8.h`（前端与 runtime 共用的严格 UTF-8 校验 / 编码头）、`test/string_test.cpp`、`docs/runtime/string.md`。
- **修改**：`src/biu_rt/builtin.c`（构造 Str class、closure 导出）、`builtin_var_enum.h`（`BIU_BUILTIN_STR`，21 → 22）、`src/biuc/import.hpp`（公开名 `Str`）、`CMakeLists.txt`（str.c）、`src/biuc/mlir_exp.hpp`（`Str` lowering）、JIT 符号表（`biu_str_from_utf8`）、`test/builtin_test.cpp` / `iter_test.cpp` / `ops_test.cpp` / `import_test.cpp` / `exp_lowering_test.cpp` / `class_runtime_test.cpp` 及计数 / 文档；`docs/grammar/iter.md` 增加 Str 迭代示例。
- **不影响**：`builtin.Int` 的 14 个运算符、既有 class / `$impl` 机制、`biu_call_op` 分派模型、GC 布局与 ABI；Str 只新增 builtin 内容对象与一个导出下标。
