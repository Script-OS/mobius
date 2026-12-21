# Mobius 编译管线（compile）参考

> 状态：反映当前设计（Mobius v0.1.0，`biuc`）。**本文件为编译管线规格：单 module 编译流程、编译上下文、RuleKey、公开内容、transform 五阶段、多 module 编译、可执行文件入口点**。
> 实现位置：`src/biuc/compile.hpp`（编译上下文与 transform 规则表骨架）；词法 / 语法 / 宏 / 一般表达式部分见 [grammar/tokenizer.md](grammar/tokenizer.md)、[grammar/parser.md](grammar/parser.md)、[grammar/macro.md](grammar/macro.md)、[grammar/exp.md](grammar/exp.md)。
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
5. 最基本的语法层 RuleKey 的规则集叫 **`$IR`**（`transform.hpp` 常量 `IR_RULE_SET`）。将完全由 `$IR` 构成的 AST 树转换为实际的 **MLIR 代码**（AST→MLIR 降级：`generateIR`，三个 header 分工——`src/biuc/mlir_gen.hpp`（语句规则表 + 分派 + `generateIR`）、`mlir_util.hpp`（与规则无关的生成辅助 + `IrGenState`）、`mlir_exp.hpp`（`commonExp` 栈式求值 lowering，[grammar/exp.md](grammar/exp.md) §9）；**MLIR C++ API**：输入 `mlir::MLIRContext&`、返回 `mlir::OwningOpRef<mlir::ModuleOp>`；已接入 `compile()`，见 §3/§9/§10）。
6. 根据**具体编译目标**（当前为当前目录可执行文件）将 MLIR 编译为原生对象并链接（原生后端，见 §7；已实现）。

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
   ⑤ 纯 $IR AST → MLIR 代码（AST→MLIR 降级：generateIR 已实现并接入 compile()，见 §9）
   │
   ⑥ 按编译目标将 MLIR 编译为原生对象并链接（当前：host 可执行文件，见 §7）
```

多 module 的关联（`import` / `macro-import` / 任务队列 / JIT）见 §6；可执行文件的入口点构造见 §7（已实现）；CLI 接口已定义（程序 `biu`，子命令 `pkg init` / `build` / `run` / `fmt`，见 §8 与 [cli.md](cli.md)）。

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
- **顶层语法**（`commonBlock`）：当前唯一的顶层块规则。`parseTopLevel(bool preserveComments = false)`（`compile.hpp`）先以 `commonBlock->parse(lexer, 0)`（多行模式，跳过 EOL、逆序匹配子规则、EOF 结束）解析出**文件根 block**，再将其包装进 `builtin/moduleRoot` 节点返回——`parseTopLevel` 返回的最终树根即 `moduleRoot`：**子0 = 文件根 block**（承载 `biu_module$init` 入口，见 §7），**子1 = 增补的空 `commonBlock` 节点**（承载 `biu_module$macro` 入口，见 §6.2）。
- **编译器注释解析**（`parseCompilerComments(current, resolver)`，`compile.hpp`）：文件开头的编译器注释段（见 §6.4）由编译流程在 `parseTopLevel()` **之前**调用本方法消费（§6.2）；每条 `#biu:macro` 指令的模块名就地经 `resolver.resolveModule` 解析（支持首段 `ROOT`/`LIBS` 头，见 §6.4），返回**目标 ModulePath 列表**（解析失败静默跳过）；解析完成后**将 tokenizer 重置到文件开始**（`lexer.reset(0)`，由解析函数完成），随后 `parseTopLevel()` 从头解析全部源码——`commonBlock->parse` 多行模式跳过 EOL，故注释行在正常解析中天然被忽略。原始解析可通过 `parseTopLevel(true)` 可选保留全部注释到原始 AST 根节点（[grammar/parser.md](grammar/parser.md) §3.3）；默认关闭，不影响编译路径。

`CompileContext` 构造时装配**内置环境**，装配逻辑即本构造函数所执行（`test/grammar_test_util.hpp` 的 `makeStandardBlock` 为其复刻，[grammar/parser.md](grammar/parser.md) §8、[grammar/macro.md](grammar/macro.md) §3.3）：

1. `initStandardTokenStream(lexer, keywords)` 注册标识符 / 关键字两个 Word 子类型；
2. 建 `expression-stmt` 规则（`commonExp`，规则键 `{builtin, expression-stmt}`）、`commonBlock`（规则键 `{builtin, commonBlock}`）；
3. 调 `initCommonExp(commonExp, keywords)`（`src/biuc/exp.hpp`）装配**一般表达式文法** `commonExp`：优先级 0–13 共 14 层——层 0 VarLike（`SubExp` `(...)` / `FuncType` `{... -> ...}`）、层 1 后缀（`Member` / `FuncCall` / `Index` / `TypeSpec`）、层 2 前缀（`Neg` / `LogicNot` / `BitNot`）、层 3–11 与层 13 二元、层 12 `Await` 前缀——加变量 / 整数 / 字符串操作数原子与关键字原子 `Self`（表示当前类型的无名 `TypeVar`，按词形精确登记）与 `self`（读取当前函数对象接收者槽，按词形精确登记），并把 commonExp 保留字 `not` / `is` / `and` / `xor` / `or` / `await` 与 `Self` / `self` 注册进关键字词表（规格与实现见 [grammar/exp.md](grammar/exp.md)；装配基准与 `test/grammar_test_util.hpp` `makeStandardBlock` 同步）；
4. 插入关键字 `pass` 并注册 `pass` 语句规则（`{builtin, pass}`）；
5. 在 `initMacrosStmt` **之前**向 `transforms` 表注册两条 SyntaxConvert 转换规则：**先注册 `builtin/moduleRoot`**（最先注册 → SyntaxConvert 应用逆序**最后**执行，仅把根 rule 改为 `$IR/module`，见 §3/§5），再注册 `builtin/commonBlock`（把 moduleRoot 子0/子1 两个顶层 commonBlock 按在 `parent.subNodes` 中的下标包装为两个 `$IR/func`；非顶层 commonBlock 原样返回，见 §3/§5）；随后注册 `builtin/pass` 转换规则（→ `$IR/pass`，使函数体可整体降级）；`initMacrosStmt(commonBlock, keywords, transforms)` 注册内置宏文法（`macro block` / `macro block A + B` / `macro stmt` 与宏表达式 `macro_exp`；并把 `macro` / `block` / `import` 注册为关键字），并在 `transforms` 表注册三条内置 macro 语句的 transform 规则——为 `builtin/macro_block`、`builtin/macro_block_add`、`builtin/macro_stmt` 各注册一条 `TransformRule`（语义检查阶段回调仅校验 macro 语句位于文件根 block 下——直接 parent 为文件根 block 且祖父 rule 为 `builtin/moduleRoot`，见 §5；SyntaxConvert 阶段回调把语句转换为对应 `$IR/macro_*` 节点追加到 moduleRoot 子1（macro 入口 block）并返回空数组，见 §3/§6.2；其余阶段未设置）；随后 `initVarsStmt(commonBlock, commonExp, keywords, transforms)`（`src/biuc/var.hpp`）注册**变量定义语句**（见 [grammar/var.md](grammar/var.md)）：两条语句规则 `builtin/letStmt` / `builtin/constStmt`（macro stmt 形式：`Keyword("let")` / `Keyword("const")` + `Identifier()` + `(Symbol(":") + commonExp)(0, 1)` + `(Symbol("=") + commonExp)(0, 1)`/`(1, 1)`，两个 Repeat 组使两条规则 AST 形状一致，见 [grammar/var.md](grammar/var.md) §1），并注册三条阶段回调（语义检查 / 当前控制流级词法作用域查重 + 模块根 scope 查重 / SyntaxConvert → `$IR/var_def`），关键字 `let` / `const`；接着 `initAssignStmt(commonBlock, commonExp, keywords, transforms)`（`src/biuc/assign.hpp`）注册**赋值语句**（见 [grammar/assign.md](grammar/assign.md)）：一条语句规则 `builtin/assignStmt`（macro stmt 形式：`commonExp + Symbol("=") + commonExp`，见 [grammar/assign.md](grammar/assign.md) §1）与两条阶段回调（语义检查 + SyntaxConvert → `$IR/assign`，**不设**变量名注册——赋值不引入新名字），不新增关键字；注册位置在 `initVarsStmt` **之后**、`initImportsStmt` **之前**，故逆序匹配时它在 `expression-stmt` 之前被尝试（`a = 1` 必须先试赋值，而 `a == b` 会被 `commonExp` 整体吃掉、赋值规则自然回退）；最后 `initImportsStmt(commonBlock, keywords, transforms)`（`src/biuc/import.hpp`）注册 **import 语句**（见 §6.1 与 [grammar/import.md](grammar/import.md)）：四条语句规则 `builtin/importMod` / `importModAlias` / `importVar` / `importVarAlias`，并把 `import` / `from` / `as` 注册为关键字；四条规则各注册一条 `TransformRule`（语义检查 → 模块名解析 + 依赖登记；变量名注册 → 根 scope 绑定名；SyntaxConvert → `$IR/import`）——**最后注册 → SyntaxConvert 最先应用**；
6. `blocks.push_back(commonBlock)`、`expressions.push_back(commonExp)` 登记语法解释环境。

> **关键字词表（当前共 35 词）**：`initCommonExp` 注册 `not` / `is` / `and` / `xor` / `or` / `await` / `Self` / `self`，`CompileContext` 注册 `pass`，`initMacrosStmt` 注册 `macro` / `block` / `import`，`initVarsStmt` 注册 `let` / `const`，`initControlStmt` 注册 `if` / `elif` / `else`，`initLoopStmt` 注册 `while` / `for` / `in` / `block` / `break` / `continue`，`initDefStmt` 注册 `def`，`initReturnStmt` 注册 `return`，`initExceptionStmt` 注册 `raise` / `try` / `except` / `finally` / `as`，`initEnumStmt` 注册 `enum`，`initInterfaceStmt` 注册 `interface`，`initClassStmt` 注册 `class` / `mixin`，`makeRefExp` 注册 `ref`，`initImportsStmt` 注册 `import` / `from` / `as`。完整集合以 [grammar/tokenizer.md](grammar/tokenizer.md) §3 与 [语言参考](../language-reference/src/appendix/keywords-and-operators.md) 为准。

**独立原则**：编译上下文按 module 独立构造，**module 之间不共享任何组件**（词法读取器、语法解释环境、transform 规则表各自独立）。这与 module/package 解析侧现状一致——`resolveModule` 每次重新读 `package.yaml` 与目录、无解析缓存（[module.md](module.md) §6）。

---

## 3. RuleKey：规则集与语法条目

**`RuleKey` = （规则集，语法条目）二元组**（`std::tuple<u8string, u8string>`，`src/biuc/parser.hpp`），如 `builtin/pass`、`builtin/macro_stmt`。AST 节点的 `rule` 字段标识该节点对应的具体语法规则（[grammar/parser.md](grammar/parser.md) §3）。

- **内置规则集 `builtin`**（`transform.hpp` 常量 `BUILTIN_RULE_SET`）：C++ 硬编码注册的语法条目归属该规则集（tokenizer 子类型、`commonBlock` / `expression-stmt` / `pass`、宏文法系列）。
- **最底层语法层规则集 `$IR`**（`transform.hpp` 常量 `IR_RULE_SET`）：transform 的目标语法层；**完全由 `$IR` 构成的 AST 树可直接转换为 MLIR**（§1 流程⑤，`generateIR` 见 §9）。`$IR` 规则集当前定义如下（各规则的来源 / 转换去向见 §5 SyntaxConvert 挂载、§6.2 与 [grammar/macro.md](grammar/macro.md) §3.3）：

