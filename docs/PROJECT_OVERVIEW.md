# Mobius（biuc）项目全景概览

> 本文档基于对当前工作区源码与构建产物的只读调查生成，覆盖项目定位、技术栈、目录结构、整体架构、核心模块、实现状态与已知问题。

---

## 1. 项目概述

**Mobius**（v0.1.0）是一个面向 `.biu` 语言的编译器前端引导工程，当前实现的核心是可执行文件 **`biuc`**。项目名中的 "bootstrap" 表明其定位：先用 C++ 写出第一版编译器（`cbiuc`，即 "C-based biu compiler"），后续在此基础上引导实现语言自身的编译器。

当前阶段的焦点完全在**前端**：一个缩进感知的词法分析器（Tokenizer）加上一套可组合的递归下降/运算符优先级语法规则框架（Parser），目标是把 `.biu` 源码解析成带规则键（RuleKey）与位置信息的 AST，并已内置一套"宏语句"文法（`macro block` / `macro stmt`）作为首批语法规则。**尚无语义分析与代码生成**——`CMakeLists.txt` 中预留了 LLVM 链接位（`${llvm_libs}`），但该变量尚未定义。

当前 `main.cpp` 是一个硬编码的测试驱动：读取 `demo.biu`，打印全部 token，再按内置文法解析并打印 AST 树。

---

## 2. 技术栈与构建系统

| 项目 | 内容 |
|---|---|
| 语言标准 | C++20（`-std=gnu++20`，`#include <bits/stdc++.h>` 风格） |
| 构建系统 | CMake ≥ 3.30 + Ninja |
| 编译器 | GCC 13（g++-13 / gcc-13，Debug 模式 `-g`） |
| 外部依赖 | PCRE2（8 位码宽，UTF-8 模式，链接 `pcre2-8`） |
| 测试框架 | Catch2（v3.14.0，装于 `/usr/local`，`find_package(Catch2)` 链接 `Catch2::Catch2WithMain`；无构建期网络依赖；基础单元测试合并为单一目标 `unit_test`，由 `test/tokenizer_test.cpp`、`test/parser_test.cpp`（parser 引擎）、`test/macro_test.cpp`（宏文法集成）三个源文件组成） |
| 目标产物 | 可执行文件 `biuc`（CMake target 名 `compiler`） |
| 版本宏 | 由 `src/config.h.in` 经 `configure_file` 生成 `build/config.h` |

`CMakeLists.txt` 要点：

```cmake
cmake_minimum_required(VERSION 3.30.0)
project(mobius VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 20)
file(GLOB_RECURSE biuc_src "src/biuc/*.cpp")
list(REMOVE_ITEM biuc_src "${CMAKE_CURRENT_SOURCE_DIR}/src/biuc/main.cpp")
add_library(biuc_core STATIC ${biuc_src})                       # 核心库：全部 src/biuc/*.cpp（不含 main.cpp）
target_link_libraries(biuc_core PUBLIC pcre2-8)
add_executable(compiler src/biuc/main.cpp)                      # 测试驱动可执行文件
target_link_libraries(compiler PRIVATE biuc_core ${llvm_libs})  # llvm_libs 未定义 → 实际仅链接 biuc_core
set_target_properties(compiler PROPERTIES OUTPUT_NAME "biuc")
find_package(Catch2 3 REQUIRED)                             # Catch2 v3.14.0（/usr/local）
include(Catch)
# 基础单元测试合并为单一 target：tokenizer / parser 引擎 / 宏文法集成 → build/unit_test
add_executable(unit_test
    test/tokenizer_test.cpp
    test/parser_test.cpp
    test/macro_test.cpp)
target_link_libraries(unit_test PRIVATE biuc_core Catch2::Catch2WithMain)
catch_discover_tests(unit_test)                             # ctest 逐个注册 64 个用例
# std::u8string / char8_t 打印特化：test/catch2_u8string_maker.hpp（Catch2 StringMaker）
```

> 注：构建目录中的 `compile_commands.json` 与 `CMakeCache.txt` 记录的原始源码路径为 `/home/azurity/projects/toys/mobius-bootstrap/cbiuc-2026-2/`（本工作区为其拷贝）。

