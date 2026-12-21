# Mobius 词法部分（tokenizer）参考

> 状态：反映当前实现（Mobius v0.1.0，`biuc`）。以源码为准，边界行为经实测确认（2026-08-15）。
> 实现位置：`src/biuc/tokenizer.hpp`（`LineStream` / `Tokenizer` / `TokenStream`）、`src/biuc/constants.cpp`（正则常量）。
> 解析部分见 [parser.md](parser.md)；宏文法定义见 [macro.md](macro.md)。

---

## 1. 概述与数据流

词法层由三段组成：

```
LineStream ──逐行读取──▶ Tokenizer ──token 流──▶ TokenStream ──▶ 解析器
```

- **`LineStream`**：对 `std::istream` 的逐行包装，转为 `u8string`；暴露 `getline` / `bad`。
- **`Tokenizer`**：行级词法分析，缩进感知，产出 token 流；内部按正则表顺序匹配（见 §4）。
- **`TokenStream`**：在 `Tokenizer` 之上提供全量缓存 + 任意位置重置（`getPos()` / `reset(pos)`），是解析器回溯的基础；并负责 Word 子类型判定（见 §3）。

---

## 2. Token 类型

| `TokenType` | 说明 |
|---|---|
| `EndOfFile` | 文件结束 |
| `Indent` | 行首缩进增加一级 |
| `Dedent` | 缩进减少一级（连续回退由 `dedentCached` 缓存逐个吐出） |
| `EOL` | 行尾标记（**注释也以 EOL 形式返回**，`data` 为注释原文，见 §6） |
| `Symbol` | 运算符 / 标点 |
| `Word` | 词（标识符 / 关键字；由 `IdentifierRE` 匹配，见 §4） |
| `Str` | 字符串字面量 |
| `Int` | 十进制整数（含 `_` 分隔符，如 `123`、`1_000`） |
| `Float` | 十进制浮点字面量（`1.5`、`1.`、`.5`、`1e3`） |

调试输出格式：

```
<类型,子类型@row:col> `data`
```

例如 `<Word,1@2:1> \`macro\``（第 2 行第 1 列的关键字 `macro`）。

数字与标识符行为（示例输入为下列 4 行片段，实测输出，2026-08-15）：

```
123
1_000
3.14
__foo
```

对应 token 流（实测）：

```
<Int,0@1:1> `123`
<EOL,0@1:4> ``
<Int,0@2:1> `1_000`
<EOL,0@2:6> ``
<Float,0@3:1> `3.14`
<EOL,0@3:5> ``
<Word,0@4:1> `__foo`
<EOL,0@4:6> ``
<EndOfFile,0@4:6> ``
```

即：`123` / `1_000` 直接成为 `Int`；`3.14` 是独立 `Float`；`__foo`（多个下划线）仍为 `Word`，subtype 0。

---

## 3. Word 子类型系统

- 仅 `Word` token 参与子类型判定；通过 `addSubTypes(predicate)` 注册判定谓词，**逆序尝试、首个命中者胜出**，`subtype` 即谓词下标。
- 标准注册（`initStandardTokenStream`，规则键常量定义于 `tokenizer.hpp` 末尾）：
  - `IdentifierTokenId = 0`：`IdentifierRE` 全匹配 → 标识符
  - `KeywordTokenId = 1`：关键词词表成员（当前完整 35 词：`and`、`as`、`await`、`block`、`break`、`class`、`const`、`continue`、`def`、`elif`、`else`、`enum`、`except`、`finally`、`for`、`from`、`if`、`import`、`in`、`interface`、`is`、`let`、`macro`、`mixin`、`not`、`or`、`pass`、`raise`、`ref`、`return`、`self`、`Self`、`try`、`while`、`xor`）
- **无任何子类型命中 → 抛 `illegal token.`**（防御性路径，实际不可达：Word 由 `IdentifierRE` 前缀匹配产出，token 数据即匹配前缀，子类型 0 的全匹配谓词必然成功；关键字先按逆序命中子类型 1）。
- 注：数字 0-9 不属于 `\p{L}`，`IdentifierRE` 要求首字符为字母——数字开头的输入**不成为 Word**，而是落入 `ConstantDecIntRE` 产出 `Int`（如 `123`、`1_000`）；`123abc` 两规则均不匹配，报 `can't parse token here.`（见 §4 与 §8）。

### 3.1 Mobius 语言实际使用的终结符定义

语法层（[macro.md](macro.md) §2、[parser.md](parser.md)）实际使用的终结符（token 基础）：

