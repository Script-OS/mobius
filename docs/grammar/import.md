# Mobius `import` 语句（import）参考

> 状态：反映当前实现（Mobius v0.1.0，`biuc`）。**本文件为 import 语句的规格：四种语法形式、名字约束、语义阶段、`$IR` 节点、MLIR 生成、示例与测试基准**。
> 实现位置：语法装配与三阶段回调 `src/biuc/import.hpp`（`initImportsStmt`）；编译期状态 `ImportState`（`compile.hpp` 的 `CompileContext::importState`）；`$IR` → MLIR 生成 `src/biuc/mlir_gen.hpp`（`irGenerateImport`）；运行期落地原语 `src/biu_rt/ops.h` §7（`biu_bytes_new` / `biu_scope_define`）。
> 示例程序：`grammar_test/import/`（见 §7）。测试：`test/import_test.cpp`（`[import]`，28 用例）。

---

## 1. 四种语句形式

`import`、`from`、`as` 均为**保留关键字**（`KeywordTokenId`）。四条语句规则的规则键归属内置规则集 `builtin`（[compile.md](../compile.md) §3），用与 [macro.md](macro.md) §2.3–§2.5 **同一表示法**（`macro stmt <规则名> <子块槽位> <根节点文法>`）描述：

```
macro stmt importMod       None Keyword("import") + qualifiedName
macro stmt importModAlias  None Keyword("import") + qualifiedName + Keyword("as") + Identifier()
macro stmt importVar       None Keyword("from") + qualifiedName + Keyword("import") + Identifier() + (Symbol(",") + Identifier())(0, inf)
macro stmt importVarAlias  None Keyword("from") + qualifiedName + Keyword("import") + Identifier() + Keyword("as") + Identifier()
```

共享派生规则 `qualifiedName`（**不单独注册**为规则键；`import.hpp` / `macro.hpp` 各自持有一份同构的 `SeqNode` 局部构造）：

```
qualifiedName = (Identifier() + Symbol("."))(0, inf) + Identifier()
```

**记号约定**（完整图例见 [macro.md](macro.md) §2.1 / §2.6 与 [var.md](var.md) §1）：

1. **表示法** `macro stmt <规则名> <子块槽位> <根节点文法>`（定义见 [macro.md](macro.md) §2.5）；`None` = **无子块**（`StmtRule` 的 `subBlock` 为空）→ 语句必须直接以行尾 `EOL` 结束。
2. **根节点文法**：`+` = **Seq** 顺序拼接（`SeqNode`）；`( … )(min, max)` = **Repeat** 重复（`RepeatNode{…, min, max}`，与 [macro.md](macro.md) §2.2 同一写法）——本文只用 `(0, inf)` = 零或多次（上限 `std::string::npos`）；未写 `(min, max)` 的元素即必需恰好 1 次。
3. **原子**：`Keyword("…")` / `Identifier()` / `Symbol("…")` = `TokenNode` 的三种词法分类（`Word + KeywordTokenId` / `Word + IdentifierTokenId` / `Symbol`）。
4. **产生式名 = 规则键第二段**：`importMod` ↔ `builtin/importMod` 等（与 `macro.md` 的 `macro_stmt` ↔ `builtin/macro_stmt` 同构）；`qualifiedName` 是派生规则，无规则键。

> 两处命名对账：
> - `Symbol(".")` 与 [macro.md](macro.md) §2.2 的裸字面 `"."` 是同一个 `TokenNode{Symbol, "."}`（该文件说明行本就写作 `Symbol/"."`）。
> - `macro.md` 自身仍写作 `qualified_name` / `macro_stmt`（snake_case）——本文按统一命名使用小驼峰，两处命名**待后续统一**。

四种形式与含义：