| `$IR` 规则 | 来源 / 语义 | AST 结构 |
|---|---|---|
| `$IR.module` | 由 `builtin/moduleRoot` 经 `SyntaxConvert` 转换得到——`builtin/commonBlock` 转换规则把子0/子1 两个顶层 commonBlock 包装为两个 `$IR/func`，`builtin/moduleRoot` 转换规则（最先注册、应用逆序最后执行）把根 rule 改为 `$IR/module`；对应 MLIR 基本编译单元 `ModuleOp`（`generateIR` 创建 module op，子节点经**表驱动** `irGenTable`/`irDispatch` 分派，生成的 MLIR 节点全部追加进 module body） | subNodes = 恰 2 个 `$IR/func`（subId 0/1） |
| `$IR.func` | 由 `builtin/commonBlock` 转换规则按在 moduleRoot 子节点中的下标包装得到；创建一个实际函数，签名符合 `BIU_FN` 要求（`biu_ptr(runtime_ctx*, biu_ptr, biu_ptr)`，[runtime/runtime.h](runtime/runtime.h)）——function_type = `(ptr, ptr, ptr) -> ptr`；subId 0 = `biu_module$init$<名>` 入口、subId 1 = `biu_module$macro$<名>` 入口（[runtime/layout.md](runtime/layout.md) §6.2，名 = 模块名逐段 mangle：ASCII 段原样（段间 '.' 保留）、非 ASCII 段整体 base64（b64$ 前缀）） | subNodes[0] = 承载 block（原 commonBlock AST，rule 保留 `{builtin,commonBlock}`） |
| `$IR.macro_block` | 运行期向编译器上下文注册新的 block 规则（经模块 macro 入口 `args` 的 `biu_native` 访问编译器上下文，见 §6.2）；本轮仅承载数据 | subNodes 保留原 macro 语句的 token 树 |
| `$IR.macro_block_add` | 运行期向指定 block 规则添加指定 stmt 规则 | 同上 |
| `$IR.macro_stmt` | 运行期向编译器上下文注册新的 stmt 规则 | 同上 |
| `$IR.var_def` | 由 `builtin/letStmt` / `builtin/constStmt` 经 `SyntaxConvert` 就地替换得到（[grammar/var.md](grammar/var.md) §5）：变量定义与初始化。生成时按 `$IR/func` 的 subId 二分落地：模块作用域（subId 0）→ `biu_scope_var_def` 写模块 closure、不占帧槽；嵌套 block → `biu_var_def` 写栈帧（var.md §2/§5.1） | subNodes = `$IR/var_name` + `$IR/var_type` + `$IR/var_init`?；subId 0 = let / 1 = const（自包含，无 side table）。`$IR/var_type` 恒在（源码侧类型约束必写）；仅宿主手写 `$IR` 时可缺，此时生成器兜底填 `builtin.Any` |
| `$IR.assign` | 赋值语句（[grammar/assign.md](grammar/assign.md) §2）：`subNodes = [目标表达式, 值表达式]`（两个表达式子节点直接挂载，不加载荷包装）。三条赋值通路在**代码生成**阶段按目标形态分派（`Var` / `Member` / 其它），见 [grammar/assign.md](grammar/assign.md) §3 | `subNodes` 恰 2 个 `builtin/expression-stmt` 子树 |
| `$IR.return` | 返回语句（[grammar/return.md](grammar/return.md) §2）：`subNodes` 为 **0 或 1** 个取值表达式（**裸 `return` 不伪造空节点**）。语句规则 `category = 0` → 不参与分组，`$IR/return` 是承载块的直接子节点。代码生成=**就地** `biu_frame_leave` + `llvm.return`（不引入出口块）；返回值约束校验在调用协议（[runtime/call.md](runtime/call.md) §4.2.1） | `subNodes` 至多 1 个表达式子树 |
| `$IR.enum` / `$IR.enum_name` / `$IR.enum_item` | enum 定义（[grammar/enum.md](grammar/enum.md) §2）：`$IR/enum` 的名字载荷 `$IR/enum_name{名}` 恒有，其后按**源码顺序**是 N 个 `$IR/enum_item{项名}`（N ≥ 1；载荷都是裸 token）。`enumStmt` 的 `attr = {1,true,true,true,true}` → 与 `defStmt` 同组号但 `tail = true` 各自收尾，故 `$IR/enum` 由**分组 block**（`builtin/commonBlock`，`subId = 1`，与 `def` 共用该出口、按**唯一子节点的规则**分派）经 SyntaxConvert 展平（`irMakeEnumFromGroup`）；后两者是载荷（`irGenTable` 里为 no-op，由 `irGenerateEnum` 直接读取）。生成：`biu_enum_new` + `const` 变量绑定 | `$IR/enum` 恰 1 个 `enum_name`，N 个 `enum_item`（N ≥ 1） |
| `$IR.interface` / `$IR.interface_name` / `$IR.interface_member` / `$IR.interface_member_name` / `$IR.interface_member_tag` / `$IR.interface_member_type` / `$IR.interface_member_ret` | interface 定义（[grammar/interface.md](grammar/interface.md) §2）：`$IR/interface` 的名字载荷 `$IR/interface_name{名}` 恒有，其后按**源码顺序**是 N 个 `$IR/interface_member`（N ≥ 1；`subId` 0 = 属性 `iVar` / 1 = 方法 `iFunc`）。`iVar` 成员载荷 = `interface_member_name` + `interface_member_tag`（`subId` 0 = `let` / 1 = `const`）+ `interface_member_type`；`iFunc` 成员载荷 = `interface_member_name` + 若干 **`$IR/def_param`**（`subId` 恒 **1** = 值参数；iFunc **没有类型特化参数**，不产生 `subId` 0；与 `$IR/def` 的载荷**完全同形**，见 [grammar/def.md](grammar/def.md) §2）+ 恰好 1 个 `interface_member_ret`。`interfaceStmt` 的 `attr = {1,true,true,true,true}` → 与 `defStmt` / `enumStmt` 同组号但 `tail = true` 各自收尾，故 `$IR/interface` 由**分组 block**（`builtin/commonBlock`，`subId = 1`，与 `def` / `enum` 共用该出口、按**唯一子节点的规则**分派）经 SyntaxConvert 展平（`irMakeInterfaceFromGroup`）；其余六个是载荷（`irGenTable` 里为 no-op，由 `irGenerateInterface` 直接读取）。生成：`biu_interface_new` + `const` 变量绑定 | `$IR/interface` 恰 1 个 `interface_name`，N 个 `interface_member`（N ≥ 1）；`iFunc` 的 `interface_member_ret` 恰 1 个 |
| `$IR.decorated` / `$IR.decorator` | 装饰器链（[grammar/decorator.md](grammar/decorator.md) §2）：`$IR/decorated` 承载源码顺序的 N 个 `$IR/decorator` + **恰 1 个**被装饰的定义（`$IR/def` / `$IR/enum` / `$IR/interface`）；`$IR/decorator` 的载荷是 1 个表达式（该装饰器的 `commonExp`，`irGenTable` 里为 no-op，由 `irGenerateDecorated` 求值）。`decoratorStmt` 的 `attr = {1,true,true,false,false}`（`tailable = false` → 装饰器后必须有定义）→ 与定义同组，故 `$IR/decorated` 由**分组 block**（`builtin/commonBlock`，`subId = 1`）经 SyntaxConvert 组装（`irMakeDecoratedFromGroup`）；**不含装饰器时行为不变**（仍展平成三个定义节点）。生成：装饰器值存帧临时槽 → 定义对象走 `DeferredBind`（只产出不写值）→ 自下而上 `biu_invoke` → 以定义名写 **const** | `$IR/decorated` 至少 1 个 `$IR/decorator` + 恰 1 个定义；`$IR/decorator` 恰 1 个表达式子节点 |
| `$IR.if` / `$IR.if_branch` / `$IR.if_cond` / `$IR.if_body` | 条件控制（[grammar/if.md](grammar/if.md) §2）：`$IR/if` 承载源码顺序的 `$IR/if_branch`，每支 `{ $IR/if_cond{条件}, $IR/if_body{语句…} }`，`else` 支只有 `$IR/if_body`。`$IR/if` 由**分组 block**（`builtin/commonBlock`，`subId = 2`）经 SyntaxConvert 组装（`irMakeIfFromGroup`）；后三者是载荷（`irGenTable` 里为 no-op，由 `irGenerateIf` 直接读取） | `$IR/if` 至少 1 个分支；`else` 支只能是最后一个 |
| `$IR.loop` / `$IR.loop_label` / `$IR.loop_cond` / `$IR.loop_var` / `$IR.loop_iterable` / `$IR.loop_body` | 循环 / 块区域（[grammar/loop.md](grammar/loop.md) §2）：`$IR/loop` 的 `subId` 是区域种类（1 = while / 2 = for / 3 = block），载荷子节点依次为 `$IR/loop_label{名}`（可选）、`$IR/loop_cond{条件}`（while）、`$IR/loop_var{名}` + `$IR/loop_iterable{表达式}`（for）、`$IR/loop_body{语句…}`（恒有）。由**分组 block**（`builtin/commonBlock`，`subId = 3`）经 SyntaxConvert 组装（`irMakeLoopFromGroup`，把 `[label?, loop]` 展平）；其余五个是载荷（`irGenTable` 里为 no-op，由 `irGenerateLoop` 直接读取） | `$IR/loop` 的 subId ∈ {1,2,3}；`$IR/loop_body` 恒有 |
| `$IR.break` / `$IR.continue` | 跳出 / 下一轮循环（[grammar/loop.md](grammar/loop.md) §5）：唯一子节点是可选的名字 token（空 = 无名，指向最内层区域） | 目标解析在**代码生成**阶段（每函数独立的循环栈） |
| `$IR.var_name` / `$IR/var_type` / `$IR.var_init` | `$IR/var_def` 的载荷子节点（同 `$IR/import_*` 风格）：名字 token / 类型约束表达式 / 初始化表达式（初始化槽 = `refExp / commonExp`，故可能是 `Ref` 组件节点，见 [grammar/ref.md](grammar/ref.md) §7）。省略的部分**不伪造空节点** | `irGenTable` 里为 no-op，仅由 `irGenerateVarDef` 直接读取 |
| `$IR.import` | 由 `builtin/import*` 四条 import 语句规则经 `SyntaxConvert` 就地替换得到（[grammar/import.md](grammar/import.md) §5）：**package 段 + 逐段** `biu_import` 链 + 一次 `biu_scope_define` 把绑定写进当前模块 scope | subNodes = `$IR/import_pkg`? + `$IR/import_seg` × N + `$IR/import_bind`…（自包含，无 side table） |
| `$IR.import_pkg` | `$IR.import` 的 package 段（链根）：token = package 名；`subId` = 首段模块在链中的下标（0 = 首段即 package 段本身 / 1 = 包内第一段）；`builtin` 目标不生成该节点 | subNodes[0] = package 名 token |
| `$IR.import_seg` | `$IR.import` 的一段**规范模块名**（不含 package 段）；`subId 1` = 该段有源文件（生成 `llvm.mlir.addressof @biu_module$init$<段路径>`）/ `0` = 目录型（传 NULL） | subNodes[0] = 段名 token |
| `$IR.import_bind` | 一条绑定：`subId 0` 绑根模块（第 0 段）/ `1` 绑末段模块 / `2` 取末段模块成员变量 | subNodes = 绑定名 token（`subId 2` 为「变量名、绑定名」两个 token） |
| `$IR.pass` | 无操作语句（`builtin/pass` 的转换结果），不生成任何 MLIR 指令；使 `$IR/func` 的函数体可整体降级 | 无 |
| `$IR.exp` | 表达式语句（`builtin/expression-stmt` 经 `SyntaxConvert` 就地替换；仅**语句层**，表达式内部节点不转）：**栈式求值**——中间结果 push 进本帧临时槽、消费后 pop，语句值末尾丢弃（[grammar/exp.md](grammar/exp.md) §9）。算子入口 = `biu_call_op_at`（14 个可重载运算符，**按编译期常量索引 `biu_op_index`**）/ `biu_compare`（六比较符，符号经 `biu_op_symbol_at(ctx, biu_op_pos)` 按位置直取）；两套编号由零依赖头 `src/biu_rt/op_enum.h` 定义，前端与运行时共用（`biuc_core` 的 include 目录含 `${src}`）；`and` / `or` 生成显式 CFG 短路分支（`cf.cond_br` / `cf.br`）；超出 i64 的字面量走 `biu_int_from_decimal`；**调用与类型构造**经 `biu_invoke`（class → `biu_new`，其余 → `biu_call`）/ `biu_type_spec`（类型特化）/ `biu_func_type_new`（`FuncType`）/ `biu_self_type_var`（`Self`）；**实参元组**用 `biu_tuple_new` + `biu_tuple_set` 在帧槽里装配（元组创建后立即入帧）；`is` / `and` / `xor` / `or` 经 `biu_bool_is_type` / `biu_bool_and` / `biu_bool_or` / `biu_bool_xor` 产出 `builtin.Bool` 符号量（`ops.h` §9）。帧容量由承载 block 的槽位峰值在 `$IR/func` 入口一次规划（`biu_frame_enter`） | subNodes[0] = 表达式根（`builtin/expression-stmt`，`subId` = `CommonExpId`（共 36 项，含组件节点 `Ref`）；文法层 VarLike 节点在转换时被规整为 `SubExp` / `FuncType`，`refExp` 组件节点被规整为 `Ref`） |
- **语句级控制流 = CFG**（[grammar/loop.md](grammar/loop.md) §4）：`$IR/if` / `$IR/loop` /
  `$IR/break` / `$IR/continue` 生成显式 MLIR 块 + `cf.br` / `cf.cond_br`（`scf.if` /
  `scf.while` 的 region 是单块的，`break` / `continue` 无法从内部跳出；表达式级
  `and` / `or` 短路和异常检查也使用显式 CFG 分支）。`generateIR` 因此
  额外 `getOrLoadDialect` **`cf`**；直筒函数体在没有表达式检查或控制流时仍为单块，
  出现 guard / 短路 / 控制流时按需追加块。生成器在函数收尾处**剪掉不可达块**
  （`convert-to-llvm` 的 CFG 转换跳过无前驱块，残留的 `cf.br` 会让 JIT 翻译失败）并对
  剩余块补 `llvm.unreachable`。
