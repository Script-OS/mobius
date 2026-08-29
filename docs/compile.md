# Mobius 编译管线（compile）参考

> 状态：反映当前设计（Mobius v0.1.0，`biuc`）。**本文件为编译管线规格：单 module 编译流程、编译上下文、RuleKey、公开内容、transform 五阶段、多 module 编译、可执行文件入口点**。
> 实现位置：`src/biuc/compile.hpp`（编译上下文与 transform 规则表骨架）；词法 / 语法 / 宏部分见 [grammar/tokenizer.md](grammar/tokenizer.md)、[grammar/parser.md](grammar/parser.md)、[grammar/macro.md](grammar/macro.md)。
> 所有尚未实现 / 留空事项统一收录于 [roadmap.md](roadmap.md)（总表）并交叉引用本文件（见 §10）。

---

## 1. 概述与单 module 编译流程

**Mobius 的编译器中间语言（IR）为 MLIR**。本机已安装 MLIR 20.1.8（`/usr/lib/llvm-20`）：`include/mlir/` 与 `include/mlir-c/` 头文件齐全，`lib/` 含 `libMLIR.so`（+ `.so.20.1`）、runner 工具共享库与大量静态归档，`bin/` 含 `mlir-opt` / `mlir-translate` / `mlir-runner` 等工具。

