# Mobius 宏语法（macro）文法参考

> 状态：反映当前实现（Mobius v0.1.0，`biuc`）。以源码为准，本文档为规则说明书。
> 实现位置：`src/biuc/macro.hpp`（规则注册）、`src/biuc/parser.hpp` / `parser.cpp`（解析引擎）。
> 词法部分（tokenizer：token 类型、子类型、终结符正则、缩进/注释/REPL 处理）见 [tokenizer.md](tokenizer.md)。
> 解析框架（AST、节点组合子、`StmtRule` / `BlockRule` / `Expression`）见 [parser.md](parser.md)。

---

## 1. 定位与设计意图

在 Mobius 语言的语句体系中，除**表达式语句**与**语法块**之外，**宏语句（macro）是最基础、最通用的语句形态**——它的主要功能是**定义新语法**：

- 后续所有语句表示（关键字语句、控制流、声明等）都应通过宏语句定义（或能以宏语句表述）；
- **自举不是目标**：宏语法自身的规则同样以 macro 语句格式在本文档中自描述（见 §2 各节的「macro 格式」），但这只是**文档层面的约定**，不是"由宏定义宏"的实现目标；
- **文档约定**：新定义的语法一律以 macro 语句格式记录，不再使用 EBNF。

**注意事项**：除 `macro_exp` 是 expression 规则（§2.6）外，`macro_block` / `macro_block_add` / `macro_stmt` 都是 **stmt 规则**（`StmtRule`），全部挂入通用语句块 `commonBlock`。文档中的文法规则名一律使用 snake_case（`macro_block`、`qualified_name` 等），符合 tokenizer 的 word 规则（`IdentifierRE`，见 [tokenizer.md](tokenizer.md) §4）。

**内置 block 不止一个**：`commonBlock` 是文件级 / 函数体级的**通用**块；`enumBlock` 是 [enum.md](enum.md) §1 定义的**专用**块（只装配 `enumItem`，**不配置**默认 expression 规则），由 `initEnumStmt` 装配并注册进 `CompileContext::blocks`（`blocks[0]` 恒为 `commonBlock`）。`macro_block` 语句在运行期「新建一个 block」是未来工作（§3.2），`enumBlock` 是**内置**的第二个块，不是用户 macro 的产物。

当前实现仍由 C++ 硬编码注册三条宏语句规则（`initMacrosStmt`），语义层的名字解析与类别绑定是未来工作。语法结构上的递归性由解析框架的 `StmtRule.subBlock` 机制提供（见 [parser.md](parser.md) §5），但**当前宏语句均无子块**——子块形式的语句语法属未来扩展（见 §3.2）。

---

## 2. 语句文法

当前注册三条宏语句规则与一条宏表达式规则（宏语句全部为 stmt 规则，挂入通用语句块 `commonBlock`），另有共享派生规则 `qualified_name`（§2.2）。**全部 5 条规则及其规则键一览**：

| 规则（小节） | 类型 | 规则键 | 语法 | 子块 |
|---|---|---|---|---|
| `qualified_name`（§2.2） | 派生规则（组合子子节点，不单独注册） | 无 | `( identifier + "." )(0, inf) + identifier` | — |
| `macro_block`（§2.3） | stmt 规则 | `builtin/macro_block` | `macro block <identifier>` | 无 |
| `macro_block_add`（§2.4） | stmt 规则 | `builtin/macro_block_add` | `macro block <qualified_name> + <qualified_name>` | 无 |
| `macro_stmt`（§2.5） | stmt 规则 | `builtin/macro_stmt` | `macro stmt <identifier> ( None / <qualified_name> ) <macro_exp>` | 无 |
| `macro_exp`（§2.6） | expression 规则 | `builtin/macro_exp` | 见 §2.6 优先级表 | — |

- **行结构**：每条宏语句以行尾 `EOL` 结束（`macro_stmt` 无 `:`、无子块，与其他两条行结构一致）。
- **匹配优先级（逆序）**：`BlockRule` 对子规则逆序遍历，**后注册者优先匹配**，因此顺序为 `macro_stmt` > `macro_block_add` > `macro_block` > `pass` > 表达式语句。
- **macro-import 不再是一条语句**：宏引入操作调整为**编译器注释** `#biu:macro <qualified_name>`（见 §2.8 与 [compile.md](../compile.md) §6.4）——`import` 仅为**保留关键字**（无对应语法规则）。