- **macro 定义的新语法条目**归属其声明时所在的规则集（由 `macro stmt` / `macro block` 声明指定）；新语法条目仅在别的 module 实际 `macro-import` 时才会被注入对应编译上下文（见 §6.2），未注入前不参与该上下文的解析与 transform。

---

## 4. 公开内容

**所有非下划线开头的名称，都视为可以在其他 module 中访问的信息**（函数内的局部变量不在讨论范围内）。判定函数 `isPublicName(name)`（`compile.hpp`）：

- 非空，且首字符不是 `_`（如 `main` / `init_entry` → 公开；`_internal` / `_` → 非公开；空名 → 非公开）。

**登记时机**：transform 的**变量名注册**阶段（§5）将模块级声明与 import 绑定登记进模块根 scope；该阶段结束后 `runTransforms` 从 root scope 收集所有非下划线名字到 `publics`（`vector<PublicEntry>`）。`PublicEntry`：

| 字段 | 含义 |
|---|---|
| `name` | 公开名称（非下划线开头） |
| `rule` | 声明该名称的语法条目（`RuleKey`） |

**来源与 import 的关系**：被 import 的 module 编译完成后，其 `publics` 登记表构成该 module 对外暴露的名字集合；引用方 `from <模块> import v` 的变量存在性检查即以此为据（[grammar/import.md](grammar/import.md) §2.2/§3.2，`CompileResult::publics` 随编译结果返回）。`publics` 来自模块根 scope 中**所有非下划线开头的模块级名字**：包括 `let` / `const` / `def` / `class` / `enum` / `interface` 声明与 `import` 绑定（`runTransforms` 在 VarRegister 后收集，保留来源规则键）。BlockCategory 会把部分声明包进 category=1 分组 block，模块根判定同时识别文件根的直接子节点与这种单条分组子节点。包根 module 有 `<package name>.biu` 实现时，其实现作为普通 module 参与编译并提供公开名；没有实现文件的包根与目录 module 公开名集合为空表。有实现文件的目标若在导入解析阶段缺少已编译结果，则报编译错误而不是跳过校验。

**与代码生成侧作用域表的关系**：`publics` 是**跨 module** 的可见名（import 校验用），代码生成侧的 `LexicalScope`（[grammar/exp.md](grammar/exp.md) §9.8）是**本 module 内**的名字 → 运行期位置映射。两者都由模块根 scope 中登记的模块级声明与 import 绑定驱动，但是两个不同层面的表：前者决定「能不能 import 这个名字」，后者决定「这个名字在第几个槽」。

---

## 5. transform 过程（五阶段）

一个恰当的 transform 包含如下阶段（**允许一个 macro 条目同时为下述阶段指定不同的编译行为**）：

| 阶段 | `TransformStage` | 职责（示例） |
|---|---|---|
| 语义检查 | `SemanticCheck` | 语法条目级别的语义约束，如检查 `await` 是否在 async 上下文中 |
| block/category 转换 | `BlockCategory` | 将连续的语法打包成子语法块，方便后续处理，如 `if`-`elif`-`else` 打包（**`commonBlock` 的内建实现见 §5.3**：按语句的分组属性 `category` / `head` / `next` / `tail` 打包并校验） |
| 变量名注册 | `VarRegister` | 将变量 / 类型的名字汇总，便于统计、引用、分配索引 |
| 变量分析 | `VarAnalysis` | 检查变量是否在定义前使用、变量是否需要添加到闭包中等等 |
| 语法转换 | `SyntaxConvert` | 将当前规则集的 AST 转换为其他规则集的 AST（最终降至 `$IR`） |

**规则表**（`TransformRule`，`transform.hpp`）：按 `RuleKey` 索引的一条规则 = 语法条目 + 五个阶段各一个可选回调——语义检查 / block-category / 变量名注册 / 变量分析为 `std::optional<std::function<void(CompileContext&, AST&)>>`，语法转换（`syntaxConvert`）为 `std::optional<std::function<std::vector<AST>(CompileContext&, AST&)>>`（回调返回**替换节点向量**）；未设置的回调跳过该阶段。规则逻辑可以是**内置实现**（C++ 注册）或 **macro 定义**（注入规则表）。

**语法转换顺序**：`SyntaxConvert` 阶段按照规则**添加的数据逆序**进行。受限于 module 不允许循环引用（§6.1），**先注册的语法不会使用后注册的语法规则**，因此可以在一遍遍历后转换到最底层规则集 `$IR`（论证：依赖图按注册序有向无环，逆序应用各条 `SyntaxConvert` 规则时，被引用规则集必已先完成降级，无需回溯或重遍历）。每条规则对整棵树做**后序递归转换**（`convertNode`，`compile.hpp`）：AST 子节点先转换、结果 **splice 进父节点**（可替换 / 增殖）、**非 AST 子节点（token）原样保留**；**仅对规则匹配的节点（`ast.rule == transformer.rule`）调用 `syntaxConvert` 回调**，不匹配节点直接恒等返回；根转换结果必须恰为 1 个节点，否则抛 `wrong rule.`。

当前实现状态：五阶段定义与 `TransformRule` 结构已落地（`transform.hpp`）；**语义检查阶段已实现并注册进 transform 规则表**——`macro.hpp` 的 `initMacrosStmt` 为三条内置 macro 语句规则（`builtin/macro_block`、`builtin/macro_block_add`、`builtin/macro_stmt`）各注册一条 `TransformRule`，语义检查阶段回调仅执行**文件根 block 归属检查**：macro 语句的直接 parent 必须是文件根 block（`commonBlock`），且其祖父节点的 rule 必须为 `builtin/moduleRoot`（即 macro 语句位于 `parseTopLevel` 包装出的文件根 block 之下），否则抛「macro 语句必须在文件根 block 下」。**语义检查不做任何 macro 注册操作**——macro 注册操作编译进模块的 macro 入口函数（`biu_module$macro$*`，见 §6.2），运行期经宏入口 `args` 的 `biu_native`（指向编译器上下文）访问（§6.2）。macro-import 的模块名合法性**由编译器注释解析器覆盖**（`#biu:macro` 的 qualified_name 每段须全段匹配 `IdentifierRE`——关键字不构成限制，否则抛「编译器注释格式错误」，见 §6.4 与 [grammar/macro.md](grammar/macro.md) §2.8）。**语义检查阶段自 `runTransforms` 拆分为独立方法 `CompileContext::semanticCheck(AST&)`**（`compile.hpp`）：`linkParents(root)`（幂等，见下）→ 节点驱动执行语义检查阶段 → 返回**本 module 的 import 目标列表**（`std::vector<package::ModulePath>`——import 规则回调签名 `void(CompileContext&, AST&)` 无法直接返回值，故目标登记进 `CompileContext::imports` 成员，语义检查结束后整体返回；当前无 import 语句规则注册，列表恒为空，但机制本身已实现可测，见 §6.1）。`biu build` 在 `parseTopLevel` 成功后**先调用 `semanticCheck`**（其返回的 import 列表由 CompileManager 对每个目标执行环检测 + emit + 挂起等待，见 §6.1），再调用管线入口 `CompileContext::runTransforms(AST&)`：先对返回的最终树（根为 `builtin/moduleRoot` 节点，见 §2）`linkParents(root)` 建立 parent 链（幂等——独立调用 runTransforms 时仍安全；[grammar/parser.md](grammar/parser.md) §3.1），再**先遍历 transform 阶段、按阶段要求选遍历策略**——block-category / 变量名注册 / 变量分析为**节点驱动**（按源码顺序先序遍历 AST，逐节点按 `RuleKey` 分发到 `transforms` 表注册的该阶段回调）；语法转换（`SyntaxConvert`）为**规则驱动**（按注册逆序逐条规则、对整棵树后序递归转换——`convertNode`：AST 子节点先转换、结果 splice 进父节点、非 AST 子节点（token）原样保留，仅对规则匹配的节点调用 `syntaxConvert` 回调、不匹配节点恒等返回，根转换结果须恰为 1 个节点否则抛 `wrong rule.`，见上文「语法转换顺序」）。其余阶段中 **block-category 已内建 `commonBlock` 实现**（§5.3）；变量名注册 / 变量分析仍有部分留空（各语句按需注册，见 [roadmap.md](roadmap.md) §1 与 §10）。**SyntaxConvert 阶段已挂载五条路径**：`CompileContext` 构造时先注册 `builtin/moduleRoot` 转换规则（**最先注册** → 应用逆序最后执行，仅把根 rule 改为 `$IR/module`），再注册 `builtin/commonBlock` 转换规则（把 moduleRoot 子0/子1 两个顶层 commonBlock 按在 `parent.subNodes` 中的下标包装为两个 `$IR/func`；非顶层 commonBlock 原样返回），随后 `builtin/pass` → `$IR/pass` 与 `builtin/expression-stmt` → `$IR/exp`（`initExpStmtTransforms`，仅**语句层**——直接挂在 commonBlock 下者；表达式内部同规则节点恒等返回，并顺带规整 VarLike 节点，见 [grammar/exp.md](grammar/exp.md) §9）；`initMacrosStmt` 再为三条内置 macro 语句规则各挂载 syntaxConvert 回调（→ 对应 `$IR/macro_*` 节点追加到 moduleRoot 子1 并返回空数组，见 §3/§6.2）；`initControlStmt`（最后注册 → **最先**应用）为 `ifStmt` / `elifStmt` / `elseStmt` 挂载 `→ $IR/if_branch` 的转换（[grammar/if.md](grammar/if.md) §2.3），因此 `builtin/commonBlock` 应用时看到的分组 block 子节点已是 `$IR/if_branch`，可直接组装成 `$IR/if`。**SyntaxConvert 每轮规则应用前对当前树重链 parent**（`linkParents`，幂等）——`result` 为调用方树的拷贝（parent 指针原指向调用方原树），且 `convertNode` 的后序递归会 move 各节点（结果 splice 进父节点）使上一轮建立的 parent 链失效；SyntaxConvert 回调（如内置 macro 规则经 `node.parent->parent` 追加）依赖有效的 parent 链（见 §2、[parser.md](grammar/parser.md) §3）。

