# Mobius 解析部分（parser）参考

> 状态：反映当前实现（Mobius v0.1.0，`biuc`）。以源码为准，边界行为经实测确认（2026-08-15）。
> 实现位置：`src/biuc/parser.hpp`（AST、节点组合子、`BlockRule` / `StmtRule` / `Expression`）、`src/biuc/parser.cpp`（`BlockRule::parse` / `Expression::parse`）。
> 词法部分（tokenizer：token 类型、子类型、缩进/注释）见 [tokenizer.md](tokenizer.md)；基于本框架注册的具体宏文法见 [macro.md](macro.md)。

---

## 1. 定位与核心概念

解析层位于词法层之上：`TokenStream → 解析器 → AST`。解析器由三类可配置对象组成：

- **`Expression` —— 可定义的表达式（规则）**：通过优先级表 + 词表配置出的一种表达式文法，定义"表达式长什么样"。
- **`StmtRule`（stmt）—— 语句规则**：一条语句的形态 = 规则键 + 根节点（节点组合子树）+ 可选子块。
- **`BlockRule`（block）—— 语法块**：由**指定的若干 `StmtRule` 组成**的语句容器，决定"该场景下允许出现哪些语句"。

**设计原则**：

1. **同一文件可配置多条 `Expression` 规则**：表达式文法**不是**全局唯一——每条规则有自己的词表、优先级与组合方式，语句 / 块按需引用其一（当前语言注册两条：`builtin/macro_exp` 与 `commonExp`，见 §7/§8）。
2. **不同场景使用不同的 `Block` 规则**：同一语言可以在不同场景（顶层块、宏子块、局部块…）使用不同的块；块之间的差异**主要在于允许的 `StmtRule` 集合不同**——用块来约束"此处能写哪些语句"。
3. **块可以嵌套**：`StmtRule.subBlock` 使块递归构成层次；嵌套块可以是另一个 `BlockRule`（限制不同的 stmt 集合），也可以复用同一块。当前已注册的语句均无子块（机制保留，供后续宏语句/块语法使用）。

---

## 2. 数据流

```
TokenStream（token 缓冲 + 任意位置回溯）
   │  parseNode：std::any 内容按 typeid 分派
   ▼
节点组合子：TokenNode / SeqNode / SelectNode / RepeatNode / Expression::Ptr
   ▼
StmtRule（语句规则：根节点 + 可选子块）
   ▼
BlockRule（语法块：由指定的 StmtRule 组成）
   ▼
AST（RuleKey + subId + 位置 + 子节点，debug() 树状打印）
```

---

## 3. AST

- **`RuleKey`** = `{module, rule}`（`std::tuple<u8string, u8string>`），如 `builtin/macro_stmt`。
- **`AST`**：`rule`（规则键）、`subId`（规则内节点序号）、`filename`、`position`（`CodePosition`）、`subNodes`（`std::variant<monostate, Token, AST>`）、`comments`（原始 AST 根节点可选注释集合）、`parent`（父节点指针，默认 `nullptr`）。
- 组合子包装节点（`SeqNode` / `RepeatNode`）产生**空规则键** `/<0>` 的中间节点；`Expression` 产出的节点带自身规则键（如 `builtin/macro_exp<subId>`）。
- `debug()` 生成缩进树状文本：每行 `rule/subId` + `at 文件名:行:列`，缩进表示嵌套。
- **文件根包装（moduleRoot）**：`CompileContext::parseTopLevel`（[compile.md](../compile.md) §2）返回的最终树根为 `builtin/moduleRoot` 节点——**子0 = 文件根 block**（`builtin/commonBlock`，承载 `biu_module$init` 入口）、**子1 = 增补的空 `commonBlock` 节点**（承载 `biu_module$macro` 入口）。直接块解析路径（如测试的 `parseAll` = `block->parse(stream, 0)`）不经过该包装，树根即 `commonBlock`。

### 3.1 parent 指针与 linkParents