### 2.1 文法记号

- `"..."` —— 字面终结符（token 原文）
- `identifier` / `keyword` / `str` / `int` —— 终结符类别（定义见 [tokenizer.md](tokenizer.md) §3.1）
- `A / B` —— 选择（为避免与语言的 `|` 运算符混淆，本文档用 `/` 表示文法选择）
- `( ... )` —— 分组
- `x*` —— 零次或多次；`x?` —— 零次或一次

### 2.2 共享派生规则：qualified_name

`macro_block_add`（§2.4）与 `macro_stmt`（§2.5）共用的派生规则——限定名（允许带 `.` 的标识符序列）。

**规则键**：无——`qualified_name` 由组合子子节点（`RepeatNode` + `SeqNode`，见 [parser.md](parser.md) §4）构成，**不单独注册**为规则；它作为子节点被 `macro_block_add` / `macro_stmt` 的根 `SeqNode` 引用。

**EBNF 格式的定义**：

```
qualified_name := identifier ( "." identifier )*
```

**macro_exp 格式的定义**：

```
qualified_name := (Identifier() + "." )(0, inf) + Identifier()
```

其中 `( ... )(0, inf)` 为 Repeat 运算符（§2.6，优先级 1），`+` 为 Seq 序列（§2.6，优先级 2）。与实现 `RepeatNode{SeqNode{Word/id, Symbol/"."}, 0, npos} + Word/id`（`src/biuc/macro.hpp` 中 `qualifiedName`）一致。

### 2.3 macro_block 语句

**规则键**：`builtin/macro_block`（`macro.hpp` 中注册为 `StmtRule`，挂入 `commonBlock`）。

**EBNF 格式的定义**：

```
macro_block := "macro" "block" identifier
```

**macro 格式的定义**：

```
macro stmt macro_block None Keyword("macro") + Keyword("block") + Identifier()
```

**主要功能**：**声明一个命名的 block 规则**——名称由 `identifier` 给出。

要点：

- 与 `macro_block_add` 的区分：`macro block demo` 先试 `macro_block_add`，因缺 `+` 失败复位，再匹配 `macro_block`。

### 2.4 macro_block_add 语句

**规则键**：`builtin/macro_block_add`（`macro.hpp` 中注册为 `StmtRule`，挂入 `commonBlock`）。

**EBNF 格式的定义**：

```
macro_block_add := "macro" "block" qualified_name "+" qualified_name
```

**macro 格式的定义**：

```
macro stmt macro_block_add None Keyword("macro") + Keyword("block") + qualified_name + Symbol("+") + qualified_name
```

**主要功能**：**向指定 block 规则增加一条已声明的 stmt 规则**——左操作数为目标 block，右操作数为被加入的 stmt 规则。

要点：

- `qualified_name` 为共享派生规则（定义见 §2.2），允许带 `.` 限定。
- 语义层未实现：`+` 的"继承/扩展"含义与名字解析当前仅做语法匹配（见 §3.2）。

### 2.5 macro_stmt 语句

**规则键**：`builtin/macro_stmt`（`macro.hpp` 中注册为 `StmtRule`，挂入 `commonBlock`）。

**EBNF 格式的定义**：

```
macro_stmt := "macro" "stmt" identifier ( "None" / qualified_name ) macro_exp
```

**macro 格式的定义**：

```
macro stmt macro_stmt None Keyword("macro") + Identifier("stmt") + Identifier() + ( Identifier("None") | qualified_name ) + macro_exp
```

**主要功能**：**声明一个命名的 stmt 规则**——名称由 `identifier` 给出；`None` 表示无子块，`qualified_name` 表示具体子块规则名；该规则的根节点文法由 `<macro_exp>`（§2.6）给出。

要点：

- **无 `:`、无子块**：根节点匹配后必须直接以行尾 `EOL` 结束（与 `macro_block` / `macro_block_add` 的行结构一致）；旧式 `macro stmt ... : <子块>` 语法已移除，`:` 会使行尾检查落空并报 `block parse failed.`。