### 5.3 block-category 转换（`commonBlock`）

`commonBlock` 的 `BlockCategory` 阶段把**连续的、同一分组编号**的语句打包成一个子 block，
并把组内顺序约束在这一阶段就检查掉。实现：`src/biuc/block_category.hpp`
（`stmtAttrOf` / `applyBlockCategory` / `validateGroupBlock` / `makeBlockCategoryCallback`）。

#### 5.3.1 语句的五个分组属性

注册在 `commonBlock` 里的每条 `StmtRule` 带一个 `StmtAttr`（[grammar/parser.md](grammar/parser.md) §5）：

| 字段 | 含义 | 默认值 |
|---|---|---|
| `category` | 分组编号；`0` = 默认分组（不参与分组，原样留在父 block 的列表里） | `0` |
| `head` | 允许作为分组的第一条语句 | `true` |
| `next` | 允许作为分组内的接续语句（非第一条） | `true` |
| `tail` | 必须作为分组的结尾语句：命中它的分组不再接受后续同组语句 | `false` |
| `tailable` | 允许作为 **sub-block（= 分组 block）的最后一条语句**；`false` 表示「后面必须还有别的语句」（循环标签即如此） | `true` |

**block 节点**（分组产物自身）同样视为 `head = true` / `next = true` / `tail = false` ——
即 `StmtAttr` 的默认值，由「查表未命中即返回默认属性」表达。

#### 5.3.2 转换算法

对每个 `builtin/commonBlock` 节点（顶层两个与将来嵌套的子块一视同仁）：

1. 分配一个新列表 `out`；
2. 按源码顺序遍历子节点：
   - **默认分组**（`category == 0`）→ 原样追加进 `out`；
   - **非 0 分组** → 先试**合并**，判据三条同时成立：① `out` 的最后一项是同一分组编号的分组
     block；② 该 block 的**最后一条**语句 `tail != true`；③ **本语句自己的 `next == true`**
     （「允许作接续语句」）。合并成立就把本语句直接追加进那个 block；否则新建一个分组 block
     节点（规则与 `commonBlock` 相同、`subId` = 分组编号、文件名 / 位置继承首条语句）承载
     本语句，再把该 block 追加进 `out`；
3. 遍历 `out` 里**本趟新建**的分组 block，逐条校验（§5.3.3）；
4. `out` 成为该 block 处理后的子节点列表。

**判读说明**：规格原文把「新建 block」列在「并入已有 block」之前；照字面顺序执行会让同一
语句被插入两次（刚建好的 block 恰好满足合并条件）。因此实现按语义取**合并优先**。

**三旗标的角色**（判据③的由来，见 [grammar/if.md](grammar/if.md) §2.1）：

| 旗标 | 作用 |
|---|---|
| `head` | 分组**第一条**必须为 `true`（`elif` / `else` 为 `false` → 「无处可依」报错） |
| `next` | **能否并入**已有分组（`ifStmt` 为 `false` → 每个 `if` 自带新分组） |
| `tail` | 分组**最后一条**必须为 `false`；命中 `tail = true` 的分组封口 |

若没有判据③，`ifStmt`（`tail = false`、`next = false`）后面紧跟的第二个 `if` 会被并进同一
分组，再被 §5.3.3 的「非第一条必须 `next = true`」判成编译错误 —— 与「连续两段 if 是正常
写法」矛盾。加上判据③后，§5.3.3 的 `next` 检查退化为**不变量**（由算法保证），保留作防御
检查并可直接单测。

**幂等**：分组 block 以 `subId = 分组编号`（非 0）标记，回调对 `subId != 0` 的 block 直接
返回，因此重复驱动同一阶段不会把分组 block 再包一层。**恒等**：没有任何非 0 分组语句时
直接返回，既不改写子节点也不动 parent 链。

**parent 链**：改写子节点后立即 `linkParentsRec(block)` 重链本子树（`linkParents` 会把根
的 parent 置空，这里要保留 block 自己的 parent）。紧随其后的 `VarRegister` 因此拿到有效的
父子关系。`runNodeDriven` 在回调返回**之后**才按 `block.subNodes` 压栈，故回调内 `swap`
整个子节点列表不会造成悬垂指针。

#### 5.3.3 组内约束与错误

对每个新建分组 block（至少一条语句）：

| 位置 | 约束 | 违反时的错误（位置取该语句） |
|---|---|---|
| 第 1 条 | `head == true` | `分组 block（category = N）的第一条语句不允许作为开头（head = false）：<规则名>` |
| 第 2 条起 | `next == true` | `分组 block（category = N）的第 K 条语句不允许作为接续语句（next = false）：<规则名>` |
| 非最后一条 | `tail == false` | `分组 block（category = N）的第 K 条语句必须作为结尾语句（tail = true）：<规则名>` |
| 最后一条 | `tailable == true` | `分组 block（category = N）的第 K 条语句不允许作为结尾出现（tailable = false）：<规则名>` |

`<规则名>` 形如 `builtin/pass`。第三条在正常分组下**由算法保证**（`tail` 决定是否继续合并，
非末条语句恒为 `tail = false`），保留为不变量检查，可经 `validateGroupBlock` 直接单测。

#### 5.3.4 两个约束

1. **一个 `RuleKey` 一条 `TransformRule`**：`runNodeDriven` 按 `RuleKey` 找第一条匹配即
   `break`，同键的第二条规则在节点驱动阶段**永不触发**。因此 `BlockCategory` 不是新表项，
   而是补在既有 `builtin/commonBlock` 规则的 `blockCategory` 位上（该规则同时承载
   `SyntaxConvert`）。`transforms` 条数因此不变。
2. **分组产物的降级出口**：分组 block 的 `rule` 仍是 `builtin/commonBlock`，因此它的降级挂在
   **同一条规则**的 `syntaxConvert` 上，按 `subId`（= 分组编号）分派：`2 → irMakeIfFromGroup`
   （`$IR/if`，[grammar/if.md](grammar/if.md) §2.3）、`3 → irMakeLoopFromGroup`（`$IR/loop`，
   [grammar/loop.md](grammar/loop.md) §2.3）、其它非 0 编号 → 报「未知的分组编号」；`subId == 0`
   仍是「顶层包 `$IR/func` / 嵌套恒等」的既有行为。

   **消费方现状**（首个非 0 分组语句落地后已核对）：
   - `var.hpp` 的 `varRegister` 判定「祖父为 `moduleRoot` 才落模块 closure」——分支体里的
     `let` 的祖父是 `ifStmt`，因此**自动落本函数栈帧**，与代码生成侧 `moduleScope = false`
     一致（[grammar/var.md](grammar/var.md) §2）；
   - `irBindModuleScope` 仍只扫 `$IR/func` 承载 block 的**直接**语句 → 分支体变量不进模块
     closure；`irFrameVarCountOfBlock` / `irExpPeakOfBlock` 改为**递归**统计分支体，帧容量
     因此覆盖体内变量（[grammar/if.md](grammar/if.md) §4.1）；
   - `macro.hpp` 的语义检查（macro 语句须直接位于文件根 block 下）与 `import` 的放置检查
     保持原样：在分支体内写 macro 语句 / `import` 仍是编译错误；
   - `irDispatch` 已认识 `$IR/if` / `$IR/loop` / `$IR/break` / `$IR/continue` 与 `$IR/def` 家族（表 35 项）。

   测试 `[BlockCategory]`（分组算法）与 `[control]` / `[ExpLowering][if]`（控制流落地）双向覆盖。

---

## 6. 多 module 编译

### 6.1 import

- 当出现 `import` 语句时：若被引用的 module **尚未被编译**，**暂停**当前 module 编译，将目标 module 加入编译序列（任务队列），**等待**目标 module 编译完后继续当前 module 编译。
- 多个 module 之间的编译**可以并行进行**：通过一个**任务队列**管理需要编译的 module；需要指定一个 module 作为**入口点**（首个被编译的 module）。
- **module 不允许循环引用**（依赖图必须无环；循环引用属定义错误）。
- `import` 语句的具体格式见 §6.1（**已定义并实现**：四种形式、名字约束、阶段职责、`$IR` 与 MLIR 生成序列见 [grammar/import.md](grammar/import.md)）。
- 可见性：被 import 的 module 编译完成后，其 `publics` 登记表（§4）构成引用方可访问的名字集合。

**机制实现状态（CompileManager）**：任务队列 + 单编译 worker、结果缓存、`emit` 返回**可等待完成的对象**（协程内 `co_await`、同步调用 `.wait()`）、协程挂起等待目标编译完成、**环检测**（`records_[M].dependents` 为被依赖项**传递闭包**：边 M→T 时若 `T == M` 或 `T ∈ records_[M].dependents` 则报「import 循环依赖：<M> -> <T>」，否则 `records_[T].dependents ∪= {M} ∪ records_[M].dependents`——逐边归纳保证精确，无假阳性；详见 §9）均已由 `CompileManager`（`src/biuc/compile_manager.hpp/.cpp`）提供。**触发形式**有两种：编译器注释 `#biu:macro`（§6.4）与 **`import` 语句**（§6.1 / [grammar/import.md](grammar/import.md)）。**import 语句已落地**：`compile` 协程在 `parseTopLevel` 成功后调用 `CompileContext::semanticCheck(AST&)`（§5），import 规则的语义检查回调把目标登记进 `CompileContext::imports`；`compile()` 对返回列表**逐条执行环检测 + 登记 + emit + `co_await` 挂起等待**（与 macro-import 目标共用同一 `enqueueTarget` 路径，§6.2），随后用各目标的 `publics` 调 `resolveImportBindings` 校验 `from … import v` 的变量存在性（无实现文件的包根/目录型目标使用空公开名表，不跳过校验；有源目标缺少编译结果则抛出编译错误），再继续 transform 与 MLIR 生成。有实现文件的包根（`<package name>.biu`）也作为普通依赖目标编译，并进入 import 链根的初始化。

**import 语句语义补充**（细节见 [grammar/import.md](grammar/import.md)）：`builtin` 是 runtime 内置模块，不经 resolver、不产生编译依赖；有源文件的各前缀层都会成为依赖目标（目录型 module 不编译），包根有可选实现文件时也会登记；`import` 绑定一律 const（运行期 var_desc 的值槽带 `FIELD_TAG_CONST`）；从无实现文件的包根或目录 module 做 `from … import` 会在编译期按空公开名表报错，不产生可执行产物。

### 6.2 macro-import（编译器注释触发）