- **`parent` 默认 `nullptr`**：组合子内部构造 AST 时均不设置 parent，既有解析逻辑零影响。
- **按值存储 → 地址不稳定**：AST 节点以值语义存放在 `vector<ASTSub>` 中，解析过程中（组合子回溯、移动）节点地址不断变化——**不能在解析时维护 parent 链**。
- **`linkParents(root)` 后处理**（`src/biuc/parser.hpp`）：在 **parseTopLevel 返回后的最终树**上调用一次，递归为每个子节点设置 `parent`（根节点的 `parent` 置空，其余节点指向其父节点）。此后不再移动 / 拷贝该树，否则 parent 失效。
- **调用方**：`CompileContext::runTransforms`（[compile.md](../compile.md) §5）在 transform 管线入口调用 `linkParents`（见 §8）。

### 3.2 位置补齐（`CodePosition` 与 `fillMissingPositions`）

位置是 MLIR `FileLineColLoc` 与 DWARF 行表的唯一来源（[compile.md](../compile.md) §11），因此「没有位置」必须是**可判定的**、并且**能被补齐**：

- **`CodePosition` 有默认成员初值**（`row = 0, col = 0`）：`struct CodePosition { int row = 0; int col = 0; };`。手工构造 `AST n;`（公开 API `generateIR` 的调用方、未来新增规则）不会读到不确定值，缺位置恒为 `{0,0}`。
- **`parseTopLevel` 继承**：包装出的 `moduleRoot` 与增补的 macro-carrier `commonBlock` 自身没有源位置，继承文件根 block 的位置（与继承 `filename` 同一手法——先取副本再 `std::move`）。
- **`fillMissingPositions(AST&)`（`src/biuc/parser.hpp`）**：后序遍历，位置缺失（`row`/`col` 非正）或 `filename` 缺失的节点**继承父节点**的值；根仍缺失 → `{1,1}`。由 `CompileContext::runTransforms` 在**全部 SyntaxConvert 之后**调用一次（见 [compile.md](../compile.md) §5），因此不影响转换回调内部按位置做的比较（macro 语句按位置插入、import 别名按位置匹配）；幂等。
- 补齐后的树满足「每个 AST 节点都有非空 `filename` 且 `row/col >= 1`」，`$IR` 树里不存在 `{0,0}` 节点。

### 3.3 注释保留（可选）

- `CompileContext::parseTopLevel(bool preserveComments = false)` 支持**可选**的原始 AST 注释保留；默认关闭，既有解析结果/编译路径不变。
- 开启时，`parseTopLevel` 返回的原始 `moduleRoot` 根节点的 `comments` 按源码顺序包含本次解析范围内全部 `#` 注释，每条为 `CommentTrivia{text, position, trailing}`：
  - `text` 为从 `#` 到行尾的完整原文；
  - `position` 为注释起始 `row:col`；
  - `trailing` 为 true 表示同一源码行在注释前已有代码 token（行尾注释），false 表示独立注释行。
- 注释来自 token 流缓存区间扫描（每个缓存 token 只检查一次），因此解析器回溯、重读不会产生重复；文件头 `#biu:` / `#!`、独立注释、行尾注释、块头冒号后注释与文件尾注释均收集。
- 注释集合只附在**原始 AST** 根节点；不改变语法树规则、`subId`、位置或 token 子节点。解析失败仍抛原错误、不返回部分结果。transform 之后的 `$IR` 树不承诺维护 `comments`。
- 编译器注释预解析会消费文件头注释并在 `parseCompilerComments` 末尾执行 `lexer.reset(0)`；因此先预解析再 `parseTopLevel(true)` 仍可从文件头重新收集注释。

---

## 4. 节点组合子

`parseNode(std::any, stream)` 按 `std::any` 的 `typeid` 分派到对应组合子，**全部支持失败复位 token 流**（`getPos()` / `reset(pos)`）：