### 2.6 macro_exp 规则（expression）

**规则键**：`builtin/macro_exp`（`macro.hpp` 中 `ruleExp`）。

表达式规则，**仅用于宏语句**（`macro_stmt` 的 `<macro_exp>` 槽位）；由 `Expression` 引擎解析，采用优先级表 + Pratt 风格折叠（`symbolStack` + `opLevelStack`）。

原子词形（`wordMap`，按 `{token类型, 子类型}` 映射）：`identifier` → `0`，`str` → `1`，`int` → `2`。

EBNF：

```
macro_exp   := postfix_exp ( ( "+" / "|" ) postfix_exp )*      -- 二元运算，左结合
postfix_exp := primary postfix*
primary     := identifier / str / int / "(" macro_exp ")"      -- SubExp（括号分组）
postfix     := "(" str? ")"                                    -- Def：定义/调用，可选字符串参数
             / "(" int "," ( int / "inf" ) ")"                 -- Repeat：重复 min..max 次
             / "." identifier                                  -- Member：成员访问
```

按优先级（`opTable` 下标 0 为最高优先级）列举支持的运算符规则：

| 优先级 | 运算符形式 | `MacroExpId`（AST `subId`） | 说明 |
|---|---|---|---|
| 0 | `( macro_exp )` | `3` `SubExp` | 子表达式 / 括号分组 |
| 1 | `macro_exp "(" str? ")"` | `4` `Def` | 定义/调用，带可选字符串参数 |
| 1 | `macro_exp "(" int "," ( int / "inf" ) ")"` | `5` `Repeat` | 重复 min..max 次，max 可为 `inf`（对应组合子 `RepeatNode{min, max}`） |
| 1 | `macro_exp "." identifier` | `6` `Member` | 成员访问 |
| 2 | `macro_exp "+" macro_exp` | `7` `Seq` | 序列连接（左结合） |
| 3 | `macro_exp "\|" macro_exp` | `8` `Select` | 选择/分支（左结合） |

要点：

- **结合性**：二元运算左结合（Pratt 折叠左结合）。`+` 优先级高于 `|`；后置运算符（`Def` / `Repeat` / `Member`）高于二元运算符；括号分组最高。
- **`Def` 参数可省略**：`Name()` 与 `Name("debugger")` 均合法（`RepeatNode{Str, 0, 1}`）。
- **`Def` 与 `Repeat` 的区分**：都以 `(` 开头，按 `opTable[1]` 内顺序先试 `Def`（`(` + 可选 `str` + `)`），失败后试 `Repeat`。
- **`Repeat` 可用**：`( int , ( int / "inf" ) )` 的两个 `int` 位由 `Int` token 提供（`inf` 本身为普通标识符 `<Word,0>`），语义为重复 min..max 次，对应组合子 `RepeatNode{min, max}`。
- **表达式不跨行**：宏表达式在行内消费，行尾 `EOL` 终止（见 §3.2）。

### 2.7 原子词形（atom）解释

宏表达式中的原子词形（`wordMap` 的输入侧）由 `TokenNode{token类型, 子类型[, 具体值]}` 构成。三种基本形态：

| 原子词形 | 含义 | 等价组合子构造 |
|---|---|---|
| `Keyword("someText")` | **keyword 类型 token**：`<Word,1>`（子类型 `KeywordTokenId = 1`），具体值为 `someText` | `TokenNode{Word, KeywordTokenId, u8"someText"}` |
| `Identifier()` | **identifier 类型 token**：`<Word,0>`（子类型 `IdentifierTokenId = 0`），具体值不限制（**通配**） | `TokenNode{Word, IdentifierTokenId}`（无值） |
| `Identifier("someText")` | **identifier 类型 token**：`<Word,0>`，具体值限定为 `someText` | `TokenNode{Word, IdentifierTokenId, u8"someText"}` |

语义要点：