- 当出现 `#biu:macro <qualified_name>` 编译器注释（§6.4）时：**首先引用这个 module**（同 import 的编译依赖语义），之后使用**当前的编译上下文**调用该 module 的 **macro 入口**，实现 macro 的注入。
- **macro 入口符号**：`biu_module$macro$<name>`（`name` = 模块名逐段 mangle：ASCII 段原样、非 ASCII 段整体 base64（b64$ 前缀）、段间 '.' 保留，见 [runtime/layout.md](runtime/layout.md) §6.2；宏入口契约——`args` 为一个 `biu_tuple`，内含一个 `biu_native` 指向**编译器上下文**，宏入口运行期经此访问编译器上下文；与本节的「使用当前编译上下文调用」直接对应；builtin 模块的宏入口 `biu_module$macro$builtin` 当前为无操作，见 [builtin.md](builtin.md) §5）。
- **macro 入口的 AST 承载节点**：`parseTopLevel()`（§2）返回的 `builtin/moduleRoot` 节点的**子1** 为增补的空 `commonBlock` 节点——该节点用于承载本 module 的 macro 入口 `biu_module$macro$<name>`（init 入口承载于子0 文件根 block，见 §7）。
- **SyntaxConvert 阶段的转换去向**：三条内置 macro 语句（`builtin/macro_block`、`builtin/macro_block_add`、`builtin/macro_stmt`）在 `SyntaxConvert` 阶段各转换为对应 `$IR/macro_*` 节点（保留原语句的 token 树）**追加到 moduleRoot 子1（macro 入口 block）**，并返回**空数组**（stmt 从 init 入口 block 移除 = init 阶段无需要完成的操作）；随后 `builtin/commonBlock` 转换规则把子0/子1 两个顶层 commonBlock 包装为两个 `$IR/func`（subId 0 = `biu_module$init$`、subId 1 = `biu_module$macro$` 入口），`builtin/moduleRoot` 转换规则（最先注册于 `initMacrosStmt` 之前，应用逆序最后执行）把根 rule 改为 `$IR/module`（见 §3/§5）。
- **macro 定义的新语法不会立即生效**：只有在其他 module 实际 macro-import 时，才会在**对应的编译上下文**中生效（注入该上下文的语法解释环境 ② 与 transform 规则表 ③）。
- macro-import 并不会产生除了修改编译上下文之外的功能，即**它不会产生实际的 `$IR` 规则集的 AST**（对运行期无副作用）。
- **触发格式**：文件开头编译器注释 `#biu:macro <qualified_name>`（指令解析见 §6.4；不再存在 `macro import` 语句语法；`import` 关键字现由 §6.1 的 import 语句使用）。**依赖编译流程已实现**（CompileManager，§6.1 机制复用）：`compile` 协程在编译器注释解析后（`CompileContext::parseCompilerComments(current, resolver)`，§6.4）、parse 之前，先**将所有 macro-import 目标全部 emit**（模块名解析**内聚在 parseCompilerComments 内**——就地经 `ModuleResolver::resolveModule` 解析、支持首段 `ROOT`/`LIBS` 头、解析失败静默跳过，返回**目标 ModulePath 列表**；环检测与 dependents 传播在持锁下完成），再**逐个 `co_await` 等待完成**（挂起释放 worker 线程，多目标可并发编译；目标编译失败向导入方传播原错误文本），随后**依次执行各目标 module 的 macro 入口函数**修改当前编译上下文。**宏入口注入未实现**：运行期执行目标 module 的 macro 入口 `biu_module$macro$<name>`（经 §6.3 的 JIT 路径）修改当前编译上下文——当前为无操作 stub（登记 roadmap，见 §10）。

### 6.3 编译期 JIT 执行

- 为了在编译过程中执行刚编译好的另一个 module，编译器应支持通过 **JIT 方式执行 MLIR 代码**（MLIR `ExecutionEngine` / `mlir-runner` 路径）。
- 应用场景：macro-import 的 module 以编译产物形式经 JIT 执行其 macro 入口，向当前编译上下文注入语法 / transform 规则。
- 当前未实现（登记 roadmap，见 §10）。`biu run` 是**运行期**执行入口 module 的 JIT 路径（§7.2），不实现本节的编译期 macro JIT。

### 6.4 编译器注释

**构成**：文件开头由「空行 / `#!` 行 / `#biu:` 行」构成的部分；出现其它不符合规则的行后认为编译器注释结束。段结束后的剩余内容与正常源码一同按常规解析——tokenizer 将 `#` 注释行整行作为一个 `EOL` token（[grammar/tokenizer.md](grammar/tokenizer.md) §6），`commonBlock->parse` 多行模式跳过 EOL，故注释行在正常解析中天然被忽略。

- **空行**：被 tokenizer 跳过（不产生 token），不中断注释段。
- **`#!` 行**：兼容性内容，被忽略（目前无实际语义），不中断注释段。
- **`#biu:` 行**：编译器指令行。当前唯一指令为 **`#biu:macro <qualified_name>`**——声明 macro-import（§6.2）：`qualified_name` 为一个**有效模块名**（`identifier ( "." identifier )*`；每段须全段匹配 `IdentifierRE`——**关键字不构成限制**，`macro`/`pass`/`import` 等与普通标识符同样可作为模块名段），**可带 `ROOT`/`LIBS` 头**：首段恰为 `ROOT` → `Prefix::ROOT`（裸 `ROOT` = 当前 package 根 module）、首段恰为 `LIBS` → `Prefix::LIBS`（裸 `LIBS` = 空 parts，解析必失败）；否则 `Prefix::UNKNOWN`（ROOT 先、LIBS 后，见 [module.md](module.md) §1/§5）——非首段的 `ROOT`/`LIBS` 为普通标识符。指令格式错误（未知指令、缺少模块名、模块名段不是有效标识符、模块名以 `.` 结尾、模块名后存在多余内容）抛「编译器注释格式错误：…」编译错误（`file:row:col: ...`，与解析错误同格式）。
- **其它 `#` 注释行**：不符合段规则（仅 空行/`#!`/`#biu:` 属于段）→ 编译器注释段结束。

**解析流程**（`CompileContext::parseCompilerComments(current, resolver)`，`compile.hpp`；插入到正常编译流程的方式；`current` = 当前 module 的 ModulePath，`resolver` = 编译目标使用的 `ModuleResolver`）：

1. 构造 tokenizer（`CompileContext` 构造时已就绪）；
2. 使用该 tokenizer 调用编译器注释解析器（逐 token 消费注释段；`#biu:` 行的 EOL token `data` 即注释原文）；每条 `#biu:macro` 指令：段校验（仅 `IdentifierRE` 全匹配）→ 判定 `ROOT`/`LIBS` 头（见上）→ 构造 query（`package` = current.package、`isDir=false`、sourceFile=nullopt）→ 就地调用 `resolver.resolveModule(current, prefix, query)`；
3. **解析器将 tokenizer 重置到文件开始**（`lexer.reset(0)`，由本解析函数完成）；
4. 继续后续编译流程（`parseTopLevel()` 等）。

解析返回值为各 `#biu:macro` 指令解析出的目标 module **ModulePath 列表**（`std::vector<package::ModulePath>`；`resolveModule` 返回 nullopt 的目标**静默跳过**，不进入列表），CompileManager 直接对列表逐条 emit 并处理依赖（§6.2）。

---

## 7. 可执行文件入口点构造

当目标是构造一个可执行文件时，入口应包含如下功能（**已实现**）：

1. **初始化一个不包含编译环境的 runtime**——macro 不会在编译之外被调用，所以不影响执行（运行时启动例程见 [runtime/runtime.md](runtime/runtime.md) §3；macro 入口只在编译期经 §6.2 机制调用）。启动器创建 GCState、底部栈帧、`runtime_ctx` 与 `builtin` module，并构造入口 module 的 module shell。
2. **调用被指定为入口点 module 的 init 入口函数**，以启动用户编写的实际程序——入口符号 `biu_module$init$<name>`（[runtime/layout.md](runtime/layout.md) §6.2 init 入口契约：callee 传入不完全 module 对象、返回构造好的对象；builtin 的 init 入口 `biu_module$init$builtin` 已实现并填充全部内容对象，见 [builtin.md](builtin.md) §5）。
3. **init 入口的 AST 承载节点**：`parseTopLevel()`（§2）返回的 `builtin/moduleRoot` 节点的**子0 文件根 block** 默认用于承载本 module 的 init 入口 `biu_module$init$<name>`（macro 入口承载于子1 增补的 commonBlock，见 §6.2）。

### 7.1 原生代码生成与链接

- `CompileManager::collectReachableModules(entry)` 从入口沿直接依赖做后序 DFS，收集全部可达 module（`import` 与 `#biu:macro` 目标）的 `CompileResult::mlir`，返回 `ReachableModuleSet{entryName, modules}`；`modules` 为**依赖优先**顺序且每 module 只出现一次。`CompileManager::link(entry, output)` 复用该快照并交给原生后端，JIT 运行同样使用它；MLIR 文本在释放 `mutex_` 前复制。
- 原生后端对每个 module 的 MLIR 文本执行 `SCF→CF`、`ControlFlow→LLVM`、`Func→LLVM`、`ConvertToLLVM` 降级并校验，经 `mlir::translateModuleToLLVMIR` 与 host `TargetMachine`（PIC）在 `.biu_cache/objects/` 生成 `.o`。`biu build -g` / `--debug-info` 时，`CompileManager` 保留源码 Location/DI 文本，原生后端在 `ConvertToLLVM` 后额外 materialize `llvm.func` 的 `DISubprogram`，使对象和最终 ELF 的 `.debug_line` 覆盖用户 `.biu` 源码；默认构建不运行该调试步骤（细节见 §11）。调试构建还聚合各可达 module 的调试检查 metadata，生成并链接 `debug_metadata.c`，在 ELF 中提供全局 `biu_debug_metadata` 字符串符号（§11.7）；默认构建不生成该符号。
- 生成器为入口 module 生成极小 C 启动文件：以 `asm` 标签声明 `biu_module$init$<mangle(entry)>`，其 `main` 调用运行期 API `biu_runtime_run_module(entry, entryFullName)`。启动文件编译为对象后，与全部 module 对象、`libbiu_rt.so` 一起由 `cc` 链接；链接参数包含运行时库目录的 `-L` 与 `-Wl,-rpath,<runtime-dir>`。
- 启动 API（`src/biu_rt/startup.c`）初始化 GC/runtime/builtin，构造入口 module shell，以 `entryDepth=1` 调用入口 init；返回后若仍有未捕获异常，置 `entryDepth=0` 走 `biu_exception_entry_boundary` 报告并返回 1，否则返回 0；最后释放 GCState。因此生成程序不依赖编译环境/JIT，异常退出码为非零。
- 生成程序不新增用户可见 `main` 语法；生成的 `main(int argc, char **argv)` 把 OS `argc/argv`（`argv[0]` 为调用时的可执行文件路径）原样交给运行期启动 API 写入 `runtime_ctx`；入口 init 仍是原 `.biu` 模块的初始化入口。

### 7.2 即时 JIT 运行（`biu run`）

- `biu run <module> [-- <other-args>]` 复用 §8 的入口解析与 `CompileManager` 的 `clean` / `emit` / `.wait()` 编译流程；编译完成后用 `collectReachableModules` 取得依赖优先的 module 快照，不调用 `link`、不生成 ELF/对象/启动文件。
- 生产 JIT 后端对每个 module 的 MLIR 执行与原生后端一致的降级（`SCF→CF`、`ControlFlow→LLVM`、`Func→LLVM`、`ConvertToLLVM`），逐个建立 MLIR `ExecutionEngine`；运行时 C 符号通过 `libbiu_rt.so` 解析，已解析的 `biu_module$init$*` 函数指针跨引擎注册。入口 init 用运行期启动 API 执行，所有引擎保持存活到入口与嵌套 import 返回。
- 运行期启动使用带参数的 `biu_runtime_run_module_with_args(entry, name, argc, argv)`：参数数组含程序名槽位，存入 `runtime_ctx.programArgc/programArgv`。build 产物传 OS `argc/argv`（`argv[0]` 为调用时的可执行文件路径）；`run` 传 `[<module>原文, -- 后参数]`；本次不提供 Mobius 语言级读取 API。
- `run` 使用系统临时目录作为编译管理 cacheDir 并在成功/失败路径清理；不写当前目录 `.biu_cache`。成功静默，编译/JIT/临时目录错误以 `biu: ...` 报出并退出 1；入口 init 未捕获异常沿用运行期入口边界。
- 编译期 macro-import 依赖解析仍按 §6.2/§6.4 执行；`run` 不实现编译期 macro 入口注入。

输出命名与 `-o` 规则见 [cli.md](cli.md) §3；`--lib` 动态库输出本次延期。

## 8. CLI 接口

CLI 接口已定义（程序 `biu`，子命令 `pkg init` / `build` / `run` / `ls` / `fmt`，见 [cli.md](cli.md)）：`biu build <module> [-o <file>]` 按 **CompileManager 流程**执行：