---

## 3. 目录结构

```
.
├── CMakeLists.txt            # CMake 构建脚本（项目 mobius v0.1.0，产物 biuc）
├── demo.biu                  # 演示源码：macro block demo + macro stmt dbgStmt
├── src/
│   ├── config.h.in           # 版本宏模板（生成 build/config.h）
│   └── biuc/
│       ├── constants.cpp     # token 正则常量定义（PCRE2 UTF-8 模式串）
│       ├── macro.hpp         # 内置宏文法（macro block / macro stmt + 宏表达式文法）
│       ├── main.cpp          # 测试驱动：token 化 + 解析 demo.biu 并打印 AST
│       ├── parser.hpp        # AST、BlockRule/StmtRule/Expression、节点组合子声明
│       ├── parser.cpp        # BlockRule::parse 与 Expression::parse 实现
│       ├── tokenizer.hpp     # LineStream / Tokenizer / TokenStream 全实现（头文件内联）
│       └── utils/
│           └── regexp.hpp    # PCRE2 薄封装（RegExp、regexp_match、runeCount）
├── test/
│   ├── tokenizer_test.cpp       # 单元测试源（20 用例，oracle: docs/grammar/tokenizer.md）
│   ├── parser_test.cpp          # 单元测试源（parser 引擎 27 用例，oracle: docs/grammar/parser.md，自包含迷你文法）
│   ├── macro_test.cpp           # 单元测试源（宏文法与顶层装配集成 21 用例，oracle: docs/grammar/macro.md + parser.md）
│   └── catch2_u8string_maker.hpp  # Catch2 StringMaker 特化：std::u8string / char8_t 字面量打印（header-only）
│                                # （以上三源文件统一编译为 build/unit_test，共 64 用例）
└── build/                    # Debug+Ninja 构建产物（biuc 二进制、config.h、CTest 日志）
```

---

## 4. 整体架构与数据流

编译前端管线（当前全部为"源码 → 数据结构"的解析阶段）：

```
.biu 源文件
   │  LineStream（逐行读取，转为 u8string）
   ▼
Tokenizer   —— 缩进感知词法分析
   │          生成 token：EndOfFile / Indent / Dedent / EOL / Symbol / Word / Str / Int
   │          处理注释（#…）、REPL 模式、缩进单位推断、错误格式 file:row:col
   ▼
TokenStream —— token 缓冲与分类
   │          缓存 + 任意位置重置（回溯）；Word 子类型判定：
   │          subtype 0 = Identifier，subtype 1 = Keyword（std::set 词表）
   ▼
Parser 规则 —— 组合子语法框架
   │          BlockRule（语句块，缩进多层/单行）
   │          StmtRule（单条语句：规则键 + 根节点 + 可选子块）
   │          Expression（按优先级表 opTable 的表达式解析）
   │          节点组合子：TokenNode / SeqNode / SelectNode / RepeatNode
   ▼
AST（RuleKey = {模块名, 规则名} + subId + 位置 + 子节点，debug() 树状打印）
```

核心设计思想：

- **规则键寻址**：每个 AST 节点携带 `RuleKey{module, rule}` 与 `subId`，语法结构由"规则 + 序号"标识，为后续语义处理保留扩展点。
- **回溯式解析**：`TokenStream` 记录当前位置（`getPos()`/`reset()`），所有组合子失败时复位 token 流，天然支持选择与尝试。
- **`std::any` 分派**：语法规则以 `std::any` 保存任意组合子节点，`parseNode()` 按 `typeid` 分派到对应解析函数，组合子可任意嵌套。
- **块规则逆序尝试**：`BlockRule::parse` 按 `subRules` 逆序遍历，即**后注册的语句规则优先匹配**（可覆盖先注册的同形规则）。

---

## 5. 核心模块详解

### 5.1 `src/biuc/utils/regexp.hpp` — PCRE2 封装

- `RegExp`：RAII 包装 `pcre2_code`（`pcre2_compile` 编译，支持拷贝/移动语义），编译失败抛出 `std::invalid_argument`。
- `regexp_match(value, result, regexp)`：在 `u8string_view` 前缀上执行匹配，返回所有捕获组的 `{起始, 结束}` 字节区间。
- `runeCount(str)`：粗略的"字符计数"——统计非 UTF-8 连续字节（`0x80` 高位）之外的单字节数量。**注意：这是字节级近似**，对多字节 UTF-8 字符只按首字节判定，不是真正的码点计数。