| 终结符 | token 类型 / 子类型 | 说明 |
|---|---|---|
| `identifier` | `Word`，subtype `0` | 标识符（正则见 §4 `IdentifierRE`） |
| `keyword` | `Word`，subtype `1` | 关键词词表成员（当前完整 35 词见本节上文；`block`、`self`、`Self` 均为关键字）。注册来源：`initMacrosStmt` 的 `macro`/`block`/`import`，`initCommonExp` 的 `not`/`is`/`and`/`xor`/`or`/`await`/`Self`/`self`，`pass` 与其余语句/声明/引用装配器分别注册剩余关键字（见 [macro.md](macro.md) §2.7、[exp.md](exp.md) §4/§8）。 |
| `str` | `Str`，subtype `0` | 单/双引号字符串字面量（正则见 §4 `StrRE`） |
| `int` | `Int`，subtype `0` | 十进制整数（正则见 §4 `ConstantDecIntRE`） |

派生规则 `qualified_name`（`identifier ( "." identifier )*`）不属于终结符，定义见 [macro.md](macro.md) §2.2。

注意：关键词词表由各前端装配器共同填充，均 subtype 1：`initMacrosStmt` 插入 `macro` / `block` / `import`；`initCommonExp` 插入 `not` / `is` / `and` / `xor` / `or` / `await`（`commonExp` 词形运算符）与 `Self` / `self`（关键字原子：`Self` 表示当前类型的 `TypeVar`，`self` 读取当前函数对象 self 槽，见 [exp.md](exp.md) §4）；`pass` 与其余语句/声明/引用规则分别插入其余关键字（完整 35 词见上文 §3 与 [语言参考](../../language-reference/src/appendix/keywords-and-operators.md)）；`stmt`、`None`、`inf`、`async`、`yield` 等**不是关键字**，按普通标识符 token 处理（`None` 仍是 builtin 默认可见变量）；`block` 已是关键字（其历史见 [loop.md](loop.md) §1）。`import` / `from` / `as` 为**保留关键字**（import 语句使用，见 [import.md](import.md) §1；macro-import 现经编译器注释 `#biu:macro` 触发，见 [macro.md](macro.md) §2.8 与 [compile.md](../compile.md) §6.4）；`commonExp` 的 6 个词形运算符与 `Self` / `self` 同样为保留字——tokenizer 层恒为关键字子类型（不会是标识符子类型 0），不可作标识符 / 成员名；**模块名解析不受关键字限制**：`ModuleResolver` 段校验仅 `IdentifierRE` 全匹配，`macro` / `pass` / `import` 等关键字名段与普通标识符同样可作为包名 / 模块名段（见 [module.md](../module.md) §1/§6）。文法对 `block` 等词的匹配基于 token 原文（规则按文本字面匹配，与子类型无关）。

---

## 4. 终结符正则（`src/biuc/constants.cpp`）

| 常量 | 模式 | 含义 |
|---|---|---|
| `EmptyLineRE` | `^\s*$` | 空行 |
| `IndentRE` | `^(\s*)` | 行首空白 |
| `CommentRE` | `^#.*$` | 注释：`#` 到行尾 |
| `StrRE` | 单引号分支 `'(\\[\\\"\'abtnvfer0]｜\\xHH｜\\uHHHH｜\\UHHHHHHHH｜[^\'\\])*'`，双引号分支同构（字符类同为 `abtnvfer0`） | 字符串字面量：单/双引号，支持 `\\ \' \" \a \b \t \n \v \f \e \r \0`、`\xHH`、`\uHHHH`、`\UHHHHHHHH` 转义 |
| `SymbolRE` | 多选一：`[\-~]>`、`<[<=]?`、`>[>=]?`、`[=!]=`、`[\(\)\[\]{},\.\+\-\*/%~&\|\^:@=]` | 运算符与标点：`->` `~>` `<` `<=` `>` `>=` `==` `!=` `(` `)` `[` `]` `{` `}` `,` `.` `+` `-` `*` `/` `%` `~` `&` `|` `^` `:` `@` `=` |
| `FloatRE` | 给定十进制浮点正则（`1.5` / `1.` / `.5` / `1e3` / `1E-3` / `1_000.5` / `1e1_0`） | 浮点字面量；无前导 `+`、无 `e+`、无十六进制 |
| `WordRE` | 词分支 `_?[\p{L}\d][\p{L}\d_]*`（首字符可为字母或数字）｜ 数字分支（整数/浮点/科学计数法形态，**仅数字分支**后接负向前瞻 `(?![\p{L}\d_])`） | ⚠️ **定义保留但不再被规则表使用**（规则表对 Word 使用 `IdentifierRE`，浮点由 `FloatRE`、整数由 `ConstantDecIntRE` 命中），当前为死代码 |
| `ConstantDecIntRE` | `0 ｜ [1-9](_?\d+)*` + 负向前瞻 | 十进制整数（含 `_` 分隔符） |
| `IdentifierRE` | `_*\p{L}[\p{L}\d_]*` | 标识符：**必须以 Unicode 字母开头**（`\p{L}` 不含数字 0-9，以数字开头的词不可能成为标识符） |