| 规则键 | 形式 | 根节点文法 | 含义 |
|---|---|---|---|
| `builtin/importMod` | `import a.b.c` | `Keyword("import") + qualifiedName` | 引入 1 个模块；绑定**首段**名（根模块） |
| `builtin/importModAlias` | `import a.b.c as x` | `Keyword("import") + qualifiedName + Keyword("as") + Identifier()` | 引入 1 个模块；以别名绑定**末段**模块 |
| `builtin/importVar` | `from a.b import v1, v2` | `Keyword("from") + qualifiedName + Keyword("import") + Identifier() + (Symbol(",") + Identifier())(0, inf)` | 引入 1 个模块中的 1..N 个变量（同名绑定） |
| `builtin/importVarAlias` | `from a.b import v as x` | `Keyword("from") + qualifiedName + Keyword("import") + Identifier() + Keyword("as") + Identifier()` | 引入 1 个变量，以别名绑定 |

**装配**：`initImportsStmt(commonBlock, keywords, transforms)` 在 `CompileContext` 构造时**最后**调用（`initExpStmtTransforms` → `initMacrosStmt` → `initVarsStmt` → `initImportsStmt`）——`BlockRule::parse` 按子规则**逆序**匹配，后注册者优先，`import` / `from` / `as` 为关键字 token，`expression-stmt` 不会误吃；`test/grammar_test_util.hpp` 的 `makeStandardBlock` 同步调用（装配双点纪律，见 [exp.md](exp.md) §8 同款约定）。

**行结构**：与其他语句一致——语句必须在一行内结束（行尾 `EOL`），不支持续行；`import a,` 换行续写、`from m import` 缺变量名、`import a as` 缺别名等一律在解析期失败（`block parse failed.`）。

## 2. 名字约束

### 2.1 模块名

- 形如 §1 的共享派生规则 `qualifiedName`（`(Identifier() + Symbol("."))(0, inf) + Identifier()`），每段都是普通标识符（关键字不能作段：`import a.as` 在解析期失败）。
- **首段可以是 `ROOT` / `LIBS`**（[module.md](../module.md) §1）：首段恰为 `ROOT` → `Prefix::ROOT`；恰为 `LIBS` → `Prefix::LIBS`；其余（含非首段的 `ROOT`/`LIBS`）为普通段、按 `Prefix::UNKNOWN` 解析。
- **模块名不能只是 `LIBS` / `ROOT`**（裸头）→ 语义检查期报错「import 语句的模块名不能只是 LIBS/ROOT」。
- 除首段头部外，各段按 `ModuleResolver::resolveModule` 的既有规则解析（每段须全段匹配 `IdentifierRE`，[module.md](../module.md) §5）。

### 2.2 变量名

- `from … import v` 的 `v` 必须**确实存在于目标模块的公开名集合**（`publics`，[compile.md](../compile.md) §4：非下划线开头的名字）。不存在 → 「import 变量不存在：`<模块名>.<变量名>`」；下划线开头 → 「import 语句引入的变量名不是公开名：`<名>`」。包根 module 若有可选实现文件 `<package name>.biu`，其公开名来自该实现；没有实现文件的包根与目录 module 公开名集合为**空表**，因此从这类目标导入变量必然在编译期报「import 变量不存在」。
- `builtin` 的公开名集合是**静态表**（`src/biuc/import.hpp` 的 `importBuiltinPublics()`，27 项，与 `biu_module$init$builtin` 填充的模块变量环境一致，由 `test/import_test.cpp` 的 `Import.SemanticsBuiltinPublics` 用真实 builtin 对表守护）。

### 2.3 别名与绑定名

| 形式 | 绑定名 |
|---|---|
| `import a.b.c` | `a`（首段 = 根模块） |
| `import a.b.c as x` | `x` |
| `from a.b import v` | `v`（同名） |
| `from a.b import v as x` | `x` |

绑定名会登记进**当前模块的根 scope**，要求「尚未定义」：重复（含两条 import 绑定同名、或与已登记的根 scope 名字冲突）→ 「import 名字与当前模块根 scope 已定义的名字冲突：`<名>`」。

**权限**：import 产生的绑定一律**只读（const）**（§4）。

## 3. 语义阶段

四条规则各注册一条 `TransformRule`（[compile.md](../compile.md) §5），三个阶段职责如下。