### 5.2 `src/biuc/constants.cpp` — token 正则常量

| 常量 | 模式含义 |
|---|---|
| `EmptyLineRE` | 空行 `^\s*$` |
| `IndentRE` | 行首空白 `^(\s*)` |
| `CommentRE` | 注释 `^#.*$`（`#` 到行尾） |
| `StrRE` | 字符串字面量：单引号/双引号，支持 `\\`、`\xHH`、`\uHHHH`、`\UHHHHHHHH` 等转义 |
| `SymbolRE` | 运算符与标点：`->`、`<` `<=`、`>` `>=`、`==` `!=`、`()[]{} ,.+-*/%~&|^:@=` 等 |
| `WordRE` | ⚠️ 定义保留但已不参与规则表（Word 现由 `IdentifierRE` 匹配）；原语义：`_?` 开头的标识符/数字（含浮点、科学计数法、`_` 数字分隔符），带负向前瞻 |
| `ConstantDecIntRE` | 十进制整数字面量（含 `_` 分隔符） |
| `IdentifierRE` | 标识符：`_*\p{L}[\p{L}\d_]*`（Unicode 字母开头；规则表中 Word token 的匹配规则，亦用于子类型 0 判定） |

### 5.3 `src/biuc/tokenizer.hpp` — 词法分析

- **`LineStream`**：对 `std::istream` 的逐行读取包装，转成 `u8string`，暴露 `getline`/`bad`。
- **`Tokenizer`**：
  - 内部规则表按序匹配 `Str → Symbol → IdentifierRE → ConstantDecIntRE`；数字形态（`123`、`1_000`）直接命中 `ConstantDecIntRE` 产出 `Int`。
  - **缩进处理**：自动识别首个非空行的空白为缩进单位 `blankUnit`（按 rune 计数，语言特性）；`blankLen - 1 == indent` 时产出 `Indent`，`blankLen == indent` 时同级继续解析，`blankLen < indent` 时产出 `Dedent`（用 `dedentCached` 缓存连续回退），`blankLen > indent + 1` 的多级跳变报 "more than one indent in once."；缩进非单位整数倍时报 "wrong indent."。
  - **行结构**：每行首个 token 前产出 `Indent`（或在缩进减少时产出 `Dedent`），行尾由 `EOL` 标记；文件结束产出 `EndOfFile`。
  - **REPL 模式**：空行触发 `replEOF`，并自动补发 `Dedent`/`EndOfFile`。
  - 错误统一格式 `filename:row:col: reason`（`error()` 构造 `std::runtime_error`）。
- **`TokenStream`**：在 `Tokenizer` 之上提供
  - 全量缓存 + `reset(pos)` 任意回溯（Parser 回溯的基础）；
  - **子类型系统**：`addSubTypes(fn)` 注册 Word 判定谓词；`initStandardTokenStream` 注册两个子类型——`IdentifierTokenId = 0`（`IdentifierRE` 全匹配）、`KeywordTokenId = 1`（关键词词表成员）；Word token 若不匹配任何子类型则抛 "illegal token."（防御性路径：Word 由 `IdentifierRE` 产出，子类型 0 恒可命中，实际不可达）。
  - `debug()`：`<类型,子类型@行:列> \`数据\`` 格式。

### 5.4 `src/biuc/parser.hpp` + `parser.cpp` — 语法框架

解析框架（AST、节点组合子、`StmtRule` / `BlockRule` / `Expression`）的完整说明见 [parser.md](grammar/parser.md)。要点：