| 组合子 | 语义 |
|---|---|
| `TokenNode` | 精确匹配一个 token：类型 + 子类型 + 可选指定原文（`specValue` 为空则仅按类型/子类型匹配） |
| `SeqNode` | 按序匹配子节点序列，任一失败整体失败并复位 |
| `SelectNode` | 依次尝试子节点，第一个成功者胜出 |
| `RepeatNode` | 循环匹配子节点，`min` / `max` 约束（`max = std::string::npos` 表示不限）；循环内匹配失败但数量落在 `[min, max]` 内时正常结束 |
| `Expression::Ptr` | 直接嵌入一个表达式规则（分派到 `Expression::parse`） |

组合子可任意嵌套（`std::any` 保存），构成语句规则 / 表达式运算的子树。

---

## 5. StmtRule（语句规则）

```
StmtRule = { rule, attr, rootNode, subBlock? }
attr     = { category, head, next, tail, tailable }   -- 分组属性，见下
```

**分组属性**（`StmtAttr`，[../compile.md](../compile.md) §5.3）：BlockCategory 阶段据此把
**连续的同号分组语句**打包成一个子 block。

| 字段 | 含义 | 默认值 |
|---|---|---|
| `category` | 分组编号；`0` = 默认分组（不参与分组） | `0` |
| `head` | 允许作为分组的第一条语句 | `true` |
| `next` | 允许作为分组内的接续语句（非第一条） | `true` |
| `tail` | 必须作为分组的结尾语句（命中后不再合并后续同组语句） | `false` |
| `tailable` | 允许作为 **sub-block（= 分组 block）的最后一条语句**；`false` 表示「后面必须还有语句」（循环标签 `~>` 即如此，见 [loop.md](loop.md) §3） | `true` |

构造签名保留拆开的 `category` 实参——`StmtRule(rule, category, rootNode, subBlock)`，其余四个
属性按默认值，需要时在使用点改写（`rule->attr.head = false` / `rule->attr.tailable = false` 等）。
`block` 节点同样视为 `head = next = tailable = true`、`tail = false`。

- `rootNode`：`std::any` 形式的节点组合子树（`TokenNode` / `SeqNode` / `SelectNode` / `RepeatNode` / `Expression::Ptr` 任意嵌套）。
- **解析逻辑**（`StmtRule::parse(stream, level)`）：
  1. 匹配 `rootNode`，失败即整体失败并复位；
  2. 若 `subBlock != nullptr`：要求紧跟 `:`（Symbol）+ `EOL`，随后以 `level + 1` 递归解析子块（子块节点进入 AST 子节点）；
  3. 否则：要求行尾 `EOL`。
  - `:` 与 `EOL` 仅被消费，**不进入 AST 子节点**。
- 语句规则本身**不处理缩进**：缩进由 tokenizer 的 `Indent` / `Dedent` token 与所在 `BlockRule` 的层级协作维护。
- **`subBlock` 非空 = 带缩进子块**：`rootNode` 之后必须紧跟 `:` + 行尾，随后以 `level + 1` 递归解析该块，
  子块 AST 作为语句的**最后一个**子节点。子块可以指向**本块规则自身**（自递归）——条件控制语句
  即如此：`ifStmt` / `elifStmt` / `elseStmt` 的 `subBlock` 都是 `commonBlock`，因此可以任意嵌套
  （[if.md](if.md) §1）。

---

## 6. BlockRule（语法块）

```
BlockRule = { rule, subRules }      -- subRules：指定的 StmtRule 集合
```

**语法块 = 由指定的语句规则组成**：`subRules` 即该块允许出现的语句集合；不同场景的块靠不同的 `subRules` 区分（设计原则 2）。

**解析逻辑**（`BlockRule::parse(stream, level)`）：

- **多行 / 单行判定**：`level == 0` 或首 token 为 `Indent` → **多行块**；否则 **单行块**。
- **多行块**：跳过 `EOL`；以 `EndOfFile` 或 `Dedent` 结束（非多行块遇到 `Dedent` 抛 `unexplained dedent.`）。对每个语句位置，按 `subRules` **逆序**尝试（后注册者优先匹配，设计决策，见 §9.2），首个成功者胜出；全部失败抛 `block parse failed.`。
- **单行块**：解析一条语句即返回（如 `:` + `EOL` 后紧跟同层语句的场景）。
- `level` 为缩进层级计数：`StmtRule` 解析子块时传 `level + 1`，实现递归嵌套。