- **匹配 = 类型 + 子类型 +（可选）具体值**：三要素全部命中才算匹配。`Identifier()` 缺省值位 = 通配，匹配任何 `<Word,0>`；`Identifier("stmt")` 只匹配值为 `stmt` 的 `<Word,0>`。
- **`Keyword("someText")` 的注册要求**：一个词必须已注册为 keyword（在前端装配时 `keywordSet->insert`），才会被 tokenizer 判为 `<Word,1>`；否则它永远是 `<Word,0>`，`Keyword("someText")` 永不匹配。keyword 集合是**全前端共享**的：`initMacrosStmt` 注册 `macro` / `block` / `import`；`initCommonExp` 注册 `not` / `is` / `and` / `xor` / `or` / `await` / `Self` / `self`；`pass` 与其余语句/声明/引用规则分别注册其余关键字。因此 `not` 等词同样不以 `<Word,0>` 形态出现，`Identifier("not")` 永不匹配。`stmt` / `None` / `inf` 等是普通标识符，用 `Identifier("...")` 表达；`block` 已是关键字，须用 `Keyword("block")`。
- **标识符与关键字互斥**：判定规则为 IdentifierRE 整段匹配 && 词在 keywordSet 中（见 [tokenizer.md](tokenizer.md) §3.1 / §4）——同一词不能既是关键字又是标识符。
- **派生记法**：`Symbol("...")` = `TokenNode{Symbol, 0, u8"..."}`（如 `Symbol(".")` / `Symbol("+")`，符号无子类型概念，恒为 0）。

### 2.8 编译器注释 #biu:macro（macro-import 触发）

**不是语法规则**：macro-import 不再是一条宏语句（`macro import` 语法已移除），改为文件开头的**编译器注释** `#biu:macro <qualified_name>`（指令解析见 [compile.md](../compile.md) §6.4；tokenizer 将 `#` 行整行作为单个 `EOL` token，见 [tokenizer.md](tokenizer.md) §6，因此该指令在词法/语法层不产生任何 AST 节点）。

**格式**：

```
#biu:macro <qualified_name>
```

`qualified_name` 为**有效模块名**：`identifier ( "." identifier )*`，每段须**全段匹配** `IdentifierRE`（**关键字不构成限制**——`macro` / `pass` / `import` 与普通标识符同样可作为模块名段）；**可带 `ROOT`/`LIBS` 头**：首段恰为 `ROOT` → `Prefix::ROOT`（裸 `ROOT` = 当前 package 根 module）、首段恰为 `LIBS` → `Prefix::LIBS`（裸 `LIBS` = 空 parts，解析必失败），否则 `Prefix::UNKNOWN`（ROOT 先、LIBS 后，见 [module.md](../module.md) §1/§5）；非首段的 `ROOT`/`LIBS` 为普通标识符。模块名解析在注释解析器内完成（解析失败静默跳过，见 [compile.md](../compile.md) §6.2/§6.4）。格式错误（未知指令、缺少模块名、模块名段不是有效标识符、模块名以 `.` 结尾、模块名后存在多余内容）抛「编译器注释格式错误：…」编译错误。

**注释段规则**：文件开头由「空行 / `#!` 行 / `#biu:` 行」构成；空行与 `#!` 行为兼容性内容（被忽略，无实际语义）；出现其它不符合规则的行（普通代码行 / 其它 `#` 注释行）后注释段结束。解析完成后 tokenizer 被重置到文件开始（由解析函数完成），正常编译流程继续（[compile.md](../compile.md) §6.4）。

**处理时机与依赖流程**：`compile` 协程在编译器注释解析后（`CompileContext::parseCompilerComments(current, resolver)`——就地解析各指令的模块名（ROOT/LIBS 头、失败静默跳过），返回**目标 ModulePath 列表**）、parse **之前**，将所有目标 module 全部 emit（环检测「import 循环依赖」，dependents 传递闭包）→ `co_await` 逐个等待完成（挂起释放 worker 线程）→ 依次执行各目标 module 的 macro 入口函数修改当前编译上下文（注入未实现，当前为无操作 stub；[compile.md](../compile.md) §6.2/§6.3、[roadmap.md](../roadmap.md) §1）。

---

## 3. 其他内容、已知问题与限制

### 3.1 示例与验证输出

