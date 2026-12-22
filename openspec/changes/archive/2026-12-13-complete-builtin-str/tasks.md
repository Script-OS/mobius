# Tasks

## 1. UTF-8 core and Str class

- [x] 1.1 新增 `src/biu_rt/utf8.h`（严格 UTF-8 解码 / 编码辅助，C/C++ 共用）与 `test/string_test.cpp` 的 `Str.Utf8` 用例，覆盖 ASCII、多字节、NUL、过长编码、代理区、越界、截断；验证 `ctest --test-dir build -R "Str\\.Utf8" --output-on-failure` 通过。
- [x] 1.2 新增 `src/biu_rt/str.h` / `str.c` 与 `CMakeLists.txt` 接线：`builtin.Str` class（容量 `BIU_CLASS_MEMBERS_BASE + 7`）、实例成员 `$impl` / `dup` / `length` / `size` / `iter`、公开类成员 `char` / `order` / `dup` / `length` / `size` / `iter`、隐藏迭代器 class 槽（`body[14]`）、空串 prefill、`biu_str_from_utf8`；在 `builtin_var_enum.h` 尾部追加 `BIU_BUILTIN_STR`（21，count 22）、`builtin.c` 构造并挂入 closure、`import.hpp` 追加公开名 `Str`。验证 `Builtin.StrClass`（5 个实例成员、6 个公开类成员、隐藏迭代器 class、空 `$impl`、默认可见，且六个方法描述名为 `builtin.Str.char` / `order` / `dup` / `length` / `size` / `iter`）与 `Str.FromUtf8`（成功 / 非法 UTF-8 / NUL）通过。
- [x] 1.3 实现 `Str.char(code: Int) -> Str` 与 `Str.order(character: Str) -> Int`，严格拒绝负值 / 代理区 / `>U+10FFFF` / 空串 / 非法 UTF-8；新增 `Str.CharOrder` 用例（ASCII、多字节、NUL、首码点、全部错误路径），验证该用例通过。
- [x] 1.4 实现 `dup(count: Int) -> Str`、`length() -> Int`、`size() -> Int`；`dup` 处理 0 / 负数 / 溢出，`length` 按码点计数且 O(n)，`size` 只读 `$impl.size` 且 O(1)。新增 `Str.LengthSizeDup` 用例，验证通过。

## 2. Operators, iteration, and robustness

- [x] 2.1 实现 `Add` 拼接、`Compare`（Unicode 码点字典序，返回 -1/0/1 Int）与 `Hash`（MurmurHash3 x86_32、seed 0、UTF-8 字节、返回 `[0, 2^32)` Int），装配 `__op_table[Add]` / `__op_table[Compare]` / `__op_table[Hash]`，其余槽位保持 NULL；新增 `Str.AddCompareHash` 用例（拼接、空串、输入不变、六比较符、字典序 / 前缀 / 相等、Hash 范围 / 等值 / 重复 / 非 Str，以及 `builtin.Str.add` / `compare` / `hash` 描述名），验证通过。
- [x] 2.2 实现只读迭代器：`Str.iter()` 返回独立的 `builtin.Str.Iterator`，其 class 成员索引声明 `next → Any` / `done → Bool`，实例成员为 `str` / `pos` / `next` / `done`；`done()` 按字节偏移判结束，`next()` 返回下一个 Unicode 码点的单字符 Str 并推进 `pos`，耗尽后报错。新增 `Str.Iterator`（空串、多字节、NUL、多迭代器独立、原 Str 不变、耗尽后 next 错误，以及 `builtin.Str.Iterator.next` / `done` 描述名）与 `ClassRuntime.JitStrIteration`（`for c in 'aé😀'`）用例，验证通过。
- [x] 2.3 补齐 `Str.Errors` 与 `Str.GC`：非 Str、缺失 / 非 bytes / 非法 UTF-8 `$impl`、分配失败路径；两轮 GC 后 class、方法、Compare/Add/Hash 与迭代器仍可用。验证 `Str.Errors` / `Str.GC` 通过。

## 3. String literals

- [x] 3.1 新增前端字面量解码（引号剥离、`\\ \' \" \a \b \t \n \v \f \e \r \0 \xHH \uHHHH \UHHHHHHHH`），用 `utf8.h` 校验最终字节；非法 scalar / 非法 UTF-8 在编译期报错。新增 `ExpLowering.StrLiteralErrors` 并从 `ExpLowering.UnsupportedNodes` 移除 `Str`，验证用例通过。
- [x] 3.2 实现 `ExpLowering` 的 `Str` lowering：调用 `biu_str_from_utf8(ctx, ptr, len)`（显式长度以支持 NUL），把所有相关 JIT 符号表加入该入口（class_runtime / decorator / def / enum / exp_lowering / interface / int），新增 `ExpLowering.JitStrLiteral` 与 `grammar_test/exp/demo_str.biu`（字面量、转义、`length` / `size` / `dup` / `Add` / `Compare` / `Str.char` / `Str.order` / `for` 迭代）；验证 JIT 用例通过。

## 4. Integration and documentation

- [x] 4.1 更新 `test/builtin_test.cpp`（closure 22 变量 / Str class）、`test/iter_test.cpp` / `test/ops_test.cpp` / `test/import_test.cpp` 的 builtin 计数与公开名表，更新 `test/class_runtime_test.cpp` 的 Str JIT 覆盖；运行全部单元 / JIT 测试与全量 ctest，验证全绿。
- [x] 4.2 更新文档：新增 `docs/runtime/string.md`（表示、class 布局（含隐藏迭代器 class）、UTF-8、方法、Add/Compare/Hash、迭代器、小驼峰函数描述名、字面量、错误/GC），同步 `docs/builtin.md`、`docs/runtime/runtime.md`、`docs/runtime/layout.md`、`docs/grammar/exp.md`、`docs/grammar/iter.md`（Str 迭代示例）、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md` 的变量数 / 覆盖矩阵 / 测试计数 / 行数；验证 `openspec validate "complete-builtin-str" --type change --strict` 为 valid，且文档数字与 `ctest -N` / `wc -l` 一致。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