---

## 7. Expression（可定义的表达式）

```
Expression = { rule, opTable, wordMap, wordTypes }
```

- **`opTable`**：`vector<vector<OpDesc>>` 优先级表，下标 0 优先级最高；`OpDesc` = `{type, subId, subRule}`，同一层按序尝试：
  - `OpType::VarLike`：原子词 / 子表达式（`subRule` 可为 `SeqNode`，如 `( exp )` 递归）；
  - `OpType::PostUnary`：后缀运算符（如 `Def` / `Repeat` / `Member`）；
  - `OpType::PreUnary`：前缀运算符；
  - `OpType::Binary`：中缀运算符（左结合）。
- **`wordMap`**：`{TokenType, subtype, 词形} → subId`，把特定 token 映射为表达式原子节点。键构造见 `wordKey(type, subtype, word = {})`：**词形留空 = 通配**（该类型 + 子类型的任意词形均命中，用于标识符 / 整数 / 字符串原子），**给出词形 = 精确匹配 token 原文**（用于与其它同 subtype token 不可区分的关键字原子，如 `commonExp` 的 `Self`——所有关键字共用 subtype 1，只按 subtype 登记会把 `not` 等词形运算符也当成原子）。查表时**精确词形优先、其次通配**（`Expression::parseWord`）。
- **`wordTypes`**：参与原子的 token 类型集合（如 `Word` / `Str` / `Int`）。
- **解析**：Pratt 风格——`symbolStack` + `opLevelStack` 完成左结合折叠；当前 token 类型在 `wordTypes` 中且 `{类型, 子类型, 词形}`（精确优先，其次通配）在 `wordMap` 中时作为原子入栈，否则按优先级表逐层尝试运算符；`Binary` 折叠需 ≥3 元素、`PreUnary` 需 ≥2 元素，不足则整体失败复位。匹配为**确定性单遍**进行，第一个 token 即可识别具体规则，失败不回退重试（设计决策，见 §9.1）。
- **设计定位**：表达式是**可定义的**——通过配置定义出一种文法；**同一文件可配置多条 `Expression` 规则**（各自独立词表 / 优先级，见 §1 设计原则 1）。当前语言注册两条：`builtin/macro_exp`（**仅用于宏语句**，具体配置见 [macro.md](macro.md) §2.6）与 `commonExp`（表达式语句的根节点，见 §8 与 [exp.md](exp.md)）。

---

## 8. 当前实现状态

> 本节的留空 / 未来事项已统一收录于 [roadmap.md](../roadmap.md)（总表），随实现进度同步更新。