### 3.1 语义检查（`SemanticCheck`）

1. **放置检查**：语句的直接 parent 必须是文件根 block（`builtin/commonBlock`），且祖父 rule 为 `builtin/moduleRoot`；否则「import 语句必须在文件根 block 下」。
2. **模块名解析**（`ImportState::resolver` / `currentModule` 由 `CompileManager::compile` 在构造上下文后设置）：
   - 剥掉 `ROOT` / `LIBS` 头（`importStripPrefix`），得到「模块名各段」；
   - **`builtin` 特例**：段序列恰为 `{builtin}` 且无头 → 目标为 runtime 内置模块，不经 resolver、不登记编译依赖（其 init 入口由 `libbiu_rt.so` 提供，[builtin.md](../builtin.md) §5）；
   - 其余：**逐前缀**解析（长度 1..N），每层记录 `ModulePath` 与该层**是否有源文件**（`levelHasSource`，决定 §5 是否为该段传 init 符号）。任一层失败 → 「import 模块解析失败：`<模块名>`」。
3. **跨包一致性与自洽校验**（`$IR` 的 package 段只能有一个，故必须同包）：
   - 各层 `package.name` / `package.path` 必须相同，否则「import 模块名跨越 package 边界：`<模块名>`」——`Prefix::UNKNOWN` 的逐前缀解析理论上可「浅层按 ROOT 命中当前 package、深层退回 LIBS 命中别家 package」，链式 `biu_import` 无法表达换包，必须拒绝；
   - 每层 `parts` 必须是 `levels.back().parts` 的递增前缀，否则「import 解析结果不自洽：`<模块名>`」（防御）。
4. **规范名投影**：记录 `packageName`（= 目标 package 名）、`canonicalParts`（= `levels.back().parts`，即**规范模块段**）、`canonicalHasSource`（每段是否有源文件）、`firstSegIndex`（首段模块在链中的下标：`levels.front().parts.size()`，0 = 包根 module 本身 / 1 = 包内第一段）、`packageHasSource`（包根可选 `<package name>.biu` 是否存在）。
   **注意**：句法段 `segments` 与 `canonicalParts` 不等价——`LIBS.grammarlib.mod` 的 `segments = [grammarlib, mod]`，而 `levels[0].parts = []`（包根 module）、`levels[1].parts = ["mod"]`；IR 与代码生成一律用后者。
5. **依赖目标登记**：有源文件的各层去重后追加进 `CompileContext::imports`（`semanticCheck()` 的返回值，由 `compile()` 环检测 + `emit` + `co_await`）。目录型 module（无同名 `.biu`）无需编译，不登记；包根有 `<package name>.biu` 实现时也登记（当前 module 自身就是该包根时跳过自依赖），因为链根初始化需要它。

### 3.2 目标编译完成后的绑定解析（`resolveImportBindings`）

`compile()` 在全部目标 `co_await` 完成后调用 `CompileContext::resolveImportBindings(results)`：对 `from … import v` **始终**执行 §2.2 的变量存在性与公开性检查。公开名表来源：

* `builtin` → `importBuiltinPublics()` 静态表；
* 有实现文件的目标 → `ResolvedImport::publics`（来自其 `CompileResult::publics`）；若应有实现却缺少编译结果 → 直接抛「import 目标模块缺少编译结果」编译错误，不得静默跳过；
* 有可选实现的包根 module → `ResolvedImport::publics`（来自其 `<package name>.biu` 实现）；包根没有该文件或目录 module 没有实现文件 → 按 ImportEntry 的目标源文件信息确定为**空公开名表**，后续逐变量检查给出确定性的编译期失败。

因此无源目标的 `from` 错误不再延迟到运行期；编译失败发生在产物落盘之前。

### 3.3 变量名注册（`VarRegister`）

把 §2.3 的绑定名登记进 `ImportState::rootScope`（`{名字, isConst, rule}`）并做重复检查。`runTransforms` 在 VarRegister 阶段之后从 `rootScope` 收集**所有非下划线开头**的名字进 `CompileContext::publics`（保留来源规则键；import 绑定规则键为 `builtin/import`），因此 import 绑定与模块级声明一起成为公开名。

