# Mobius 宏语法（macro）文法参考

> 状态：反映当前实现（Mobius v0.1.0，`biuc`）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biuc/macro.hpp`（规则注册）、`src/biuc/parser.hpp` / `parser.cpp`（解析引擎）。
> 词法部分（tokenizer：token 类型、子类型、终结符正则、缩进/注释/REPL 处理）见 [tokenizer.md](tokenizer.md)。
> 解析框架（AST、节点组合子、`StmtRule` / `BlockRule` / `Expression`）见 [parser.md](parser.md)。

---

## 1. 定位与设计意图

在 Mobius 语言的语句体系中，除**表达式语句**与**语法块**之外，**宏语句（macro）是最基础、最通用的语句形态**——它的主要功能是**定义新语法**：

- 后续所有语句表示（关键字语句、控制流、声明等）都应通过宏语句定义（或能以宏语句表述）；
- **自举不是目标**：宏语法自身的规则同样以 macro 语句格式在本文档中自描述（见 §4.1），但这只是**文档层面的约定**，不是"由宏定义宏"的实现目标；
- **文档约定**：新定义的语法一律以 macro 语句格式记录（见 §4.2），不再使用 EBNF。

当前实现仍由 C++ 硬编码注册三条宏语句规则（`initMacrosStmt`），语义层的名字解析与类别绑定是未来工作；但**语法结构上已经具备递归性**——`macro_stmt` 的缩进子块就是同一个通用语句块（`commonBlock`），块内可以再出现宏语句（见 §7 示例中的 `pass`，同理可放任意宏语句）。

---

## 2. 文法记号

- `"..."` —— 字面终结符（token 原文）
- `identifier` / `keyword` / `str` / `int` —— 终结符类别（见 §3）
- `A / B` —— 选择（为避免与语言的 `|` 运算符混淆，本文档用 `/` 表示文法选择）
- `( ... )` —— 分组
- `x*` —— 零次或多次；`x?` —— 零次或一次

---

## 3. 终结符（token 基础）

| 终结符 | token 类型 / 子类型 | 说明 |
|---|---|---|
| `identifier` | `Word`，subtype `0` | 标识符（正则全文见 [tokenizer.md](tokenizer.md) §4） |
| `keyword` | `Word`，subtype `1` | 关键词词表成员（当前词表：`macro`、`pass`） |
| `str` | `Str`，subtype `0` | 单/双引号字符串字面量 |
| `int` | `Int`，subtype `0` | 十进制整数（正则见 [tokenizer.md](tokenizer.md) §4） |

派生终结符：

```
qualified-name := identifier ( "." identifier )*
```

注意：关键词词表只有 `macro`、`pass`（subtype 1）；`block`、`stmt`、`None`、`inf` **都不是关键字**，是文本恰好为 `"block"` / `"stmt"` / `"None"` / `"inf"` 的标识符（subtype 0）。文法对它们的匹配基于 token 原文（规则按文本字面匹配，与子类型无关）。

> token 类型 / 子类型机制、终结符正则全文、缩进与注释处理详见 [tokenizer.md](tokenizer.md)。

---

## 4. 语句文法

当前注册三条宏语句规则，全部挂入通用语句块 `commonBlock`：

| 规则键 | 语法 | 子块 |
|---|---|---|
| `builtin/macro_block` | `macro block <identifier>` | 无 |
| `builtin/macro_block_add` | `macro block <qualified-name> + <qualified-name>` | 无 |
| `builtin/macro_stmt` | `macro stmt <identifier> ( None / <qualified-name> ) <macro-exp> : <block>` | 有（`commonBlock` 递归） |

EBNF：

```
macro-block     := "macro" "block" identifier
macro-block-add := "macro" "block" qualified-name "+" qualified-name
macro-stmt      := "macro" "stmt" identifier ( "None" / qualified-name ) macro-exp ":" block

block           := 零条或多条语句（缩进层次由 tokenizer 的 Indent/Dedent 维护）
```

要点：

- **行结构**：每条宏语句以行尾 `EOL` 结束；`macro_stmt` 在根节点之后必须以 `:`（Symbol）+ `EOL` 结束，随后解析缩进子块。`:` 与 `EOL` 仅被消费，**不进入 AST 子节点**。
- **子块**：`macro_stmt` 的子块解析为 `level+1` 的 `commonBlock`，内容必须缩进（或多行）。空子块仅在文件末尾合法（紧随的非缩进行会报 `unexplained dedent.`，见 §8.2）。
- **匹配优先级（逆序）**：`BlockRule` 对子规则逆序遍历，**后注册者优先匹配**，因此顺序为 `macro_stmt` > `macro_block_add` > `macro_block` > `pass` > 表达式语句。
- **`macro_block` 与 `macro_block_add` 的区分**：`macro block demo` 先试 `macro_block_add`，因缺 `+` 而失败复位，再匹配 `macro_block`。
- **语义定位**（语法已实现、语义未实现）：`macro_block` 声明一个宏块；`macro_block_add` 表示块的"相加"（继承/扩展）；`macro_stmt` 声明一条语句宏，`None` 表示无类别，`qualified-name` 表示所属类别/父块。

### 4.1 自举定义（macro 格式）

三条宏规则自身以 macro 语句格式表述（与上文 EBNF 等价）。此为**文档层面的自描述约定**——自举不是目标（见 §1/§8.1），以下并非当前可运行的实现：

```
macro stmt macro_block None "macro" + "block" + identifier:
macro stmt macro_block_add None "macro" + "block" + qualified-name + "+" + qualified-name:
macro stmt macro_stmt None "macro" + "stmt" + identifier + ( "None" | qualified-name ) + macro-exp + ":":
    -- macro_stmt 的子块即上文的 block（commonBlock 递归）