- **节点组合子**（`parseNode` 按 `std::any` 的 `typeid` 分派，全部失败复位 token 流）：`TokenNode`（精确 token）、`SeqNode`（序列）、`SelectNode`（选择）、`RepeatNode`（min/max 循环）、`Expression::Ptr`（嵌入表达式规则）。
- **`StmtRule`**：语句规则 = 规则键 + 根节点（组合子树）+ 可选子块；有子块要求 `:` + `EOL` 后递归解析。
- **`BlockRule`**：语法块 = 由**指定的 `StmtRule` 集合**组成；多行/单行两种形态，子规则逆序匹配（后注册者优先，设计决策）。
- **`Expression`**：可定义的表达式规则（优先级表 `opTable` + 词表 `wordMap`/`wordTypes`，Pratt 风格折叠；单遍匹配、无回退，设计决策）。
- **设计原则**：同一文件可配置多条 `Expression` 规则（各自独立词表 / 优先级，语句按需引用）；不同场景可用不同的 `BlockRule`（主要限制允许的 stmt 规则）。

### 5.5 `src/biuc/macro.hpp` — 内置宏文法

宏表达式（`MacroExpId` 枚举）与运算符优先级表：

| 优先级 | 形式 | 语义 |
|---|---|---|
| 0 | 原子：`identifier` / `"str"` / `123` | Identifier / Str / Int 字面量 |
| 0 | `( <exp> )` | 子表达式 SubExp（VarLike） |
| 1 | `<exp>(<str>?)` | Def：带可选字符串参数（PostUnary） |
| 1 | `<exp>(<int>, (<int> \| "inf"))` | Repeat：重复 min..max 次，max 可为 `inf`（PostUnary） |
| 1 | `<exp>.<name>` | Member：成员访问（PostUnary） |
| 2 | `<exp> + <exp>` | Seq：序列连接（Binary） |
| 3 | `<exp> \| <exp>` | Select：选择分支（Binary） |

宏语句规则（注册进通用语句块 `commonBlock`；除 macro_exp 外均为 stmt 规则）：

- `macro block <name>` —— 声明一个命名的 block 规则（名称标识符）；
- `macro block <qualifiedName> + <qualifiedName>` —— 向指定 block 规则增加一条已声明的 stmt 规则（继承/扩展，限定名可含 `.`）；
- `macro stmt <name> <None|qualified_name> <macro_exp>` —— 声明一个命名的 stmt 规则（无 `:`、无子块，如 `demo.biu` 中 `macro stmt dbgStmt None Keyword("debugger")`）。

完整文法见 [macro.md](grammar/macro.md)；解析机制基于 §5.4 所述的语法框架（见 [parser.md](grammar/parser.md)）。

### 5.6 `src/biuc/main.cpp` — 测试驱动

硬编码流程：

1. 以绝对路径打开 `demo.biu` 构造 `Tokenizer`（非 REPL）；
2. 初始化标准 token 流与关键词表（`IdentifierTokenId`/`KeywordTokenId` 子类型）；
3. 手搭最小文法：`expression-stmt` 规则 + `commonBlock` 块（含内建 `pass` 语句）+ `initMacrosStmt` 注册宏规则；
4. 先逐 token 打印，`reset(0)` 后 `commonBlock->parse(stream, 0)` 解析，再打印 AST。

`demo.biu` 内容：

```
macro block demo
macro stmt dbgStmt None Keyword("debugger")
```

---

## 6. 当前实现状态