`rootScope` 的语义是「**模块根 scope 已定义的名字**」——不限于 import 绑定：模块级 `let` /
`const`、`def`、`class`、`enum`、`interface` 与 import 绑定共用同一个模块 closure（[var.md](var.md) §2），各自登记进 `rootScope` 并互为查重来源（两种源码顺序都能查出重名）。category=1 的分组 block 中的声明也在 VarRegister 登记；下划线开头的名字仍保留在 `rootScope` 中用于查重，但不会进入 `publics`。

### 3.4 语法转换（`SyntaxConvert`）

语句节点**就地替换**为 `$IR/import`（回调返回恰 1 个节点）。相关规则最后注册 → SyntaxConvert 阶段**最先应用**，先于 `builtin/commonBlock` 的 `$IR/func` 包装与 `builtin/moduleRoot` 的 `$IR/module` 收根。

## 4. scope 与 const

- 绑定在运行期表现为**模块变量环境中的 var_desc**（[runtime/layout.md](../runtime/layout.md) §4）：`[名字 bytes, 类型约束, 值]`（类型槽恒 `builtin.Any`——import 没有源码级约束语法，由 `biu_scope_define` 自己声明该默认值，且**不做**约束检查）。
- **const 表达**：值槽写为 `biu_field_create(value, FIELD_TAG_CONST)`。读路径 `biu_get` 用 `biu_slot_ptr` 归一化（对非 const 的裸指针零影响）；写路径 `biu_set` 遇到 `FIELD_TAG_CONST` 拒绝覆盖。GC 对 tuple 槽位本就按 tag 掩码（[runtime/gc.md](../runtime/gc.md) §3.4），带 tag 的值安全。
- 新增变量只能经 `biu_scope_define`（§6.1）——`biu_set` 对 module 仍只允许覆盖既有变量、不可新增。

## 5. `$IR` 节点与 MLIR 生成

### 5.1 `$IR` 节点形状（自包含，不依赖 side table）

| 规则 | 结构 |
|---|---|
| `$IR/import` | `subNodes = [$IR/import_pkg?, $IR/import_seg × N, $IR/import_bind…]` |
| `$IR/import_pkg` | `subNodes = [Token(package 名), Token(包根实现标记)]`，标记为 `"1"`（存在 `<package name>.biu`）/ `"0"`（无实现）；`subId = 首段模块在链中的下标`（`0` = 首段就是 package 段本身，如 `LIBS.pkg` / `LIBS.pkg.mod`；`1` = 首段是包内第一段）。**`builtin` 目标不生成该节点**（runtime 内置名无 package 段）。实现标记决定链根 `biu_import(NULL, packageName, init)` 是否传包根 init |
| `$IR/import_seg` | 规范模块段（`levels.back().parts`，**不含 package 段**）；`subNodes = [Token(段名)]`；`subId = 1` 该段有源文件（传 init 符号）/ `0` 目录型（传 NULL） |
| `$IR/import_bind` | `subId = 0` 绑首段模块（下标由 `import_pkg.subId` 给出；无 `import_pkg` 时为链首）/ `1` 绑末段模块 / `2` 取末段模块的成员变量；`subNodes = [Token(变量名), Token(绑定名)]`（`subId 2` 才有两个 token） |

配套：`builtin/pass → $IR/pass`（无操作语句，使 `$IR/func` 的函数体可整体降级）；`$IR/macro_*` 在生成侧为 no-op（运行期注册语义仍留空，[compile.md](../compile.md) §6.2）。

### 5.2 生成序列（以 `import a.b as C`（package `pkg`，包根无实现文件）为例）

完整名 = **规范 module 名** `pkg.a.b`（[module.md](../module.md) §5.4）：模块对象的 `body[0]`、入口符号 mangle 的输入、`moduleCache` 路径三者同一字符串。