```

说明：

- 定义形如 `macro stmt <名称> <类别> <根节点文法> : <子块文法>`，`<根节点文法>` 以宏表达式书写（`+` = 序列、`|` = 选择，见 §5）；`identifier` / `qualified-name` / `macro-exp` 为 §3/§4 的非终结符引用。
- `macro_stmt` 自身的根节点以 `:`（`":"`）结束，其子块即 `block` 文法（`commonBlock` 递归）。
- `macro_block` / `macro_block_add` 无子块，宏格式中 `:` 后子块槽位为空——当前文法 `:` + 子块为必选，空子块仅在文件末尾合法（见 §8.2），这是宏格式在表达"无子块语句"上的局限。

### 4.2 其他语句的宏格式定义

当前已注册的非宏语句（由 `main.cpp` 装配，见 [parser.md](parser.md) §8）以宏格式记录如下：

```
macro stmt pass None "pass":
macro stmt expression-stmt None common-exp:
```

- `pass`：空语句，根节点为关键字 `pass`（无子块）。
- `expression-stmt`：表达式语句，根节点为表达式规则 `common-exp`（未配置文法，当前不可用，见 [parser.md](parser.md) §8）。
- **约定**：后续新增语句（关键字语句、控制流、声明等）一律以本节格式定义并记录于文档，**不再使用 EBNF**。

---

## 5. 宏表达式文法（`macro-exp`）

表达式由 `Expression` 引擎解析（规则键 `builtin/macro_exp`），采用优先级表 + Pratt 风格折叠（`symbolStack` + `opLevelStack`）。

> 注：`builtin/macro_exp` **仅用于宏语句**（`macro_stmt` 的 `<macro-exp>` 槽位）；表达式语句使用另一条表达式规则 `commonExp`（未配置文法，当前不可用，见 [parser.md](parser.md) §8）。单一文件可配置多条 `Expression` 规则（见 [parser.md](parser.md) §1/§7）。

EBNF：

```
macro-exp   := postfix-exp ( ( "+" / "|" ) postfix-exp )*      -- 二元运算，左结合
postfix-exp := primary postfix*
primary     := identifier / str / int / "(" macro-exp ")"      -- SubExp（括号分组）
postfix     := "(" str? ")"                                    -- Def：定义/调用，可选字符串参数
             / "(" int "," ( int / "inf" ) ")"                 -- Repeat：重复 min..max 次
             / "." identifier                                  -- Member：成员访问