- **装配**（`CompileContext` 构造，`src/biuc/compile.hpp`；`test/grammar_test_util.hpp` 的 `makeStandardBlock` 为其复刻（宏与 commonExp 两测试文件共用）——两处对 `commonExp` 同步调用 `initCommonExp`）：`commonBlock`（顶层块：`pass` 语句 + `expression-stmt` 规则 + `initMacrosStmt` 注册的宏规则 + `initImportsStmt` 注册的 import 规则）+ `initStandardTokenStream`（关键词表，含 `initCommonExp` 插入的 6 个词形运算符关键字 `not`/`is`/`and`/`xor`/`or`/`await` 与关键字原子 `Self`/`self`），`initMacrosStmt` 插入的 `macro`/`block`/`import`，`pass`，以及各语句/声明/引用规则插入的关键字（`let`/`const`、`if`/`elif`/`else`、`while`/`for`/`in`/`block`/`break`/`continue`、`def`、`return`、`raise`/`try`/`except`/`finally`/`as`、`enum`、`interface`、`class`/`mixin`、`ref`、`import`/`from`/`as`）；`demo.biu` 的完整 token 流与 AST 见 [macro.md](macro.md) §3.1。
- **语义检查**（`CompileContext::runTransforms`，`src/biuc/compile.hpp`）：`biu build` 在 `parseTopLevel` 成功后调用 transform 管线。入口先 `linkParents(root)`（§3.1）建立 parent 链，再按五阶段顺序先遍历 transform 阶段、按阶段要求遍历——语义检查等节点驱动阶段按源码顺序先序遍历 AST、逐节点按 `RuleKey` 分发到 `transforms` 表注册的规则回调（内置四条 macro 语句规则的语义检查回调仅校验 macro 语句位于文件根 block 下——直接 parent 为文件根 block 且祖父 rule 为 `builtin/moduleRoot`，见 [macro.md](macro.md) §3.2；不再登记——宏注册运行期经模块 macro 入口进行，见 [compile.md](../compile.md) §5/§6.2；包名段合法性由解析层覆盖）。
- **表达式**：当前语言注册两条 `Expression` 规则：`builtin/macro_exp`（`macro.hpp` 中 `ruleExp`，**仅用于宏语句**的 `<macro_exp>` 槽位）与 `commonExp`（`expression-stmt` 的根节点）——两者均配置了 `rule` + `wordTypes` + `wordMap` + `opTable`。`commonExp` 由 `src/biuc/exp.hpp` 的 `initCommonExp` 装配为**完整 14 层运算符优先级表**（优先级 0–13：层 0 VarLike `SubExp`（括号）/`FuncType`（`{参数 -> 返回}`）、层 1 PostUnary `Member`/`FuncCall`/`Index`/`TypeSpec`、层 2 PreUnary `Neg`/`LogicNot`/`BitNot`、层 3-11 与层 13 Binary（算术/移位/位/比较/`is`/逻辑/`:` Range）、层 12 PreUnary `await`）+ 四个操作数原子（标识符 `Var` / `Int` / `Str`，以及关键字原子 `Self`（表示「当前类型的无名 `TypeVar`」）与 `self`（读取当前函数对象接收者槽），用 `wordMap` 的精确词形键登记），并把 `not`/`is`/`and`/`xor`/`or`/`await` 六个词形运算符与 `Self`/`self` 插入关键词表（保留字，不可作标识符/成员名）；表达式语句**可用**——裸标识符 / 整数 / 字符串等单行源码解析为 `builtin/expression-stmt`（原子、逐层运算符、`builtin.Operator` 可重载登记（22 符号，末尾 `Hash` 仅重载用、无语法形式）、比较协议 Compare 与已知解析限制见 [exp.md](exp.md)）。
- **块**：当前有三个**内置**块：`commonBlock`（顶层 / 函数体级通用块，`blocks[0]`，恒为解析入口）、`enumBlock`（[enum.md](enum.md) §1：只装配 `enumItem`，**不配置** expression 规则 → 块内非枚举项一律 `block parse failed.`）与 `interfaceBlock`（[interface.md](interface.md) §1：只装配 `iVar` / `iFunc`，同样**不配置** expression 规则 → 块内非接口成员一律 `block parse failed.`）。`StmtRule.subBlock` 机制为每条语句提供缩进子块（`def` / `if` / `while` / `for` / `block` / `enum` / `interface` 都用它）；宏语句均无子块（见 [macro.md](macro.md) §2）；「由用户 macro 动态定义新块」仍属未来工作。

---

## 9. 设计决策

以下行为是**有意设计**（设计功能，非缺陷）：

1. **表达式单遍匹配、无回退（设计功能）**：`Expression` 的匹配是**确定性、单遍**的——按顺序逐个消费 token，不保存任何"可回退的备选解释"：
   - 当前 token 命中 `wordTypes` + `wordMap`（`{类型, 子类型, 词形}` → `subId`，精确词形优先、其次通配）即作为原子立即入栈——**第一个 token 即可识别具体规则**；
   - 否则按优先级表（高层优先）在当前 token 上匹配运算符原文（`specValue`），命中则继续；
   - 两者都不中则整体失败——**不存在"匹配失败后回退重新匹配"**。
   - 失败时（折叠失败或收尾 `symbolStack` 非 1）仅**整体复位到表达式起点**返回 `std::nullopt`，交由上层（`StmtRule` / `BlockRule`）决定是否尝试其他规则。
   - `Expression::parse` 中被注释的 `ctx.mark/reset`（上下文回滚）即因这一设计而不再需要——表达式解析不修改、不依赖上下文；代价是上下文相关文法（如嵌套宏）暂不支持（属未来语义层工作，见 [roadmap.md](../roadmap.md) §1）。