构建接线（`CMakeLists.txt`）：本机该安装的 `MLIRConfig.cmake` 依赖 `find_package(LLVM 20.1.8 EXACT REQUIRED CONFIG)`，而本机**无 LLVM 20 的 cmake 配置**（`/usr/lib/llvm-20/lib/cmake/` 下仅有 `mlir/`），故 `find_package(MLIR REQUIRED CONFIG)` 不可用；改为按缓存变量 `MLIR_ROOT` **直接定位**头文件与库（`find_path` / `find_library`）。本安装中 `mlir-c/` 的 C API 符号不在 `libMLIR.so` 内，而是拆分在静态库（如 `libMLIRCAPIIR.a` 含 `mlirContextCreate`），故冒烟测试同时链接 C API 静态库 + `libMLIR.so` + 系统 `libLLVM-20.so`（详见 CMakeLists 注释与 [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §7 已知问题 #1）。`test/mlir_smoke_test.cpp` 为独立冒烟测试（非 Catch2，单独注册 ctest 用例），验证 MLIR 头文件可用、`libMLIR.so` 可链接且运行期可加载（其运行期依赖如 `libLLVM.so.20.1` 解析失败仅本用例失败，不影响既有测试）。

编译一个 module 的主要流程：

1. **构造一个独立的基本编译上下文**（`CompileContext`，见 §2）。每个 module 之间上下文相互独立、互不共享。
2. **逐步解析代码文件到 AST**：上下文内建词法读取器（①）与语法解释环境（②），将源文件逐步解析为 AST 结构。
3. 解析产物 AST 的每个节点携带 **`RuleKey`**（见 §3）——标识该 AST 节点对应的**具体语法规则**。
4. 按照具体语法条目的规则（规则逻辑**内置实现**或**通过 macro 定义**）做 AST 转换 / 替换（**transform**，见 §5），直到转换到最基本的语法层；同时**存储公开内容**的相关信息（见 §4）。
5. 最基本的语法层 RuleKey 的规则集叫 **`$IR`**（`transform.hpp` 常量 `IR_RULE_SET`）。将完全由 `$IR` 构成的 AST 树转换为实际的 **MLIR 代码**（AST→MLIR 降级，未实现，见 §9/§10）。
6. 后续根据配置的**具体编译目标**，将 MLIR 编译为具体的二进制文件（按目标配置选择 LLVM 后端流水线，未实现）。

```
.biu 源文件
   │
   ① 构造独立编译上下文 CompileContext（每 module 一个，互不共享）
   │
   ② 词法读取（①组件：TokenStream / Tokenizer，见 tokenizer.md）
   │
   ③ 逐步解析 → AST（节点携带 RuleKey：规则集 + 语法条目，见 parser.md）
   │
   ④ 按语法条目规则 transform（内置实现或 macro 定义，见 §5）
   │     ├─ 语法转换直至全部降至规则集 $IR
   │     └─ 同时登记公开内容（非下划线开头名称，见 §4）
   │
   ⑤ 纯 $IR AST → MLIR 代码（AST→MLIR 降级，未实现）
   │
   ⑥ 按配置的编译目标将 MLIR 编译为具体二进制
```

多 module 的关联（`import` / `macro-import` / 任务队列 / JIT）见 §6；可执行文件的入口点构造见 §7；CLI 接口已定义（程序 `biu`，子命令 `pkg init` / `build`，见 §8 与 [cli.md](cli.md)）。

---

## 2. 编译上下文

一个独立的编译上下文（`CompileContext`，`src/biuc/compile.hpp`）包括：

| 组件 | 内容 | 说明 |
|---|---|---|
| ① 词法读取器 | `TokenStream lexer` | 对目标文件的词法读取器（内含 `Tokenizer`，见 [grammar/tokenizer.md](grammar/tokenizer.md)）；可按文件路径构造（`CompileContext(filename)`）或注入已有 `TokenStream`（测试 / REPL 复用） |
| ② 语法解释环境 | `blocks` / `expressions` / `commonBlock` | 独立于其他 module 的语法规则表（block 规则与 expression 规则，见 [grammar/parser.md](grammar/parser.md)）；**可被 macro 扩展**（`macro block` / `macro stmt` 注入新规则，见 §6.2） |
| ③ transform 规则表 | `transforms` | 独立于其他 module 的 transform 规则表（按 `RuleKey` 索引，见 §5）；**可被 macro 扩展**（macro 可为新语法条目注册各阶段行为） |

另含：

- **关键字词表**（`keywords`）：`shared_ptr<set<u8string>>`，供 tokenizer 子类型判定（`KeywordTokenId`）使用，与语法解释环境共享；macro 注入的新关键字也写入该词表。
- **公开内容登记表**（`publics`）：`vector<PublicEntry>`，transform 过程中登记的跨 module 可见名称（见 §4）。
- **顶层语法**（`commonBlock`）：当前唯一的顶层块规则。`parseTopLevel()`（`compile.hpp`）先以 `commonBlock->parse(lexer, 0)`（多行模式，跳过 EOL、逆序匹配子规则、EOF 结束）解析出**文件根 block**，再将其包装进 `builtin/moduleRoot` 节点返回——`parseTopLevel` 返回的最终树根即 `moduleRoot`：**子0 = 文件根 block**（承载 `biu_module$init` 入口，见 §7），**子1 = 增补的空 `commonBlock` 节点**（承载 `biu_module$macro` 入口，见 §6.2）。

`CompileContext` 构造时装配**内置环境**，装配逻辑即本构造函数所执行（`test/macro_test.cpp` 的 `makeStandardBlock` 为其复刻，[grammar/parser.md](grammar/parser.md) §8、[grammar/macro.md](grammar/macro.md) §3.3）：

1. `initStandardTokenStream(lexer, keywords)` 注册标识符 / 关键字两个 Word 子类型；
2. 建 `expression-stmt` 规则（`commonExp`，规则键 `{builtin, expression-stmt}`）、`commonBlock`（规则键 `{builtin, commonBlock}`）；
3. 插入关键字 `pass` 并注册 `pass` 语句规则（`{builtin, pass}`）；
4. `initMacrosStmt(commonBlock, keywords, transforms)` 注册内置宏文法（`macro block` / `macro block A + B` / `macro stmt` / `macro import` 与宏表达式 `macro_exp`；并把 `macro`、`import` 注册为关键字），并在 `transforms` 表注册四条内置 macro 语句的 transform 规则——为 `builtin/macro_block`、`builtin/macro_block_add`、`builtin/macro_stmt`、`builtin/macro_import` 各注册一条 `TransformRule`（语义检查阶段回调仅校验 macro 语句位于文件根 block 下——直接 parent 为文件根 block 且祖父 rule 为 `builtin/moduleRoot`，见 §5；其余阶段未设置）；
5. `blocks.push_back(commonBlock)`、`expressions.push_back(commonExp)` 登记语法解释环境。

**独立原则**：编译上下文按 module 独立构造，**module 之间不共享任何组件**（词法读取器、语法解释环境、transform 规则表各自独立）。这与 module/package 解析侧现状一致——`resolveModule` 每次重新读 `package.yaml` 与目录、无解析缓存（[module.md](module.md) §6）。

---

## 3. RuleKey：规则集与语法条目

**`RuleKey` = （规则集，语法条目）二元组**（`std::tuple<u8string, u8string>`，`src/biuc/parser.hpp`），如 `builtin/pass`、`builtin/macro_stmt`。AST 节点的 `rule` 字段标识该节点对应的具体语法规则（[grammar/parser.md](grammar/parser.md) §3）。

- **内置规则集 `builtin`**（`transform.hpp` 常量 `BUILTIN_RULE_SET`）：C++ 硬编码注册的语法条目归属该规则集（tokenizer 子类型、`commonBlock` / `expression-stmt` / `pass`、宏文法系列）。
- **最底层语法层规则集 `$IR`**（`transform.hpp` 常量 `IR_RULE_SET`）：transform 的目标语法层；**完全由 `$IR` 构成的 AST 树可直接转换为 MLIR**（§1 流程⑤）。`$IR` 的具体语法条目（指令形态）由 AST→MLIR 降级设计定义，当前未定（见 §10）。
- **macro 定义的新语法条目**归属其声明时所在的规则集（由 `macro stmt` / `macro block` 声明指定）；新语法条目仅在别的 module 实际 `macro-import` 时才会被注入对应编译上下文（见 §6.2），未注入前不参与该上下文的解析与 transform。

---

## 4. 公开内容

**所有非下划线开头的名称，都视为可以在其他 module 中访问的信息**（函数内的局部变量不在讨论范围内）。判定函数 `isPublicName(name)`（`compile.hpp`）：

- 非空，且首字符不是 `_`（如 `main` / `init_entry` → 公开；`_internal` / `_` → 非公开；空名 → 非公开）。

**登记时机**：transform 的**变量名注册**阶段（§5）将模块级公开名称登记进 `publics`（`vector<PublicEntry>`）。`PublicEntry`：

| 字段 | 含义 |
|---|---|
| `name` | 公开名称（非下划线开头） |
| `rule` | 声明该名称的语法条目（`RuleKey`） |

**与 import 的关系**：被 import 的 module 编译完成后，其 `publics` 登记表构成该 module 对外暴露的名字集合；引用方通过名字解析这些公开内容（import 语句格式与名字解析语义留空，见 §6.1/§10）。变量名注册 / 名字解析的细节（统计、引用、索引分配）属于 §5 变量名注册阶段的行为定义，当前留空。

---

## 5. transform 过程（五阶段）

一个恰当的 transform 包含如下阶段（**允许一个 macro 条目同时为下述阶段指定不同的编译行为**）：

| 阶段 | `TransformStage` | 职责（示例） |
|---|---|---|
| 语义检查 | `SemanticCheck` | 语法条目级别的语义约束，如检查 `await` 是否在 async 上下文中 |
| block/category 转换 | `BlockCategory` | 将连续的语法打包成子语法块，方便后续处理，如 `if`-`elif`-`else` 打包 |
| 变量名注册 | `VarRegister` | 将变量 / 类型的名字汇总，便于统计、引用、分配索引 |
| 变量分析 | `VarAnalysis` | 检查变量是否在定义前使用、变量是否需要添加到闭包中等等 |
| 语法转换 | `SyntaxConvert` | 将当前规则集的 AST 转换为其他规则集的 AST（最终降至 `$IR`） |

**规则表**（`TransformRule`，`transform.hpp`）：按 `RuleKey` 索引的一条规则 = 语法条目 + 五个阶段各一个可选回调——语义检查 / block-category / 变量名注册 / 变量分析为 `std::optional<std::function<void(CompileContext&, AST&)>>`，语法转换（`syntaxConvert`）为 `std::optional<std::function<std::vector<AST>(CompileContext&, AST&)>>`（回调返回**替换节点向量**）；未设置的回调跳过该阶段。规则逻辑可以是**内置实现**（C++ 注册）或 **macro 定义**（注入规则表）。

**语法转换顺序**：`SyntaxConvert` 阶段按照规则**添加的数据逆序**进行。受限于 module 不允许循环引用（§6.1），**先注册的语法不会使用后注册的语法规则**，因此可以在一遍遍历后转换到最底层规则集 `$IR`（论证：依赖图按注册序有向无环，逆序应用各条 `SyntaxConvert` 规则时，被引用规则集必已先完成降级，无需回溯或重遍历）。每条规则对整棵树做**后序递归转换**（`convertNode`，`compile.hpp`）：AST 子节点先转换、结果 **splice 进父节点**（可替换 / 增殖）、**非 AST 子节点（token）原样保留**；**仅对规则匹配的节点（`ast.rule == transformer.rule`）调用 `syntaxConvert` 回调**，不匹配节点直接恒等返回；根转换结果必须恰为 1 个节点，否则抛 `wrong rule.`。

当前实现状态：五阶段定义与 `TransformRule` 结构已落地（`transform.hpp`）；**语义检查阶段已实现并注册进 transform 规则表**——`macro.hpp` 的 `initMacrosStmt` 为四条内置 macro 语句规则（`builtin/macro_block`、`builtin/macro_block_add`、`builtin/macro_stmt`、`builtin/macro_import`）各注册一条 `TransformRule`，语义检查阶段回调仅执行**文件根 block 归属检查**：macro 语句的直接 parent 必须是文件根 block（`commonBlock`），且其祖父节点的 rule 必须为 `builtin/moduleRoot`（即 macro 语句位于 `parseTopLevel` 包装出的文件根 block 之下），否则抛「macro 语句必须在文件根 block 下」。**语义检查不做任何 macro 注册操作**——macro 注册操作编译进模块的 macro 入口函数（`biu_module$macro$*`，见 §6.2），运行期经宏入口 `args` 的 `biu_native`（指向编译器上下文）访问（§6.2）。macro-import 的包名段合法性**由解析层覆盖**——关键字恒为 subtype-1（`KeywordTokenId`）、`qualified_name` 只消费 subtype-0 标识符、tokenizer 标识符谓词为整段 `IdentifierRE` 匹配，故关键字或含非标识符字符（如 `bad-name` 的 `-` 拆为 Symbol）的包名段在**解析期**即失败（`block parse failed.`，见 [grammar/macro.md](grammar/macro.md) §2.8），语义层不再做任何包名校验。`biu build` 在 `parseTopLevel` 成功后调用管线入口 `CompileContext::runTransforms(AST&)`：先对返回的最终树（根为 `builtin/moduleRoot` 节点，见 §2）`linkParents(root)` 建立 parent 链（[grammar/parser.md](grammar/parser.md) §3.1），再**先遍历 transform 阶段、按阶段要求选遍历策略**——语义检查 / block-category / 变量名注册 / 变量分析为**节点驱动**（按源码顺序先序遍历 AST，逐节点按 `RuleKey` 分发到 `transforms` 表注册的该阶段回调）；语法转换（`SyntaxConvert`）为**规则驱动**（按注册逆序逐条规则、对整棵树后序递归转换——`convertNode`：AST 子节点先转换、结果 splice 进父节点、非 AST 子节点（token）原样保留，仅对规则匹配的节点调用 `syntaxConvert` 回调、不匹配节点恒等返回，根转换结果须恰为 1 个节点否则抛 `wrong rule.`，见上文「语法转换顺序」）。其余四个阶段的具体行为仍留空（未注册任何规则），待语义层 / 代码生成阶段展开（登记 [roadmap.md](roadmap.md) §1，见 §10）。

---

## 6. 多 module 编译

### 6.1 import

- 当出现 `import` 语句时：若被引用的 module **尚未被编译**，**暂停**当前 module 编译，将目标 module 加入编译序列（任务队列），**等待**目标 module 编译完后继续当前 module 编译。
- 多个 module 之间的编译**可以并行进行**：通过一个**任务队列**管理需要编译的 module；需要指定一个 module 作为**入口点**（首个被编译的 module）。
- **module 不允许循环引用**（依赖图必须无环；循环引用属定义错误）。
- `import` 语句的具体格式**后续另行定义**（留空，登记 roadmap）。
- 可见性：被 import 的 module 编译完成后，其 `publics` 登记表（§4）构成引用方可访问的名字集合。

### 6.2 macro-import

- 当出现 `macro-import` 语句时：**首先引用这个 module**（同 import 的编译依赖语义），之后使用**当前的编译上下文**调用该 module 的 **macro 入口**，实现 macro 的注入。
- **macro 入口符号**：`biu_module$macro$<name>`（`name` = 完整 module 名点号转下划线；[runtime/layout.md](runtime/layout.md) §6.2 宏入口契约——`args` 为一个 `biu_tuple`，内含一个 `biu_native` 指向**编译器上下文**，宏入口运行期经此访问编译器上下文；与本节的「使用当前编译上下文调用」直接对应；builtin 模块的宏入口 `biu_module$macro$builtin` 当前为无操作，见 [builtin.md](builtin.md) §5）。
- **macro 入口的 AST 承载节点**：`parseTopLevel()`（§2）返回的 `builtin/moduleRoot` 节点的**子1** 为增补的空 `commonBlock` 节点——该节点用于承载本 module 的 macro 入口 `biu_module$macro$<name>`（init 入口承载于子0 文件根 block，见 §7）。
- **macro 定义的新语法不会立即生效**：只有在其他 module 实际 `macro-import` 时，才会在**对应的编译上下文**中生效（注入该上下文的语法解释环境 ② 与 transform 规则表 ③）。
- `macro-import` 并不会产生除了修改编译上下文之外的功能，即**它不会产生实际的 `$IR` 规则集的 AST**（对运行期无副作用）。
- `macro-import` 语句格式**已定义**：`macro import <qualified_name>`（文法见 [grammar/macro.md](grammar/macro.md) §2.8，规则键 `builtin/macro_import`）。`biu build` 在语义检查阶段（§5）仅校验 macro 语句位于文件根 block 下（不再登记任何内容；包名段合法性由解析层覆盖，见 §5）；**实际加载**（引用目标 module、经其 macro 入口 `biu_module$macro$<name>` 注入语法 / transform 规则）未实现（登记 roadmap，见 §10）。

### 6.3 编译期 JIT 执行

- 为了在编译过程中执行刚编译好的另一个 module，编译器应支持通过 **JIT 方式执行 MLIR 代码**（MLIR `ExecutionEngine` / `mlir-runner` 路径）。
- 应用场景：macro-import 的 module 以编译产物形式经 JIT 执行其 macro 入口，向当前编译上下文注入语法 / transform 规则。
- 当前未实现（登记 roadmap，见 §10）。

---

## 7. 可执行文件入口点构造

当目标是构造一个可执行文件时，需要讨论函数的入口。入口应包含如下功能：

1. **初始化一个不包含编译环境的 runtime**——显然，macro 不会在编译之外被调用，所以不影响执行（runtime 启动例程见 [runtime/runtime.md](runtime/runtime.md) §3；macro 入口只在编译期经 §6.2 机制调用）。
2. **调用被指定为入口点 module 的 init 入口函数**，以启动用户编写的实际程序——入口符号 `biu_module$init$<name>`（[runtime/layout.md](runtime/layout.md) §6.2 init 入口契约：callee 传入不完全 module 对象、返回构造好的对象；builtin 的 init 入口 `biu_module$init$builtin` 已实现并填充全部内容对象，见 [builtin.md](builtin.md) §5）。
3. **init 入口的 AST 承载节点**：`parseTopLevel()`（§2）返回的 `builtin/moduleRoot` 节点的**子0 文件根 block** 默认用于承载本 module 的 init 入口 `biu_module$init$<name>`（macro 入口承载于子1 增补的 commonBlock，见 §6.2）。

当前未实现（登记 [roadmap.md](roadmap.md) §7 既有行「程序入口与启动初始化」，此处为编译侧规格）。

---

## 8. CLI 接口

CLI 接口已定义（程序 `biu`，子命令 `pkg init` / `build`，见 [cli.md](cli.md)）：`biu build <module> [-o <file>]` 当前**解析入口 module**（文件 `.biu` / 带实现的目录 module，`CompileContext` + `parseTopLevel` + `runTransforms`（transform 管线，语义检查见 §5））并报告错误；**可执行文件生成未实现**（`-o` 接收并预留，登记 roadmap §1「build 产物生成」，见 §10）。

---

## 9. 实现状态与参考索引

| 概念 | 实现 / 文档 | 状态 |
|---|---|---|
| 词法层 | `tokenizer.hpp`、[grammar/tokenizer.md](grammar/tokenizer.md) | 已实现 |
| 语法框架（AST / 组合子 / 块 / 语句 / 表达式） | `parser.hpp` / `parser.cpp`、[grammar/parser.md](grammar/parser.md) | 已实现 |
| 内置宏文法 | `macro.hpp`、[grammar/macro.md](grammar/macro.md) | 已实现 |
| 编译上下文骨架（三组件 + 关键字 + 公开内容登记 + 顶层语法） | `compile.hpp`、§2 | **骨架（当前实现）** |
| RuleKey（规则集 + 语法条目） | `parser.hpp`、§3 | 已实现（`builtin` / `$IR` 常量见 `transform.hpp`） |
| 公开内容判定与登记条目 | `compile.hpp`（`isPublicName` / `PublicEntry`）、§4 | 骨架 |
| transform 管线（五阶段） | `compile.hpp`（`TransformStage` / `TransformRule` / `runTransforms`）、§5 | **骨架**（阶段定义已定；语义检查阶段已实现：四条内置 macro 规则注册于 `transforms` 表，`runTransforms` 驱动（节点驱动四阶段 + SyntaxConvert 按注册逆序逐条规则整树后序递归转换——token 保留、按 rule 匹配才回调、根须恰 1 节点）；其余阶段行为留空） |
| macro 语句语义检查注册 | `transform.hpp` / `macro.hpp`（`initMacrosStmt` 注册）、§5 | 已实现（四条 macro 规则注册于 `transforms` 表，`runTransforms` 驱动：linkParents + 语义检查回调仅校验 macro 语句位于文件根 block 下（祖父 rule 须为 `builtin/moduleRoot`，见 §5）；宏注册运行期经模块 macro 入口进行，见 §6.2） |
| AST→MLIR 降级（纯 `$IR` AST → MLIR） | §1 流程⑤ | 未实现 |
| import 语句格式 | §6.1 | 未定义 |
| macro-import 语句格式 | §6.2 | 已定义（文法 [grammar/macro.md](grammar/macro.md) §2.8；语义检查（文件根 block 归属校验，见 §5）已实现，实际加载未实现） |
| 多 module 编译序列与并行（任务队列 / 入口点指定 / 禁循环引用） | §6.1 | 未实现 |
| 编译期 JIT 执行（MLIR ExecutionEngine） | §6.3 | 未实现 |
| 可执行文件入口点构造 | §7 | 未实现 |
| CLI 接口 | [cli.md](cli.md) | 已实现（`pkg init` / `build`；build 产物生成未实现） |
| 编译目标配置（MLIR → 二进制） | §1 流程⑥ | 未实现 |

**MLIR 冒烟测试**：`test/mlir_smoke_test.cpp`（独立 ctest 用例 `mlir_smoke_test`）验证 `mlir-c/IR.h` 可用、`libMLIR.so` 可链接可加载；构建接线见 `CMakeLists.txt`（`MLIR_ROOT` 直接定位，原因见 §1）。

**参考索引**：词法 [grammar/tokenizer.md](grammar/tokenizer.md)；解析 [grammar/parser.md](grammar/parser.md)；宏 [grammar/macro.md](grammar/macro.md)；module/package 解析 [module.md](module.md)；CLI 接口 [cli.md](cli.md)；运行时总览 [runtime/runtime.md](runtime/runtime.md)；模块入口符号与 module 对象布局 [runtime/layout.md](runtime/layout.md) §6；调用协议 [runtime/call.md](runtime/call.md)；类型系统 [type_sys.md](type_sys.md)；builtin 内置模块 [builtin.md](builtin.md)；留空总表 [roadmap.md](roadmap.md)；项目总览 [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md)。

---

## 10. 留空清单

> 按 [roadmap.md](roadmap.md) §8 维护约定：留空事项先在规格文档标注，再在 roadmap 登记。

| 事项 | 本文件位置 | roadmap 登记 |
|---|---|---|
| transform 各阶段行为（五阶段规则内容；语义检查阶段的内置 macro 注册已实现并注册于 transforms 表，见 §5） | §5 | roadmap §1「transform 管线（五阶段）」 |
| AST→MLIR 降级（纯 `$IR` AST → MLIR） | §1 / §9 | roadmap §1「AST→MLIR 降级」 |
| import 语句格式 | §6.1 | roadmap §1「import 语句格式」 |
| macro-import 实际加载（引用 module + macro 入口注入；语句格式已实现，见 §2.8/§5） | §6.2 | roadmap §1「macro-import 语句格式」 |
| 多 module 编译序列与并行（任务队列 / 入口点指定） | §6.1 | roadmap §1「多 module 编译序列与并行（任务队列）」 |
| 编译期 JIT 执行（MLIR ExecutionEngine） | §6.3 | roadmap §1「编译期 JIT 执行（MLIR ExecutionEngine）」 |
| 可执行文件入口点构造 | §7 | roadmap §7「程序入口与启动初始化」（既有行，编译侧补充） |
| 可执行文件生成（build 产物，默认输出名规则） | §8（[cli.md](cli.md) §3） | roadmap §1「build 产物生成（可执行文件、默认输出名）」 |
| 编译目标配置（MLIR → 二进制） | §1 流程⑥ | roadmap §1（与「LLVM/MLIR 集成」行关联） |