1. **入口解析**：`resolveBuildEntry` 将输入路径解析为入口实现文件（文件 `.biu` / 带实现的目录 module）；`resolveEntryModulePath` 从入口向上逐级寻找含 `package.yaml` 的最近目录作为**包路径**，据此构造目标 module 的 **ModulePath**（文件形态 parts = 去 `.biu` 后相对包根的分量；目录形态 parts = 相对包根的分量），经 `ModuleResolver::resolveModule`（`Prefix::ROOT`）校验（失败 → 「biu: 入口模块解析失败：<module>」）。
2. **输出路径**：未给 `-o` 时当前工作目录下入口 stem（`.biu` 去扩展名）；目录入口自身含 `package.yaml` 时取该 package 的合法 `name`，其他目录取目录名；`-o` 精确覆盖（相对当前工作目录）；父目录必须存在，不能是目录或入口源。package 名读取/校验失败则构建失败；该规则只影响默认输出命名，不改变本文件 §1 的 module/package 解析。输出先链接到临时文件，成功后原子替换。
3. **CompileManager**：缓存目录 = 当前工作目录下 `.biu_cache` 子目录；构造 `ModuleResolver(libraryPath = cwd)`（**单参**——无关键字列表，段校验仅 `IdentifierRE` 全匹配，见 [module.md](module.md) §6）与 `CompileManager(cacheDir, resolver)`；依次调用 `clean()`（清理缓存）、`emit(mp)`（启动编译，返回**可等待完成的对象**，随后 `.wait()` 同步等待编译完成，§6.1/§6.2 机制）、`link(mp, output)`（收集依赖、原生对象生成与可执行文件链接）。
4. **错误传播**：`emit` / `link` 抛出的 `runtime_error`（含「import 循环依赖：<M> -> <T>」、模块未编译、目标编译失败的原错误文本、MLIR/LLVM 降级错误、启动文件编译错误、`cc` 链接错误）以 `biu: <what>` 输出到 stderr、rc 1。
5. **成功**：stdout 输出 `已生成：<output>`，退出码 0。

`biu run <module> [-- <other-args>]` 复用第 1/3 步的入口解析与编译，之后调用 `collectReachableModules` 并进入 §7.2 的 JIT 后端；`--` 后参数只交给运行期启动上下文，不生成输出产物（不创建 `.biu_cache`），见 [cli.md](cli.md) §8。

`biu ls`（language server，见 [cli.md](cli.md) §9）复用同一入口解析辅助（`src/biuc/entry_resolution.*` 的 `resolveBuildEntry` / `resolveEntryModulePath`）和 `CompileManager`，但诊断编译通过 `CompileContext(filename, source_text)` 与 `CompileManager` 的可选内存源码覆盖快照读取未保存文本：覆盖表以规范化绝对路径为键，入口及 `import` / `#biu:macro` 依赖均可命中，未覆盖路径仍读磁盘。覆盖只替换源码输入流，不改变 parse、语义检查、transform 或 MLIR 生成语义；诊断编译不调用 link/JIT，每次使用独立临时目录，因此不产生工作区 `.biu_cache` 或构建产物。

**`--lib` / 动态库输出未实现**（不新增参数，登记 roadmap §1「build 产物生成（动态库 / --lib）」）。`.biu_cache` 写入原生对象与启动文件；编译结果增量复用仍未实现（[roadmap.md](roadmap.md) §1）。

## 9. 实现状态与参考索引

| 概念 | 实现 / 文档 | 状态 |
|---|---|---|
| 词法层 | `tokenizer.hpp`、[grammar/tokenizer.md](grammar/tokenizer.md) | 已实现 |
| 语法框架（AST / 组合子 / 块 / 语句 / 表达式） | `parser.hpp` / `parser.cpp`、[grammar/parser.md](grammar/parser.md) | 已实现 |
| 内置宏文法 | `macro.hpp`、[grammar/macro.md](grammar/macro.md) | 已实现 |
| 编译上下文骨架（三组件 + 关键字 + 公开内容登记 + 顶层语法） | `compile.hpp`、§2 | **骨架（当前实现）** |
| RuleKey（规则集 + 语法条目） | `parser.hpp`、§3 | 已实现（`builtin` / `$IR` 常量见 `transform.hpp`） |
| 公开内容判定与登记条目 | `compile.hpp`（`isPublicName` / `PublicEntry`）、§4 | 骨架 |
| transform 管线（五阶段） | `compile.hpp`（`TransformStage` / `TransformRule` / `semanticCheck` / `runTransforms`）、§5 | **骨架**（阶段定义已定；语义检查阶段已实现并**拆分为独立方法 `semanticCheck(AST&)`**——返回 import 目标列表（经 `ctx.imports` 收集；`builtin/import*` 四条规则登记目标），见 §5；`runTransforms` 不再含语义检查阶段，驱动节点驱动三阶段（block-category / 变量名注册 / 变量分析）+ SyntaxConvert 按注册逆序逐条规则整树后序递归转换——token 保留、按 rule 匹配才回调、根须恰 1 节点、每轮应用前重链 parent；已注册 SyntaxConvert 的规则：`builtin/moduleRoot` 转换规则（ctor，最先注册 → 应用逆序最后执行，把根 rule 改为 `$IR/module`）+ `builtin/commonBlock` 转换规则（ctor，把 moduleRoot 子0/子1 两个顶层 commonBlock 包装为 `$IR/func`）+ 三条内置 macro 规则（→ `$IR/macro_*` 追加到 moduleRoot 子1 并返回空数组，见 §3/§5/§6.2）；其余阶段行为留空） |
| macro 语句语义检查注册 | `transform.hpp` / `macro.hpp`（`initMacrosStmt` 注册）、§5 | 已实现（三条 macro 规则注册于 `transforms` 表：语义检查回调仅校验 macro 语句位于文件根 block 下（祖父 rule 须为 `builtin/moduleRoot`，`semanticCheck(AST&)` 驱动：linkParents + 节点驱动语义检查阶段）；SyntaxConvert 回调把语句转换为对应 `$IR/macro_*` 追加到 moduleRoot 子1 并返回空数组，见 §3/§6.2；宏注册运行期经模块 macro 入口进行，见 §6.2） |
| 原始 AST 可选注释保留 | §2、[grammar/parser.md](grammar/parser.md) §3.3 | **已实现**（`parseTopLevel(bool preserveComments=false)`；根节点 `CommentTrivia{text,position,trailing}`，token 缓存区间收集/回溯去重，文件头 `#biu:`/`#!` 包含；默认关闭不变） |
| AST→MLIR 降级（纯 `$IR` AST → MLIR） | §1 流程⑤、`mlir_gen.hpp` | **已实现并接入 compile()**（`$IR/import` / `$IR/var_def` / `$IR/exp` / `$IR/pass` / func body 降级（含帧生命周期）均已落地；`$IR/macro_*` 的运行期注册语义仍为 no-op）（`generateIR(mlir::MLIRContext&, const AST&, moduleName)` 已实现并**接入 compile()**——header-only，**MLIR C++ API**（`mlir::ModuleOp::create` / `mlir::func::FuncOp::create` / `mlir::LLVM::LLVMPointerType::get`，返回 `mlir::OwningOpRef<mlir::ModuleOp>`，实现位于 `libMLIR.so`）；**表驱动**：`$IR` 规则 → 生成回调表 `irGenTable`（`RuleKey` → `IrGenHandler`，当前 59 项：`$IR/func` / `$IR/import` / `$IR/import_pkg` / `$IR/import_seg` / `$IR/import_bind` / **`$IR/var_def`** / `$IR/var_name` / `$IR/var_type` / `$IR/var_init`（后三者仅作 `$IR/var_def` 的载荷，no-op）/ **`$IR/assign`**（赋值语句，三条通路见 [grammar/assign.md](grammar/assign.md) §3/§4）/ **`$IR/if`**（if-elif-else 链，[grammar/if.md](grammar/if.md) §4）/ `$IR/if_branch` / `$IR/if_cond` / `$IR/if_body`（后三者仅作载荷，no-op）/ **`$IR/loop`**（while / for / block，[grammar/loop.md](grammar/loop.md) §4）/ **`$IR/break`** / **`$IR/continue`** / `$IR/loop_label` / `$IR/loop_cond` / `$IR/loop_var` / `$IR/loop_iterable` / `$IR/loop_body`（后五者仅作载荷，no-op）/ **`$IR/exp`** / `$IR/pass` / 三条 `$IR/macro_*`（no-op）/ **`$IR/def`**（函数定义，[grammar/def.md](grammar/def.md) §4） / `$IR/def_name` / `$IR/def_spec` / `$IR/def_param` / `$IR/def_param_type` / `$IR/def_param_default` / `$IR/def_ret` / `$IR/def_body`（后七者仅作载荷，no-op）/ **`$IR/enum`**（enum 定义，[grammar/enum.md](grammar/enum.md) §4）+ `$IR/enum_name` / `$IR/enum_item`（后两者仅作载荷，no-op）/ **`$IR/interface`**（interface 定义，[grammar/interface.md](grammar/interface.md) §4）+ `$IR/interface_name` / `$IR/interface_member` / `$IR/interface_member_name` / `$IR/interface_member_tag` / `$IR/interface_member_type` / `$IR/interface_member_ret`（后六者仅作载荷，no-op）/ **`$IR/class`**（类定义，[grammar/class.md](grammar/class.md) §2/§5）+ `$IR/class_name` / `$IR/class_spec` / `$IR/class_mixin`（后三者仅作载荷，no-op）） + 通用分派 `irDispatch`（子节点按表查回调生成并追加到目标 block；未注册规则抛「未实现的 $IR 节点（set/name）」、非 AST 子节点抛「子节点必须为 AST 节点」）——新增规则只需表加一行 + 实现 handler，`generateIR`/`irDispatch` 不再改动；`$IR/module` 子节点生成的 MLIR 节点全部追加进 module body、`$IR/func` 生成 `func.func`（sym_name = `biu_module$init$`/`biu_module$macro$` + **规范模块全名**（含 package 首段）逐段 mangle（段内字符全属 `[A-Za-z0-9_$]` 原样保留点号、否则整段 base64（b64$ 前缀、'+'→'_'、'/'→'$'）、段间 '.' 保留）、function_type = `(ptr,ptr,ptr)->ptr`（BIU_FN）、body 含 3 个 `!llvm.ptr` 块参数 + 降级后的语句 + 末尾 `func.return %callee`；`$IR/import` 生成逐段 `biu_import` + `biu_scope_define`（见 [grammar/import.md](grammar/import.md) §5）；**`$IR/func` 的函数体带帧生命周期**——入口 `biu_frame_current` + `biu_frame_enter`（容量 = `BIU_FRAME_VAR_BASE` + 表达式槽位峰值 + 帧变量数，编译期规划）、出口 `biu_frame_leave` 断链并还原 `ctx->callerFrame`（[runtime/layout.md](runtime/layout.md) §2.5）；**`$IR/exp`** 生成栈式求值序列（push / read / pop + 按常量索引分派的 `biu_call_op_at` / 取符号量的 `biu_op_symbol_at` + `biu_compare` / `biu_invoke` / `biu_type_spec` / `biu_func_type_new` / `biu_self_type_var` / `biu_bool_*` / `biu_int_from_decimal`，`and`/`or` 另生成显式 CFG 短路分支，见 [grammar/exp.md](grammar/exp.md) §9）；语句 handler 的签名已状态化（`IrGenHandler(IrGenState&, const AST&)`；`generateIR` 追加尾随默认参数 `emitDebugInfo = true`，既有 3 参调用不变）；**每条指令带源码位置、每个函数挂 `!DISubprogram`**——MLIR 可翻译出带行号的 DWARF，见 §11） |
| import 语句格式与语义 | §6.1、[grammar/import.md](grammar/import.md) | **已实现**（四种语句形式 + 名字约束 + 语义检查 / 变量名注册 / SyntaxConvert 三阶段 + `$IR/import` + MLIR 生成 + JIT 执行验证；`publics` 收集模块根 scope 中所有非 `_` 开头的声明与 import 绑定） |
| macro-import 触发格式（编译器注释 `#biu:macro`） | §6.2/§6.4 | 已实现（注释段构成与指令解析：`CompileContext::parseCompilerComments(current, resolver)` 返回目标 `ModulePath` 列表——支持 `ROOT`/`LIBS` 头、段校验仅 `IdentifierRE` 全匹配（关键字不构成限制）、解析失败静默跳过、格式错误抛「编译器注释格式错误」；依赖编译流程已实现（§6.1 机制复用，见下），宏入口注入未实现） |
| CompileManager（结果缓存 / 编译队列 / 单 worker / `emit` 返回可等待对象 / 环检测） | §6.1、`compile_manager.hpp/.cpp` | **骨架已实现**（协程 `compile`：上下文 → 编译器注释解析（§6.4，返回 macro-import 目标 ModulePath 列表）→ 目标 emit（环检测「import 循环依赖」，dependents 传递闭包）→ `co_await` 等待完成（挂起释放 worker 线程）→ parse → `semanticCheck`（返回 import 目标列表）→ import 目标 emit + `co_await` → `resolveImportBindings`（目标 publics 校验）→ 完整 transform → `generateIR` 生成 MLIR 文本存入 `CompileResult::mlir` + `publics` 随结果返回；可达 module 快照 `collectReachableModules` 依赖优先、去重，供 link/JIT 共用） |
| 多 module 编译序列与并发（任务队列 / 入口点指定 / 禁循环引用） | §6.1 | **骨架已实现**（单 worker + 协程 `compile`：`co_await` 挂起释放 worker，多个依赖目标可交错编译；线程级并行接线未实现，见 §10） |
| 编译期 JIT 执行（MLIR ExecutionEngine） | §6.3 | 未实现 |
| 即时 JIT 运行（`biu run`） | §7.2、[cli.md](cli.md) §8 | **已实现**（依赖优先逐 module JIT、运行时库符号、跨 module init 注册、临时目录、argv 以 module 原文为 argv[0]；无语言级参数 API） |
| 可执行文件入口点构造 | §7 | **已实现**（原生后端 + 启动 API + `cc` 链接 + rpath；见 §7） |
| CLI 接口 | [cli.md](cli.md) | 已实现（`pkg init` / `build` / `run` / `fmt`；build 生成可执行文件，run 即时 JIT，fmt 格式化，`--lib` 延期） |
| 编译目标配置（MLIR → 二进制） | §1 流程⑥ | **已实现**（原生后端 MLIR→LLVM→对象，`cc` 链接，见 §7） |