```
; module 级：字符串常量 + 外部符号声明
llvm.mlir.global internal constant @__biu_str_0("pkg\00") {addr_space = 0 : i32}
llvm.func @biu_bytes_new(!llvm.ptr, !llvm.ptr, i64, i1) -> !llvm.ptr
llvm.func @biu_import(!llvm.ptr, !llvm.ptr, !llvm.ptr, !llvm.ptr) -> !llvm.ptr
llvm.func @biu_scope_define(!llvm.ptr, !llvm.ptr, !llvm.ptr, !llvm.ptr, i1)
llvm.func @biu_module$init$pkg.a.b(!llvm.ptr, !llvm.ptr, !llvm.ptr) -> !llvm.ptr ; 有源文件的段

; 函数体（init 入口）
%0  = llvm.mlir.zero : !llvm.ptr                                 ; base = NULL（根模块）
%1  = … @__biu_str_0("pkg") …
%4  = llvm.call @biu_bytes_new(%arg0, %1, %2, %3) : … -> !llvm.ptr
%5  = llvm.mlir.zero : !llvm.ptr                                 ; package 段 initFn = NULL（包根无实现文件）
%6  = llvm.call @biu_import(%arg0, %0, %4, %5) : … -> !llvm.ptr   ; package 段 → module "pkg"
%7  = … @__biu_str_1("a") …
%10 = llvm.call @biu_bytes_new(…) -> !llvm.ptr
%11 = llvm.mlir.zero : !llvm.ptr                                 ; 目录型段 initFn = NULL
%12 = llvm.call @biu_import(%arg0, %6, %10, %11) : … -> !llvm.ptr ; a → module "pkg.a"
%13 = … @__biu_str_2("b") …
%16 = llvm.call @biu_bytes_new(…) -> !llvm.ptr
%17 = llvm.mlir.addressof @biu_module$init$pkg.a.b : !llvm.ptr    ; 完整名含 package 首段
%18 = llvm.call @biu_import(%arg0, %12, %16, %17) : … -> !llvm.ptr ; b → module "pkg.a.b"
%22 = … @__biu_str_3("C") …                                      ; 绑定名
%23 = llvm.mlir.constant(true) : i1                               ; isConst
llvm.call @biu_scope_define(%arg0, %arg1, %22, %18, %23) : … -> ()    ; 定义进模块 scope
llvm.return %arg1 : !llvm.ptr                                     ; init 返回构造好的 module
```

- `%arg0 / %arg1 / %arg2` = `$IR/func` 函数体的三个入口参数（`ctx` / `callee` / `args`，BIU_FN 契约，[runtime/layout.md](../runtime/layout.md) §6.2）；`biu_scope_define` 的目标模块就是 `callee`。
- **链从 package 层起**：`biu_import(NULL, "pkg", NULL)` 构造 package 段（无实现的包根是目录型空白 module），随后逐规范段下行；`moduleCache` 的 trie 首层即 package 名，故跨 package 的同名 module 落在不同子树（[call.md](../runtime/call.md) §3.1）。`builtin` 无 package 段（runtime 内置全局名），链根直接是 `builtin`。
- **包根实现文件**：`$IR/import_pkg` 的第二个 token 为 `"1"` 时，代码生成声明并取 `llvm.mlir.addressof @biu_module$init$<package name>`，作为链根 `biu_import(NULL, packageName, init)` 的第 4 实参；该 init 在进入子 module 前执行。标记为 `"0"` 时仍传 NULL。当前 module 自身就是该包根时，链根直接复用当前 module，不再调用自导入。
- **根 `builtin` 的运行期身份**：根 `builtin` import 解析到当前运行期上下文已有的 canonical builtin（`ctx->builtins`）。锚点存在时直接复用同一 module 对象，不因 import 新建、重新初始化或替换 builtin；锚点为空时才首次构造并初始化一次。普通用户模块仍按既有 `moduleCache` 缓存/初始化语义处理。
- **init 符号**：第 j 段的 init 符号 = `biu_module$init$` + mangle(package 名 + 段…段 j)——与编译该 module 时 `moduleFullName` 生成的符号一致（`compile_manager.cpp`）。
- 绑定值：`importMod` → 首段模块（下标由 `$IR/import_pkg.subId` 给出）；`importModAlias` → 末段模块；`importVar*` → `llvm.call @biu_get(ctx, 末段模块, 变量名bytes)`。
- **LLVM 方言的符号可见性**：被 `llvm.call` / `llvm.mlir.addressof` 引用的符号必须在 module 作用域可见，故生成前先写 `llvm.func` 外部声明（`irEnsureDecl`，已存在则跳过）。
- **名称 bytes 的 pin**：`biu_bytes_new` 以 `pin=false` 创建——名称在同一次调用内即被消费（`biu_import` 复制进完整名、`biu_scope_define` 写进 var_desc 后由模块可达）；本 runtime 的 GC 不在分配路径触发（只有显式 `GCCollect` / `GCLoop`），故安全。`unpinGCItem` 是 `gc.h` 的宏（无符号），因此生成代码不调用它。