2. **块规则逆序匹配（设计功能）**：`BlockRule` 对 `subRules` **从后向前**尝试，**后注册者优先匹配**——新语句规则追加到块尾即自动获得更高优先级（可覆盖/细化先注册的同形规则），无需调整已有注册顺序。当前 `commonBlock` 的匹配顺序即由此决定：`importVarAlias` > `importVar` > `importModAlias` > `importMod` > `macro_stmt` > `macro_block_add` > `macro_block` > `pass` > `expression-stmt`（import 四条规则最后注册 → 最先尝试，见 [import.md](import.md) §1；宏见 [macro.md](macro.md) §2，macro-import 已非语句——经编译器注释 `#biu:macro` 触发，见 [macro.md](macro.md) §2.8）。

---

## 10. 已知问题与注意事项

1. **`unexplained dedent.` 触发点**：非多行块解析中遇到 `Dedent` 即抛错——典型场景是 `:` + `EOL` 之后带子块的语句以**去缩进行**开头。当前宏语句均无子块，该场景不再由宏文法触发（由 `test/parser_test.cpp` 的自包含迷你文法覆盖）。

---

## 11. 实现参考索引

| 内容 | 位置 |
|---|---|
| `AST` / `RuleKey` / `parseNode` 分派、`TokenNode` / `SeqNode` / `SelectNode` / `RepeatNode`、`linkParents`（§3.1） | `src/biuc/parser.hpp` |
| `Expression` 配置（`opTable` / `wordMap`（键含词形，构造用 `wordKey`）/ `wordTypes`）、`parseWord` 原子查表（精确词形优先、其次通配）、`StmtRule` | `src/biuc/parser.hpp` |
| `BlockRule::parse`（多行/单行块、逆序匹配、`block parse failed.` / `unexplained dedent.`） | `src/biuc/parser.cpp` |
| `Expression::parse`（`symbolStack` / `opLevelStack` 折叠） | `src/biuc/parser.cpp` |
| 顶层块装配、`pass`、`expression-stmt`、编译器注释解析（`parseCompilerComments(current, resolver)`，见 [compile.md](../compile.md) §6.4）、语义检查（`CompileContext::semanticCheck`，独立方法，返回 import 目标列表，见 [compile.md](../compile.md) §5；三条 macro 规则与四条 import 规则的语义检查回调注册于 `transforms` 表，import 语义见 [import.md](import.md) §3）与 transform 管线（`CompileContext::runTransforms`，§8；不再含语义检查阶段） | `src/biuc/compile.hpp` |
| 宏文法（基于本框架注册的 `macro_block` / `macro_block_add` / `macro_stmt` 规则与 `macro_exp` 表达式） | `src/biuc/macro.hpp` |
| import 语句文法（`importMod` / `importModAlias` / `importVar` / `importVarAlias` 四条语句规则 + 关键字 `import` / `from` / `as` + 三阶段回调与 `$IR/import` 构造） | `src/biuc/import.hpp`、[import.md](import.md) |
| 一般表达式文法 `commonExp`（`CommonExpId` 枚举、6 词形运算符关键字、原子 wordMap、14 层 opTable 装配）与规格 | `src/biuc/exp.hpp`、[exp.md](exp.md) |
| 单元测试（parser 引擎：TokenNode/SeqNode/SelectNode/RepeatNode 各 Node 的 parse 直接用例、表达式引擎、块/语句规则；自包含迷你文法驱动，本文档为测试基准） | `test/parser_test.cpp` |