**MLIR 冒烟测试**：`test/mlir_smoke_test.cpp`（独立 ctest 用例 `mlir_smoke_test`）验证 `mlir-c/IR.h` 可用、`libMLIR.so` 可链接可加载；构建接线见 `CMakeLists.txt`（`MLIR_ROOT` 直接定位，原因见 §1）。

**MLIR 生成测试**：`test/mlir_gen_test.cpp`（独立 ctest 用例 `mlir_gen_test`，非 Catch2，仿 `mlir_smoke_test`）手构 `$IR/module` AST 调 `generateIR`（**MLIR C++ API**：`DialectRegistry` 注册 func/llvm 方言 → `MLIRContext` → `getOrLoadDialect` 加载）：断言 module op 名 `builtin.module`、body 恰 2 个 `func.func`（`getOps<mlir::func::FuncOp>` 迭代）、sym_name = `biu_module$init$<名>` / `biu_module$macro$<名>`（`getSymName` 字符串相等；名 = 模块名逐段 mangle：ASCII 段原样——`test.mod` → `biu_module$init$test.mod`、非 ASCII 段整体 base64——`测试.模块` → `biu_module$init$b64$5rWL6K_V.b64$5qih5Z2X`）、function_type 为 FunctionType 且 3 入 1 出（`getFunctionType` + 全 `isa<LLVMPointerType>`）、函数体 3 个 `!llvm.ptr` 块参数 + 末尾 `func.return`；`$IR/import` 用例断言 `biu_import` / `biu_scope_define` / `biu_get` / `biu_bytes_new` 的调用数与 module 级全局字符串常量数，并通过 `ModuleOp::verify()`；并覆盖错误路径（根非 `$IR/module` 抛错、未知 `$IR` 子节点抛「未实现」、`$IR/module` 子节点非 AST（Token）抛「子节点必须为 AST 节点」、`$IR/func` subId 非法抛错）。链接 `libMLIR.so` + 系统 `libLLVM-20.so`（C++ API 实现全部位于 `libMLIR.so`），见 `CMakeLists.txt`。

**参考索引**：词法 [grammar/tokenizer.md](grammar/tokenizer.md)；解析 [grammar/parser.md](grammar/parser.md)；宏 [grammar/macro.md](grammar/macro.md)；module/package 解析 [module.md](module.md)；CLI 接口 [cli.md](cli.md)；运行时总览 [runtime/runtime.md](runtime/runtime.md)；模块入口符号与 module 对象布局 [runtime/layout.md](runtime/layout.md) §6；调用协议 [runtime/call.md](runtime/call.md)；类型系统 [type_sys.md](type_sys.md)；builtin 内置模块 [builtin.md](builtin.md)；留空总表 [roadmap.md](roadmap.md)；项目总览 [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md)。

---

## 10. 留空清单

> 按 [roadmap.md](roadmap.md) §8 维护约定：留空事项先在规格文档标注，再在 roadmap 登记。

| 事项 | 本文件位置 | roadmap 登记 |
|---|---|---|
| transform 各阶段行为（五阶段规则内容；语义检查阶段已实现——拆分独立方法 `semanticCheck(AST&)`、返回 import 目标列表，三条内置 macro 规则与四条 import 规则注册于 transforms 表，见 §5） | §5 | roadmap §1「transform 管线（五阶段）」 |
| AST→MLIR 降级（`$IR/macro_*` 运行期注册仍留空；`$IR/module`+`$IR/func`+`$IR/import`+`$IR/exp`+`$IR/pass` 的生成**已实现并接入 compile()**——`generateIR`（`mlir_gen.hpp` + `mlir_util.hpp` + `mlir_exp.hpp`），见 §9） | §1 / §9 | roadmap §1「AST→MLIR 降级」 |
| import 语句格式（**已实现**：四种形式、语义阶段、`$IR/import`、MLIR 生成与 JIT 验证，见 §6.1 与 [grammar/import.md](grammar/import.md)） | §6.1 | roadmap §1「import 语句格式」 |
| macro-import 宏入口注入（依赖编译流程已实现：引用 module + 全部 emit + 挂起等待 + 错误传播；触发格式（编译器注释 `#biu:macro`）已实现，见 §6.4） | §6.2/§6.4 | roadmap §1「macro-import 语句格式」 |
| 多 module 编译并发接线（单 worker + 协程挂起交错已实现，见 §9；入口点指定 / 线程级并行未接线） | §6.1 | roadmap §1「多 module 编译序列与并行（任务队列）」 |
| 编译期 JIT 执行（MLIR ExecutionEngine） | §6.3 | roadmap §1「编译期 JIT 执行（MLIR ExecutionEngine）」 |
| 调试信息的深入项（变量 DIE / `DILexicalBlock` 作用域树 / `DIEmissionKind::Full`）；`biu build -g` 的行级 `.debug_line` 已实现（见 §11） | §11 | roadmap §1「调试信息（源码位置 / DWARF 行表）」 |
| 变量定义 / 赋值语句（**已实现**——`src/biuc/scope.hpp` + `Var` 按槽号直取，见 [grammar/exp.md](grammar/exp.md) §9.8、[grammar/var.md](grammar/var.md)、[grammar/assign.md](grammar/assign.md)；嵌套 block 的控制流语句尚未落地，故帧局部变量与函数级 closure 变量当前恒为 0） | §5（变量名注册阶段）/ [grammar/exp.md](grammar/exp.md) §9.8.4 | roadmap §1「词法作用域与编译期变量位置分配」 |

---

## 11. 调试信息（源码位置与 DWARF）

代码生成的目标不只是「能跑」，还要「能在调试器里对应到源码行」。本仓库的做法是把**位置**作为一等产物：AST 节点带 1-based 的 `文件:行:列`，MLIR 的每条指令带 `FileLineColLoc`，每个函数带 `!DISubprogram`，于是 `translateModuleToLLVMIR` 产出的 LLVM IR 带 `!dbg` / `!DILocation`，LLVM 再据此输出 `.debug_line` 行表。

### 11.1 位置的来源

- `AST::filename`（`shared_ptr<std::string>`）+ `AST::position`（`Tokenizer::CodePosition{int row, int col}`，[grammar/parser.md](grammar/parser.md) §3）。
- 词法层读第一行时 `row += 1`、`col` 每行重置为 1 再按 rune 累加 → **row / col 均为 1-based**，与 `FileLineColLoc` / `DIFile` 的约定一致，不需要换算。
- 表达式节点的位置取自运算符 token，`$IR/exp` 继承 `expression-stmt` 的位置，`$IR/import` 由 `importMakeNode` 传入，`$IR/macro_*` 拷贝原语句节点。

### 11.2 缺失位置的补齐（三层）

转换阶段会**新建**节点（`$IR/module`、`$IR/func`、`$IR/exp` …），新建者未必带位置；缺位置等于丢调试信息。故按三层保证「最终 `$IR` 树里没有 `{0,0}`」：

| 层 | 位置 | 内容 |
|---|---|---|
| 1. 确定性初值 | `tokenizer.hpp` 的 `CodePosition` | `row = 0, col = 0` 默认成员初值——「未设置」恒为可判定值，手工构造 AST（公开 API `generateIR` 的调用方）不再读到不确定值 |
| 2. 解析出口 | `CompileContext::parseTopLevel` | `moduleRoot` 与增补的 macro-carrier `commonBlock` 继承文件根 block 的位置（首 token，通常 1:1）——`$IR/module` 与 `biu_module$macro` 入口不再带 line 0 |
| 3. 转换末尾 | `parser.hpp::fillMissingPositions` | `runTransforms` 在**全部 SyntaxConvert 之后**对最终 `$IR` 树后序补齐：位置缺失（`row`/`col` 非正）或 `filename` 缺失的节点继承父节点，根仍缺 → `{1,1}` |

第 3 层是兜底：未来任何 transform 忘记设位置的节点自动获得可用值。它只在转换**结束后**执行，因此不影响转换回调内部按位置做的比较（macro 语句按位置插入、import 别名按位置匹配）。

`generateIR` 侧仍保留一层防御：`irNodeLoc` 对 `row/col <= 0` 返回 `UnknownLoc`（不产生 `:0:0`），`DISubprogramAttr` 的 `line`/`scopeLine` 取 `max(row, 1)`（DWARF 里 line 0 表示「无行号」，是无效值）。

### 11.3 生成规则

- `IrGenState` 持两个字段：`loc`（「当前生成位置」，逐节点收窄）与 `debug`（每 module 一份 `IrDebugInfo`）。`irLowerExp` / `irLowerExpStatement` 在入口保存、设置、恢复 `state.loc`；所有语义调用经 `irCall(IrGenState&, …)` / `irCallTyped(IrGenState&, …)` / `irBytesLiteral(IrGenState&, …)` 自动取 `state.loc`。
- 保持 `UnknownLoc` 的：`llvm.mlir.constant`（`irI64` / `irBool` / `irNull`）、module 级全局字符串（`llvm.mlir.global` / `addressof`）、`irEnsureDecl` 的 `llvm.func` 声明——它们不是语言层指令，不进行表。
- 函数：`func.func` 的 Location = `FusedLoc([FileLineColLoc], DISubprogramAttr)`。`llvm.func` 在 MLIR 20 没有专门的调试属性槽，`FusedLoc` 的 metadata 是唯一通用通道；这也是 MLIR 自己 `ensure-debug-info-scope-on-llvm-func` pass 的做法。`DICompileUnitAttr` 每 module 一个（含 `DistinctAttr` id），`DISubroutineTypeAttr` 暂为空类型表（语言层还没有参数类型映射）。
- `and` / `or` 的短路分支块与所在表达式同位置。
- 开关：`generateIR(..., emitDebugInfo = false)` 时 `IrGenState::nodeLoc` 恒返回 `UnknownLoc`、不建 DI 元数据，等价于旧行为。