### 5.3 接线

`CompileManager::compile` 协程顺序：设置 `importState.resolver` / `currentModule` → 编译器注释 → parse → `semanticCheck`（得 import 目标）→ 环检测 + `emit` + `co_await` → `resolveImportBindings`（收集各目标 `publics`）→ `runTransforms` → `generateIR` 并把 MLIR 文本存入 `CompileResult::mlir`。

## 6. 运行期原语（`src/biu_rt/ops.h` §7）

| API | 契约 |
|---|---|
| `biu_bytes *biu_bytes_new(ctx, const char *data, size_t len, bool pin)` | 新建 `biu_bytes`（复制 `data[0..len)`）；`data` 可为 NULL（`len == 0`）；失败返回 NULL 并置错 |
| `bool biu_scope_reserve(ctx, biu_ptr module, size_t slots)` | 模块 init 入口预分配 `body[1]` 的稳定 closure（保留父槽与已有变量槽；容量足够 no-op；`slots==0` 且无既有环境时保持为空） |
| `bool biu_scope_define(ctx, biu_ptr module, biu_ptr name, biu_ptr value, bool isConst)` | 把 `[name, 带 tag 的 value]` 写入 module 的变量环境：优先填第一个空槽，无空槽才重建更长 closure 并追加；同名已存在 → 失败；`isConst` → `FIELD_TAG_CONST` |

这些函数均遵循 ops 的错误纪律（失败置 `ctx->exception`、成功不额外清既有异常），失败出口不遗留 pin 对象。`biu_get` 对模块变量的返回值经 `biu_slot_ptr` 归一化；`biu_set` 拒绝覆盖 const 变量。

## 7. 示例程序与测试基准

`grammar_test/import/`（约定见 [grammar_test/README.md](../../grammar_test/README.md)）：

```
package.yaml            # name: import_demo
demo_import_mod.biu     # import builtin
demo_import_mod_alias.biu  # import builtin as B
demo_import_var.biu     # from builtin import Int
demo_import_var_alias.biu  # from builtin import Int as MyInt
demo_all.biu            # 四种形式各一条 + pass
sub_module.biu          # import builtin（demo_root 的依赖目标，publics = {builtin}）
demo_root.biu           # import ROOT.sub_module / from ROOT.sub_module import builtin
demo_libs.biu           # import LIBS.grammarlib.mod
demo_cross_pkg.biu      # import LIBS.grammarlib.mod as A / import LIBS.other_lib.mod as B（跨包同名）
libs/grammarlib/package.yaml  # name: grammarlib（依赖库根 = import/libs）
libs/grammarlib/mod.biu       # pass（只作依赖目标，无实际内容）
libs/other_lib/package.yaml   # name: other_lib
libs/other_lib/mod.biu        # pass（与 grammarlib/mod.biu 叶段同名、不同包）
```