`demo.biu`（当前唯一示例，2026-08-19 由当前实现实测输出）：

```
macro block demo
macro stmt dbgStmt None Keyword("debugger")
```

Token 流（实测）：

```
<Word,1@1:1> `macro`
<Word,1@1:7> `block`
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
<EOL,0@2:44> ``
<EndOfFile,0@2:44> ``
```

AST（实测）：

```
builtin/commonBlock<0> at demo.biu:1:1 [
  builtin/macro_block<0> at demo.biu:1:1 [
    /<0> at demo.biu:1:1 [                     -- 根节点 SeqNode（组合子包装，规则键为空）
      <Word,1@1:1> `macro`
      <Word,1@1:7> `block`
      <Word,0@1:13> `demo`
    ]
  ]
  builtin/macro_stmt<0> at demo.biu:2:1 [
    /<0> at demo.biu:2:1 [                     -- 根节点 SeqNode（无 `:`、无子块）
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
    ]
  ]
]
```

> 注：以上 AST dump 根为 `builtin/commonBlock`，来自**直接块解析**路径（`parseAll` = `block->parse(stream, 0)`，不经 `parseTopLevel`）。`biu build` 的 `parseTopLevel` 路径（[compile.md](../compile.md) §2）会在此基础上把文件根 block 再包装进 `builtin/moduleRoot` 节点：子0 = 本 dump 的文件根 block（承载 `biu_module$init` 入口）、子1 = 增补的空 `commonBlock` 节点（承载 `biu_module$macro` 入口）。

macro-import 由编译器注释 `#biu:macro <qualified_name>` 触发（§2.8、[compile.md](../compile.md) §6.4）——`#` 行在 tokenizer 中整行作为单个 `EOL` token，**不产生任何 AST 节点**，故无文法/ AST dump 形态；其解析在 token 级完成（`CompileContext::parseCompilerComments()`），并伴随 tokenizer 重置到文件开始。

对应语义检查结果（实测）：**语义检查不再登记任何内容**（宏登记数据结构已随请求 K 移除）——三条 macro 语句仅通过文件根 block 归属检查（直接 parent 为文件根 block、祖父 rule 为 `builtin/moduleRoot`）；宏注册操作编译进模块的 macro 入口函数（`biu_module$macro$*`），运行期经宏入口 `args` 的 `biu_native`（指向编译器上下文）访问（见 §3.3、[compile.md](../compile.md) §5/§6.2）。

### 3.2 已知问题与限制

> 以下限制与未实现事项已统一收录于 [roadmap.md](../roadmap.md)（总表），随实现进度同步更新。

1. **自举不是目标**：四条宏规则由 `initMacrosStmt()` C++ 硬编码注册（§2 各节的 macro 格式自描述仅是文档约定，不构成实现目标）；`macro_block` / `macro_stmt` 的名字解析、`+` 的继承/扩展语义、`None` / `qualified_name` 的类别绑定均属未来语义层工作，当前仅做语法匹配。
2. **表达式不跨行**：宏表达式在行内消费，行尾 `EOL` 终止；不支持跨行宏表达式。
3. **宏语句均无子块**：`StmtRule.subBlock` 机制框架已实现（见 [parser.md](parser.md) §5），但宏语法层面暂无对应形式——带子块的语句（如旧版 `macro stmt ... : <block>`）当前无法用宏语句表达，属未来扩展。
4. **macro 语句必须位于文件根 block 下**：语义检查阶段（[compile.md](../compile.md) §5，`CompileContext::semanticCheck` 分发的语义检查规则）校验每条 macro 语句的直接 parent 必须是文件根 block（`commonBlock`），且该 block 的祖父节点 rule 必须为 `builtin/moduleRoot`（`parseTopLevel` 包装出的顶层结构，见 [compile.md](../compile.md) §2）——即宏语句必须是文件根 block 的直接子语句（等价于顶层语句）；parent 缺失、祖父缺失或祖父 rule 不是 `moduleRoot`（如置于子 block 内）时抛「macro 语句必须在文件根 block 下」。
5. **macro-import 宏规则注入未实现**：编译器注释 `#biu:macro <qualified_name>` 的格式与合法性校验、注释段解析（`CompileContext::parseCompilerComments()`，解析后 tokenizer 重置到文件开始）与依赖编译流程（解析目标、环检测、全部 emit + 挂起等待、错误传播，经 `CompileManager`，见 §2.8、[compile.md](../compile.md) §6.4）均已实现；将外部包的宏规则实际注入当前编译上下文（运行期执行目标 module 的 macro 入口）尚未实现（[compile.md](../compile.md) §6.2、[roadmap.md](../roadmap.md) §1）。