### 11.4 消费方管线要求

```text
$IR AST --generateIR--> MLIR(func/llvm/cf) --convert-to-llvm-->
        llvm.func 带 FusedLoc(DISubprogram) --translateModuleToLLVMIR--> LLVM IR(!dbg)
```

当前生成不产生 `scf`；消费方仍可保留 `convert-scf-to-cf` 兼容 pass（生产 JIT / 原生后端
目前仍运行它），但新生成的短路与异常 guard 分支直接使用 `cf`。

- 只有 `convert-to-llvm` **保留** `func.func` 的 Location（它整体转发 `getLoc()`），subprogram 才会到达 `DebugTranslation`。
- 行表的依据是「函数有 subprogram 属性」——MLIR 文档原文：「Having a debug info subprogram attribute on a function is required for emitting line tables from MLIR FileLocCol locations」。原生后端在调试构建的 `convert-to-llvm` 之后运行 `mlir::LLVM::createDIScopeForLLVMFuncOpPass()`（`llvm-legalize-for-export` 系列，`DIEmissionKind::LineTablesOnly` 为默认值）重新 materialize `llvm.func` 的调试作用域；默认构建不运行该 pass（该 pass 会为解析到的 MLIR 位置合成 `compiled.mlir` 行表，不能无条件启用）。
- 默认的 `OpPrintingFlags` **不打印** Location 与 DI 元数据；要看它们需 `OpPrintingFlags::enableDebugInfo()`，等价于 `mlir-opt -mlir-print-debuginfo`。`CompileResult::mlir` 默认仍以默认 flags 打印（结构为主）；`biu build -g` / `--debug-info` 会通过 `CompileManager` 的调试信息开关用 `enableDebugInfo()` 打印，使该文本自带 Location/DI 元数据并随 `NativeModule::mlir` 传给原生后端。调试信息在文本中渲染后，原生后端重新解析时不会丢失。

### 11.5 验证方式（已固化为测试）

`test/exp_lowering_test.cpp` 的 `[DebugInfo]` 组与 `test/mlir_gen_test.cpp` 的调试信息用例覆盖：位置补齐（`$IR` 树无 `{0,0}`）、逐指令 `FileLineColLoc` 的行列值、函数 `FusedLoc + DISubprogramAttr`（两个入口都有、line ≥ 1）、MLIR 文本里的 `loc(...)` 与 `llvm.di_*`、以及**LLVM IR 里的真实行号**；`CompileManager.DebugInfoOptIn`（`test/compile_manager_test.cpp`）验证调试开关开启时 `CompileResult::mlir` 含 `loc(...)`/DI 元数据、默认路径不含；`test/cli_test.cpp` 的 `Cli.BuildDebugInfo*` 用 `readelf --debug-dump=decodedline` 验证入口/依赖 `.biu` 源文件及行号，并确认默认构建不含 `.debug_line`：

```text
!llvm.dbg.cu = !{!1}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !2, ...)
!2 = !DIFile(filename: "test.biu", directory: "")
!3 = distinct !DISubprogram(name: "biu_module$init$test.dbg", ..., line: 1, ...)
!6 = !DILocation(line: 1, column: 1, scope: !3)
!8 = !DILocation(line: 3, column: 1, scope: !3)   ; 源码第 3 行的 `1 + 2`
```

### 11.6 限制（非目标）

- **无变量 DIE**：`DILocalVariableAttr` / `dbg.value` 不生成——帧槽没有可映射的语言层名字（模块级变量落 closure、帧变量只在嵌套 block 内出现且当前不可达），编造 `$slot0` 只会污染调试体验。阶段 2 的变量查看由**独立的调试检查 metadata + 运行时只读 ABI + LLDB Python 插件**实现（§11.7、[runtime/debug.md](runtime/debug.md)），不改变这里只发行表的 DWARF 路径。
- **无 `DILexicalBlock` 作用域树**：单块函数体，函数级 subprogram 足以表达行表。调试检查 metadata 另外记录源码作用域到帧槽位的映射，但那不是 DWARF DIE。
- **只用 `DIEmissionKind::LineTablesOnly`**：不产出类型 / 变量 DI。
- **只有调试构建落 `.debug_line`**：`biu build` 默认不要求、不生成行表；`-g` / `--debug-info` 时对象文件与最终 ELF 保留行表，入口及依赖用户 `.biu` module 的源文件/行号由 `readelf --debug-dump=decodedline` 验证。生成程序不需要调试器即可运行；构建产物中的调试信息不依赖 `libbiu_rt.so` 的调试信息。

### 11.7 调试检查 metadata 与 debug 槽（阶段 2）

调试构建除了行表，还携带一份**非 DWARF** 的调试检查 metadata，供 LLDB Python 插件把源码位置/作用域映射到运行期帧槽。实现分三段：

1. **编译期收集**：`src/biuc/debug_metadata.hpp` 的 `DebugMetadataCollector` 在代码生成期间收集带帧函数（module init / def / 默认值 thunk / class prefill 等）。每个函数记录 `symbol`、`frameVarBase`、`debugClosureSlot`，以及按 push/pop 顺序建立的作用域树：`{startLine, endLine, parent, frameSlots}`。`frameSlots` 是实际帧变量区偏移（`frameVarBase + 函数级相对槽号`）。变量名、类型和值**不在 metadata 中复制**，而由运行期 `var_desc` 提供。
2. **开关与传递**：`CompileManager` 的 `emitDebugInfo`（`-g` / `--debug-info`）开启时创建 collector，经 `generateIR` 的额外参数传入；每 module 的结果写入 `CompileResult::debugMetadata`，再由 `CompileManager` 复制到 `NativeModule::debugMetadata`。默认构建不收集；`biu run` 的 JIT 路径也不启用。
3. **链接嵌入**：`linkNativeExecutable` 在链接阶段把可达 module 的 JSON 合并为单一带版本号文档（`version:1` + `functions` 数组），生成 `.biu_cache/debug_metadata.c` 中的全局 `const char biu_debug_metadata[]` 字符串并编译、链接进 ELF。LLDB 插件通过 ELF 符号读取该字符串，不需要旁路文件。默认构建不生成该源/对象，也不产生 `biu_debug_metadata` 符号。

**额外 debug 槽**：调试构建中，每个带帧函数的帧在原有变量/求值槽之后追加一个隐藏槽，保存该帧的 **callee**（函数/类/模块/函数描述对象等 GC 对象）。代码生成在 `biu_frame_enter` 后生成 `biu_debug_frame_enter(ctx, frame, callee, debugClosureSlot)` 调用；帧容量只在该开关下 `+1`，槽位位于 `debugClosureSlot`（帧变量区偏移）。运行时通过 `biu_callee_closure` **实时**从 callee 解析定义点 closure：普通函数/类/描述对象的 closure 稳定不变；module init 的 callee 是 module 对象，编译器在入口先以 `biu_scope_reserve` 预分配完整模块 closure，后续模块级 `let` / `const` / `import` 优先填空槽。无预分配/槽满的直接追加路径仍可能替换 `module.body[1]`，因此调试读取仍实时解析当前模块 closure（不会停在入口快照）。该槽是 frame tuple 的一部分，参与 GC 标记。默认构建既不追加槽也不生成登记调用。运行时登记、调试帧栈与读取/格式化 ABI 见 [runtime/debug.md](runtime/debug.md)。

验证：`test/compile_manager_test.cpp` 的 `CompileManager.DebugInspectionMetadata` 解析 module metadata，验证入口/依赖函数、嵌套作用域、三个帧槽位、debug 槽及默认关闭路径；`test/cli_test.cpp` 的 `Cli.BuildDebugInspectionMetadata` 用 `readelf -sW` 检查调试 ELF 含 `biu_debug_metadata`、默认 ELF 不含。LLDB 端到端测试见 `docs/debugging.md` 阶段 2 与 `test/lldb_plugin_test.py`。

## 12. 语义高亮 token 收集（compiler 侧）

compiler 提供一套**只读旁路**的 highlight-token 收集能力，供 `biu ls` 的 `textDocument/semanticTokens/full` 使用（协议与图例见 [cli.md](cli.md) §9）。它不参与语义检查、MLIR 生成或运行期 ABI；默认关闭，`build` / `run` 不开启。

### 12.1 数据模型

- `src/biuc/highlight_tokens.hpp` 定义 `HighlightTokenKind`（`namespace` / `class` / `enum` / `interface` / `parameter` / `variable` / `property` / `enumMember` / `function` / `method` / `keyword` / `comment` / `string` / `number` / `operator`）与 modifier 位（`declaration` / `readonly` / `defaultLibrary`）。
- `HighlightTokenSpan` 贮存源码 `Tokenizer::CodePosition`（1-based 行列）、**code-point 长度**、类别和 modifier 位；UTF-16 换算留给 LSP 层。类别枚举顺序与 `biu ls` 的 legend 直接对齐。
- `HighlightTokenCollector` 是可选的 `IrGenState` 旁路指针；未启用时所有记录操作都是空操作。`CollectLexicalHighlightTokens` 从 TokenStream 产出 `keyword` / `comment` / `string` / `number` / `operator`，并跳过非关键字 Word 标识符，交给语义路径处理。`normalizeHighlightTokens` 按位置排序、合并同范围同类别并丢弃重叠项。

### 12.2 作用域元数据与代码生成钩子

- `LexicalScope` 的 `SlotInfo` / `VarBinding` 增加 token category、只读与 `defaultLibrary` 元数据；`bindFrameVar` / `bindClosureVar` 的现有参数保持默认值，生成路径逐处传入实际声明类别（变量 / 参数 / 函数 / 类 / 枚举 / 接口 / import namespace / import variable）。builtin 兜底由 `builtinHighlightKind` 给出类别并带 `defaultLibrary`。
- `generateIR` 增加末位可选 `HighlightTokenCollector*`，`IrGenState` 将其转发到函数体、默认值 thunk 与类预填充状态。声明站点（var/def/enum/interface/class/import/loop/except）记录 `declaration` token，读取与赋值站点记录引用 token；成员声明/访问区分 property/method，method 的判定依据是**调用上下文**（Member 节点是否为 FuncCall/TypeSpec 的 callee，不推导 receiver 类型）。
- 为了让声明 token 指向真实名字而不是整条语句起点，`$IR` 的 name/param 载荷保留 parser token 的原始位置（var / def / enum / class / interface / import / loop 的构造点）。`runTransforms` 末尾对最终 `$IR` 重建 parent 链，成员调用的 method/property 判定因此可沿最终树查询。
- 词法 token 与语义标识符在 `CompileManager` 编译成功后合并、排序、去重后写入 `CompileResult::highlightTokens`。`CompileManager` 构造参数 `collectHighlightTokens` 默认 `false`；`biu ls` 诊断编译显式开启，因此开启与否不影响 MLIR 文本，也不改变 `CompileResult` 既有字段。

### 12.3 验证

`test/semantic_highlight_test.cpp` 覆盖词法类别、Unicode code-point 长度、变量/参数/函数/类型/成员/import/builtin 分类及 modifier 位；`test/compile_manager_test.cpp` 覆盖默认关闭为空、开启后产出、以及开启/关闭时 MLIR 文本一致。协议层的 UTF-16 编码与文档版本缓存测试见 [cli.md](cli.md) §9。