**token 化规则顺序**：`Str → FloatRE → Symbol → IdentifierRE → ConstantDecIntRE`，逐个对行首前缀匹配，首个命中者胜出；全部失败后尝试注释；再失败抛 `can't parse token here.`。Float 必须在 Symbol 之前（否则 `.5` 被拆成 `.` + `5`），也必须在 Int 之前（否则 `1.` / `1e3` 被 Int 截断）。`WordRE` 已不在规则表中（定义保留，见上表）：字母/下划线开头的标识符由 `IdentifierRE` 命中为 `Word`，浮点由 `FloatRE`、整数由 `ConstantDecIntRE` 命中。

---

## 5. 缩进处理

- **`blankUnit` 自动识别（语言特性）**：首个**非空行**的前导空白（按 `runeCount` 计数）自动确立为缩进单位；若 `blankUnit == 0` 且当前行有空白，则由当前行确立。全文件缩进须为该单位整数倍：`blankLen % blankUnit != 0` 时抛 `wrong indent.`。
- **逐行缩进判定**（`blankLen` 为换算后的单位数，`indent` 为当前层级）：
  - `blankLen - 1 == indent` → 产出 `Indent`，`indent = blankLen`；
  - `blankLen == indent` → 无缩进变化，直接继续解析该行；
  - `blankLen < indent` → 产出 `Dedent`，`indent -= 1`，连续回退由 `dedentCached` 缓存逐条吐出；
  - `blankLen > indent + 1`（**多级跳变**）→ 抛 `more than one indent in once.`。
- **行结构**：每行首个 token 前产出 `Indent`（或缩进减少时产出 `Dedent`），行尾由 `EOL` 标记，文件结束产出 `EndOfFile`。
- **文件结束**：若仍有未回退的缩进层级，先补发 `Dedent` 到 0 级再产出 `EndOfFile`（与 REPL 空行行为一致，见 §7；实测 `a\n    b\n` 在 `EOL` 后先出 `<Dedent,0@2:6> \`\`` 再 `EndOfFile`）。

---

## 6. 注释

- `#` 到行尾为注释；**注释以 `EOL` token 返回**，`data` 为注释原文（实测：`macro block demo # trailing comment` 产出 `<EOL,0@1:18> \`# trailing comment\``）。
- 行内注释（token 之后的 `#…`）与整行注释均可：每次取 token 前会先 trim 行首空白，故行内注释可被 `CommentRE` 命中。
- 空行（仅空白）直接跳过，不产生 token。
- TokenStream 缓存保留每个 `EOL` token 的 `position` 与 `data`；原始解析的可选注释保留模式扫描解析区间的缓存 token，按源码位置收集注释并用同源码行是否已有代码 token 计算 `trailing`（详见 [parser.md](parser.md) §3.3）。tokenizer 的输出语义与默认编译路径不变。
- **`#biu:` 前缀行的编译期语义**：文件开头的 `#biu:macro <qualified_name>` 等编译器指令由**编译器注释解析器**消费（`CompileContext::parseCompilerComments(current, resolver)`，返回目标 ModulePath 列表，见 [compile.md](../compile.md) §6.4；解析后 tokenizer 重置到文件开始）——tokenizer 本身不变，`#biu:` 行仍按注释规则作为单个 `EOL` token 返回。

---

## 7. REPL 模式

- 空行触发 `replEOF`；若当前仍有缩进，先补发 `Dedent` 到 0 级，随后产出 `EndOfFile`。

---

## 8. 错误格式

统一为 `filename:row:col: reason`（`Tokenizer::error`）。当前可能的消息：

| 消息 | 触发点 |
|---|---|
| `wrong indent.` | 缩进非 `blankUnit` 整数倍 |
| `more than one indent in once.` | 单行缩进一次跳变超过一级（`blankLen > indent + 1`） |
| `can't parse token here.` | 行首无法匹配任何规则与注释 |
| `illegal token.` | Word 无子类型命中（防御性路径，实际不可达） |
| `I/O error while reading` | 底层流 `bad()` |

---

## 9. 已知问题与限制

1. **`runeCount` 为字节级近似**：实为统计"最高位为 0 的 ASCII 字节"数量（`(c & 0x80) == 0` 计数），多字节 UTF-8 字符整体不计入，不是真正码点计数；多字节 UTF-8 场景下列号 / 缩进统计可能偏差。

---

## 10. 实现参考索引

| 内容 | 位置 |
|---|---|
| `LineStream` / `Tokenizer`（`next()` 主体、缩进/注释/REPL、`error`） | `src/biuc/tokenizer.hpp` |
| `TokenStream`（缓存 + `reset`、子类型判定、`illegal token.`） | `src/biuc/tokenizer.hpp` |
| `IdentifierTokenId = 0` / `KeywordTokenId = 1` / `initStandardTokenStream` | `src/biuc/tokenizer.hpp` |
| 正则常量（`EmptyLineRE` … `IdentifierRE`） | `src/biuc/constants.cpp` |
| 单元测试（20 用例，本文档为测试基准） | `test/tokenizer_test.cpp` |