### 3.3 实现参考索引

| 内容 | 位置 |
|---|---|
| 宏语句/宏表达式规则注册（`initMacrosStmt`） | `src/biuc/macro.hpp` |
| `MacroExpId` 枚举（`Identifier`…`Select`） | `src/biuc/macro.hpp` |
| 组合子与表达式引擎（`TokenNode` / `SeqNode` / `SelectNode` / `RepeatNode` / `Expression` / `StmtRule` / `BlockRule`；框架说明见 [parser.md](parser.md)） | `src/biuc/parser.hpp`、`src/biuc/parser.cpp` |
| 终结符定义（`identifier` / `keyword` / `str` / `int`） | [tokenizer.md](tokenizer.md) §3.1 |
| 派生规则 `qualified_name`（macro_exp 格式定义） | 本文 §2.2 |
| 文法装配（共享 keyword 词表当前共 35 词；`initMacrosStmt` 注册 `macro`/`block`/`import`，`initCommonExp` 注册 `not`/`is`/`and`/`xor`/`or`/`await`/`Self`/`self`，其余由各语句/声明/引用装配器注册；完整集合见 [tokenizer.md](tokenizer.md) §3 与 [语言参考](../../language-reference/src/appendix/keywords-and-operators.md)）；`commonBlock`、表达式语句与一般表达式 `commonExp`（`initCommonExp`，见 [exp.md](exp.md)） | `src/biuc/compile.hpp`（`CompileContext` 构造注册） |
| 语义检查（注册于 `transforms` 表：`macro.hpp` `initMacrosStmt` 为三条 macro 规则注册语义检查回调——仅校验 macro 语句位于文件根 block 下（祖父 rule 须为 `builtin/moduleRoot`），不再登记；`compile.hpp` `semanticCheck`（独立方法，返回 import 目标列表）驱动） | `src/biuc/transform.hpp` / `src/biuc/macro.hpp` |
| SyntaxConvert 挂载（`initMacrosStmt` 为三条 macro 规则注册 SyntaxConvert 回调：把语句转换为对应 `$IR/macro_*` 节点（rule 改 `{IR_RULE_SET, 同名}`、保留 token 树）按源码顺序追加到 moduleRoot 子1（macro 入口 block）并返回空数组；构造时先注册 `builtin/moduleRoot` 转换规则（最先注册、应用逆序最后执行，把根 rule 改为 `$IR/module`）、再注册 `builtin/commonBlock` 转换规则（把 moduleRoot 子0/子1 两个顶层 commonBlock 按在 `parent.subNodes` 中的下标包装为两个 `$IR/func`）；`$IR/macro_*` 运行期注册语义属 AST→MLIR 降级后续轮次） | `src/biuc/macro.hpp`、`src/biuc/compile.hpp`（`CompileContext` 构造）、`src/biuc/mlir_gen.hpp`（纯 `$IR` → MLIR，见 [compile.md](../compile.md) §3/§5/§6.2） |
| macro-import 依赖编译流程（编译器注释 `#biu:macro` 解析（`compile.hpp` `parseCompilerComments(current, resolver)`，返回目标 ModulePath 列表：ROOT/LIBS 头、失败静默跳过）→ 环检测 → 全部 emit + 挂起等待 → 错误传播；宏规则注入未实现） | `src/biuc/compile_manager.hpp` / `src/biuc/compile_manager.cpp` |
| 单元测试（宏文法与顶层装配集成：`macro_block`/`macro_block_add`/`macro_stmt` 三规则形态、`macro_exp` 全部表达式形态、demo.biu 全流程；本文档与 parser.md 为测试基准） | `test/macro_test.cpp` |