- ✅ Tokenizer：缩进/去缩进、注释、字符串/符号/词/数字正则、REPL 模式、位置报错——实现完整（头文件内联）。
- ✅ Parser 框架：AST、组合子、块/语句规则、按优先级表表达式解析——实现完整。
- ✅ 宏文法：`macro block` / `macro block A + B` / `macro stmt` 已注册，可在 `demo.biu` 上走通 token 打印与 AST 解析流程。
- ✅ 单元测试框架：三个测试源文件统一编译为单一目标 `unit_test`（build/unit_test），由 `catch_discover_tests(unit_test)` 逐个注册为 ctest 用例（合计 64 个，全部通过）。
- ✅ 单元测试（tokenizer）：`test/tokenizer_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 20 个用例，ctest 全绿。覆盖：文档 4 行示例完整 token 流、多字符符号、字符串与转义、整数负向前瞻、注释（行尾/整行）、缩进矩阵（同级/Indent/Dedent 缓存/wrong indent/多级跳变/文件结束补发 Dedent）、REPL（EOF/缩进回退）、空文件、末行无换行、I/O 错误、TokenStream（子类型/illegal token/缓存回溯/debug 格式）。
- ✅ 单元测试（parser 引擎）：`test/parser_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 27 个用例，ctest 全绿。覆盖：组合子各 Node 的 parse 直接用例（TokenNode 类型/子类型/specValue/通配值、SeqNode 顺序与中途失败复位、SelectNode 分支优先与全失败复位、RepeatNode min/max/npos/min=0 零次匹配）、表达式引擎（优先级/左结合/前后缀/子表达式/失败复位）、块（多行/单行/逆序匹配/`block parse failed.`/`unexplained dedent.`/空子块）、语句（行尾 EOL、`:`+EOL 消费不入 AST）。全部用自包含迷你文法驱动，不依赖宏文法（oracle: parser.md §4-§7/§9/§10.1）。
- ✅ 单元测试（宏文法与顶层装配）：`test/macro_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 17 个用例，ctest 全绿。覆盖：demo.biu 全 token 流与全 AST 精确匹配（oracle: macro.md §3.1）、宏语句三规则形态与匹配序（macro_block / macro_block_add / macro_stmt，均无 `:`、无子块）、宏表达式全部 MacroExpId 形态/优先级链/非法形式、关键字/标识符子类型区分（oracle: macro.md + parser.md + tokenizer.md §3.1）。
- ⚠️ 无 CLI：`main.cpp` 硬编码输入文件与文法，`biuc` 尚不能作为通用命令行编译器使用。
- ❌ 无语义分析 / 代码生成：`llvm_libs` 为空，LLVM 未接入。

---

## 7. 已知问题与注意事项

1. **`llvm_libs` 未定义**：`CMakeLists.txt` 中 `${llvm_libs}` 为空，链接实际仅 `pcre2-8`；若后续接入 LLVM 需补 `find_package(LLVM)` 等配置。
2. **硬编码绝对路径**：`main.cpp` 读取 `/home/azurity/projects/toys/mobius-bootstrap/cbiuc-2026-2/demo.biu`（原始路径），在本工作区/其他机器上运行会找不到文件。
3. **拼写错误**：`VERISON_STRING`（`config.h.in`）为历史拼写错误（当前未被源码引用，改名无破坏性）；`expression-stmt`（`main.cpp` 规则键）已修正为正确拼写。
4. **`runeCount` 为字节级近似**：多字节 UTF-8 字符只按"非 0x80 开头字节"计数，非真正码点数；对缩进/列号统计在多字节场景下可能偏差。

---

## 8. 构建与运行

依赖：PCRE2 开发包（`libpcre2-dev`，pcre2-8）、Catch2（v3，装于 `/usr/local`，`find_package(Catch2)`）、CMake ≥ 3.30、Ninja、GCC 13。

```bash
# 配置 + 构建（生成可执行文件 build/biuc 与单元测试程序 build/unit_test）
cmake -S . -B build -G Ninja
cmake --build build

# 运行单元测试（ctest 逐个列出 unit_test 内的 tokenizer、parser 引擎与宏文法全部 64 个用例）
ctest --test-dir build --output-on-failure

# 运行测试驱动（注意：main.cpp 硬编码了原始 demo.biu 路径）
./build/biuc
```

预期输出：先打印 `demo.biu` 的全部 token（`EOL`/`Word`/`Symbol`/`Str`/`EndOfFile` 等），随后打印 `macro block demo`、`macro stmt ...` 等节点的 AST 树（`builtin/...<subId> at row:col [...]` 格式）。

---

## 9. 附录：代码规模统计

| 文件 | 约行数 |
|---|---|
| `src/biuc/tokenizer.hpp` | ~415 |
| `src/biuc/parser.hpp` | ~355 |
| `src/biuc/parser.cpp` | ~295 |
| `src/biuc/macro.hpp` | ~150 |
| `src/biuc/utils/regexp.hpp` | ~90 |
| `src/biuc/main.cpp` | ~45 |
| `CMakeLists.txt` | ~25 |
| `src/biuc/constants.cpp` | ~12 |
| `src/config.h.in` | ~9 |
| `demo.biu` | 3 |
| **合计** | **约 1400 行** |