> 注：示例里的 `import builtin` 都是**被演示的语句本身**（`import` 四种形式、`sub_module` 的
> `publics = {builtin}` 供 `demo_root` 导入）。builtin 的导出变量本身**默认可见**、不需要
> `import builtin`（[exp.md](exp.md) §9.8），故与 import 语义无关的示例都不写这一行
> （`grammar_test/exp/` 只有 `demo_var_member.biu` 保留，因为它演示的正是「导入的模块按名
> 绑定为模块变量」）。

`test/import_test.cpp`（`[import]`）分八组：解析（四形式 / 多变量 / 多段名）、解析负例、语义正例（builtin 特例、ROOT、LIBS、publics）、语义负例（裸头、模块不存在、缺 resolver、变量不存在、非公开名、名字冲突、**跨 package 边界**、**包根/无源目录空公开名**、**有源目标缺编译结果**）、transform（`$IR/import` + `$IR/import_pkg` + `$IR/import_seg` 结构、`$IR/pass`）、MLIR 结构（`biu_import` / `biu_get` / `biu_scope_define` / `biu_bytes_new` 计数、全局常量数、规范名符号、`verify()`）、`CompileManager` 全流程（依赖编译 + `CompileResult::mlir` 文本，符号为规范全名）、**JIT 真实执行**（`convert-to-llvm` → `mlir::ExecutionEngine` → 调用 `biu_module$init$<规范名>`，断言模块变量环境真的多出 const 绑定且 `biu_set` 拒绝覆盖）。跨包唯一性由 `Import.CrossPackageSymbols`（两个 init 符号不同）与运行期用例 `ModuleCache.PackageIsolation` / `Import.PackageLevelChain` 守护。根 builtin 的 canonical 锚点身份在本文件的 `Import.JitImport*` 中通过夹具 `builtinMod` 断言；锚点/缓存运行期规则与后置 builtin import 分别由 `test/ops_test.cpp` 的 `Import.BuiltinAnchor*`、`test/def_test.cpp` 的 `Def.JitLateBuiltinImport` 与 `test/cli_test.cpp` 的 `Cli.LateBuiltinImportNativeAndJit` 守护。无源目标的编译失败发生在产物落盘前，由 `test/cli_test.cpp` 的 `Cli.BuildFromNoSourceModuleFails` 断言不生成可执行文件。包根可选实现的依赖登记/初始化链由 `Import.PackageRootImplementationChain`、`CompileManager.PackageRootPublicImport`、`ModuleCache.PackageRootInitCache` 与 `JitRun.PackageRootImport` 守护。

## 8. 已知限制与非目标

- `builtin` 是 runtime 内置的**全局名**（无 package 段，直接位于 `moduleCache` 根表）；根 builtin import 以 `ctx->builtins` 为 canonical 锚点，锚点存在时复用同一对象，不创建第二个 builtin。若某 package 命名为 `builtin` 会与之冲突（保留名）。
- 包根 module 为目录形态，可有可选实现文件 `<package name>.biu`（[module.md](../module.md) §5）；存在时 package 段 `mod_init` 为该实现的 init 且公开名来自该实现。没有实现文件的包根/目录 module 公开名集合为空，`from LIBS.<包> import v` 这类「从包根取变量」在编译期报「import 变量不存在」，不等到运行期。
- 不支持 `import *` 批量导入、嵌套 / 条件导入、多行续写。
- 表达式求值 lowering 已实现一个子集（`expression-stmt` → `$IR/exp` → 栈式 runtime 调用，中间结果 push/pop 进当前帧临时槽，见 [exp.md](exp.md) §9）——import 之外的语句现在也能生成代码；仍未实现的是 [exp.md](exp.md) §9.3 的留空节点（`FuncCall` / `TypeSpec` / `Str` / `Self` / `FuncType` / `Is` / `And` / `Xor` / `Or` / `Await` / `Range`，编译期报错）。`$IR/macro_*` 的运行期注册语义同样留空（[compile.md](../compile.md) §6.2/§10）。
- 可执行文件生成（`link` 落盘）仍留空；MLIR 文本目前只存入编译结果。