```

优先级表（`opTable` 下标 0 为最高优先级）：

| 优先级 | 形式 | `MacroExpId`（AST `subId`） | 说明 |
|---|---|---|---|
| 0 | `( macro-exp )` | `3` `SubExp` | 子表达式 / 括号分组 |
| 1 | `macro-exp "(" str? ")"` | `4` `Def` | 定义/调用，带可选字符串参数 |
| 1 | `macro-exp "(" int "," ( int / "inf" ) ")"` | `5` `Repeat` | 重复 min..max 次，max 可为 `inf`（对应组合子 `RepeatNode{min, max}`） |
| 1 | `macro-exp "." identifier` | `6` `Member` | 成员访问 |
| 2 | `macro-exp "+" macro-exp` | `7` `Seq` | 序列连接（左结合） |
| 3 | `macro-exp "\|" macro-exp` | `8` `Select` | 选择/分支（左结合） |

原子词形（`wordMap`，按 `{token类型, 子类型}` 映射）：`identifier` → `0`，`str` → `1`，`int` → `2`。

要点：

- **结合性**：二元运算左结合（Pratt 折叠左结合）。`+` 优先级高于 `|`；后置运算符（`Def` / `Repeat` / `Member`）高于二元运算符；括号分组最高。
- **`Def` 参数可省略**：`Name()` 与 `Name("debugger")` 均合法（`RepeatNode{Str, 0, 1}`）。
- **`Def` 与 `Repeat` 的区分**：都以 `(` 开头，按 `opTable[1]` 内顺序先试 `Def`（`(` + 可选 `str` + `)`），失败后试 `Repeat`。
- **`Repeat` 可用**：`( int , ( int / "inf" ) )` 的两个 `int` 位由 `Int` token 提供（`inf` 本身为普通标识符 `<Word,0>`），语义为重复 min..max 次，对应组合子 `RepeatNode{min, max}`。

---

## 6. 解析机制要点

> 解析引擎机制（逆序匹配、失败复位、表达式折叠、块与行关系、`:` + EOL 与 AST 结构）为解析框架通用行为，详见 [parser.md](parser.md) §4-§7/§9。宏文法特有的行结构与匹配序见 §4 要点。

---

## 7. 示例与验证输出

`demo.biu`（当前唯一示例）：

```
macro block demo
macro stmt dbgStmt None Keyword("debugger"):
    pass
```

Token 流（2026-08-15 由当前实现实测输出）：

```
<Word,1@1:1> `macro`
<Word,0@1:7> `block`
<Word,0@1:13> `demo`
<EOL,0@1:17> ``
<Word,1@2:1> `macro`
<Word,0@2:7> `stmt`
<Word,0@2:12> `dbgStmt`
<Word,0@2:20> `None`
<Word,0@2:25> `Keyword`
<Symbol,0@2:32> `(`
<Str,0@2:33> `"debugger"`
<Symbol,0@2:43> `)`
<Symbol,0@2:44> `:`
<EOL,0@2:45> ``
<Indent,0@3:5> ``
<Word,1@3:5> `pass`
<EOL,0@3:9> ``
<Dedent,0@3:9> ``
<EndOfFile,0@3:9> ``
```

AST（实测输出）：

```
builtin/commonBlock<0> at demo.biu:1:1 [
  builtin/macro_block<0> at demo.biu:1:1 [
    /<0> at demo.biu:1:1 [                     -- 根节点 SeqNode（组合子包装，规则键为空）
      <Word,1@1:1> `macro`
      <Word,0@1:7> `block`
      <Word,0@1:13> `demo`
    ]
  ]
  builtin/macro_stmt<0> at demo.biu:2:1 [
    /<0> at demo.biu:2:1 [                     -- 根节点 SeqNode
      <Word,1@2:1> `macro`
      <Word,0@2:7> `stmt`
      <Word,0@2:12> `dbgStmt`
      <Word,0@2:20> `None`
      builtin/macro_exp<4> at demo.biu:2:32 [  -- Def（MacroExpId=4），位置为 `(`
        builtin/macro_exp<0> at demo.biu:2:25 [-- Identifier（MacroExpId=0）
          <Word,0@2:25> `Keyword`
        ]
        /<0> at demo.biu:2:32 [                -- Def 的 `( <str>? )` 子规则 SeqNode
          <Symbol,0@2:32> `(`
          /<0> at demo.biu:2:33 [              -- RepeatNode{Str,0,1} 包装节点
            <Str,0@2:33> `"debugger"`
          ]
          <Symbol,0@2:43> `)`
        ]
      ]
    ]                                          -- `:`(2:44) 与 EOL 被消费，不进入 AST
    builtin/commonBlock<0> at demo.biu:3:5 [    -- 缩进子块
      builtin/pass<0> at demo.biu:3:5 [
        <Word,1@3:5> `pass`
      ]
    ]
  ]
]
```

---

## 8. 已知问题与限制

1. **自举不是目标**：三条宏规则由 `initMacrosStmt()` C++ 硬编码注册（§4.1 的 macro 格式自描述仅是文档约定，不构成实现目标）；`macro_block` / `macro_stmt` 的名字解析、`+` 的继承/扩展语义、`None` / `qualified-name` 的类别绑定均属未来语义层工作，当前仅做语法匹配。
2. **空子块边界**：`macro_stmt` 的缩进子块若以去缩进行开头则报 `unexplained dedent.`（机制见 [parser.md](parser.md) §10.1）；空子块仅在文件末尾合法。
3. **表达式不跨行**：宏表达式在行内消费，行尾 `EOL` 终止；不支持跨行宏表达式。

---

## 9. 实现参考索引

| 内容 | 位置 |
|---|---|
| 宏语句/宏表达式规则注册（`initMacrosStmt`） | `src/biuc/macro.hpp` |
| `MacroExpId` 枚举（`Identifier`…`Select`） | `src/biuc/macro.hpp` |
| 组合子与表达式引擎（`TokenNode` / `SeqNode` / `SelectNode` / `RepeatNode` / `Expression` / `StmtRule` / `BlockRule`；框架说明见 [parser.md](parser.md)） | `src/biuc/parser.hpp`、`src/biuc/parser.cpp` |
| token 类型与子类型（`TokenType`、Identifier/Keyword 子类型；详见 [tokenizer.md](tokenizer.md)） | `src/biuc/tokenizer.hpp` |
| 文法装配（词表 `macro`/`pass`、`commonBlock`、表达式语句） | `src/biuc/main.cpp` |
| 单元测试（宏文法与顶层装配集成：`macro_block`/`macro_block_add`/`macro_stmt` 三规则形态、`macro_exp` 全部表达式形态、demo.biu 全流程、子块边界；本文档与 parser.md 为测试基准） | `test/macro_test.cpp` |
