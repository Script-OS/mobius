# Mobius `import` 语句（import）参考

> 状态：反映当前实现（Mobius v0.1.0，`biuc`）。**本文件为 import 语句的规格：四种语法形式、名字约束、语义阶段、`$IR` 节点、MLIR 生成、示例与测试基准**。
> 实现位置：语法装配与三阶段回调 `src/biuc/import.hpp`（`initImportsStmt`）；编译期状态 `ImportState`（`compile.hpp` 的 `CompileContext::importState`）；`$IR` → MLIR 生成 `src/biuc/mlir_gen.hpp`（`irGenerateImport`）；运行期落地原语 `src/biu_rt/ops.h` §7（`biu_bytes_new` / `biu_scope_define`）。
> 示例程序：`grammar_test/import/`（见 §7）。测试：`test/import_test.cpp`（`[import]`，28 用例）。

---

## 1. 四种语句形式

`import`、`from`、`as` 均为**保留关键字**（`KeywordTokenId`）。四条语句规则的规则键归属内置规则集 `builtin`（[compile.md](../compile.md) §3）：

| 规则键 | 形式 | 根节点（`SeqNode`） | 含义 |
|---|---|---|---|
| `builtin/import_mod` | `import a.b.c` | `Keyword(import) + qualified_name` | 引入 1 个模块；绑定**首段**名（根模块） |
| `builtin/import_mod_alias` | `import a.b.c as x` | `Keyword(import) + qualified_name + Keyword(as) + Identifier` | 引入 1 个模块；以别名绑定**末段**模块 |
| `builtin/import_var` | `from a.b import v1, v2` | `Keyword(from) + qualified_name + Keyword(import) + Identifier (',' Identifier){0,inf}` | 引入 1 个模块中的 1..N 个变量（同名绑定） |
| `builtin/import_var_alias` | `from a.b import v as x` | `Keyword(from) + qualified_name + Keyword(import) + Identifier + Keyword(as) + Identifier` | 引入 1 个变量，以别名绑定 |

`qualified_name` = `Identifier ('.' Identifier)*`（与 `macro.hpp` 的同名构造同构，各头自行构建一份）。

**装配**：`initImportsStmt(commonBlock, keywords, transforms)` 在 `CompileContext` 构造时于 `initMacrosStmt` **之后**调用——`BlockRule::parse` 按子规则**逆序**匹配，后注册者优先，`import` / `from` 为关键字 token，`expression-stmt` 不会误吃；`test/grammar_test_util.hpp` 的 `makeStandardBlock` 同步调用（装配双点纪律，见 [exp.md](exp.md) §8 同款约定）。

**行结构**：与其他语句一致——语句必须在一行内结束（行尾 `EOL`），不支持续行；`import a,` 换行续写、`from m import` 缺变量名、`import a as` 缺别名等一律在解析期失败（`block parse failed.`）。

## 2. 名字约束

### 2.1 模块名

- 形如 `identifier ( "." identifier )*`，每段都是普通标识符（关键字不能作段：`import a.as` 在解析期失败）。
- **首段可以是 `ROOT` / `LIBS`**（[module.md](../module.md) §1）：首段恰为 `ROOT` → `Prefix::ROOT`；恰为 `LIBS` → `Prefix::LIBS`；其余（含非首段的 `ROOT`/`LIBS`）为普通段、按 `Prefix::UNKNOWN` 解析。
- **模块名不能只是 `LIBS` / `ROOT`**（裸头）→ 语义检查期报错「import 语句的模块名不能只是 LIBS/ROOT」。
- 除首段头部外，各段按 `ModuleResolver::resolveModule` 的既有规则解析（每段须全段匹配 `IdentifierRE`，[module.md](../module.md) §5）。

### 2.2 变量名

- `from … import v` 的 `v` 必须**确实存在于目标模块的公开名集合**（`publics`，[compile.md](../compile.md) §4：非下划线开头的名字）。不存在 → 「import 变量不存在：`<模块名>.<变量名>`」；下划线开头 → 「import 语句引入的变量名不是公开名：`<名>`」。
- `builtin` 的公开名集合是**静态表**（`src/biuc/import.hpp` 的 `importBuiltinPublics()`，16 项，与 `biu_module$init$builtin` 填充的模块变量环境一致，由 `test/import_test.cpp` 的 `Import.SemanticsBuiltinPublics` 用真实 builtin 对表守护）。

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
3. **依赖目标登记**：有源文件的各层去重后追加进 `CompileContext::imports`（`semanticCheck()` 的返回值，由 `compile()` 环检测 + `emit` + `co_await`）。目录型 module（无同名 `.biu`）无需编译，不登记。

### 3.2 目标编译完成后的绑定解析（`resolveImportBindings`）

`compile()` 在全部目标 `co_await` 完成后调用 `CompileContext::resolveImportBindings(results)`：用各目标的 `publics`（`CompileResult::publics`）校验 §2.2 的变量存在性与公开性。目标未提供 public 表（如目录型 module）→ 跳过检查。

### 3.3 变量名注册（`VarRegister`）

把 §2.3 的绑定名登记进 `ImportState::rootScope`（`{名字, isConst}`）并做重复检查；同时把公开名记入 `ImportState::publicNames`。`runTransforms` 在 VarRegister 阶段之后把这些名字汇总进 `CompileContext::publics`（规则键 `builtin/import`），使本模块的 import 绑定对下游模块可见。

### 3.4 语法转换（`SyntaxConvert`）

语句节点**就地替换**为 `$IR/import`（回调返回恰 1 个节点）。相关规则最后注册 → SyntaxConvert 阶段**最先应用**，先于 `builtin/commonBlock` 的 `$IR/func` 包装与 `builtin/moduleRoot` 的 `$IR/module` 收根。

## 4. scope 与 const

- 绑定在运行期表现为**模块变量环境中的 var_desc**（[runtime/layout.md](../runtime/layout.md) §4）：`[名字 bytes, 值]`。
- **const 表达**：值槽写为 `biu_field_create(value, FIELD_TAG_CONST)`。读路径 `biu_get` 用 `biu_slot_ptr` 归一化（对非 const 的裸指针零影响）；写路径 `biu_set` 遇到 `FIELD_TAG_CONST` 拒绝覆盖。GC 对 tuple 槽位本就按 tag 掩码（[runtime/gc.md](../runtime/gc.md) §3.4），带 tag 的值安全。
- 新增变量只能经 `biu_scope_define`（§6.1）——`biu_set` 对 module 仍只允许覆盖既有变量、不可新增。

## 5. `$IR` 节点与 MLIR 生成

### 5.1 `$IR` 节点形状（自包含，不依赖 side table）

| 规则 | 结构 |
|---|---|
| `$IR/import` | `subNodes = [$IR/import_seg × N, $IR/import_bind…]` |
| `$IR/import_seg` | `subNodes = [Token(段名)]`；`subId = 1` 该段有源文件（传 init 符号）/ `0` 目录型（传 NULL） |
| `$IR/import_bind` | `subId = 0` 绑根模块（第 0 段）/ `1` 绑末段模块 / `2` 取末段模块的成员变量；`subNodes = [Token(变量名), Token(绑定名)]`（`subId 2` 才有两个 token） |

配套：`builtin/pass → $IR/pass`（无操作语句，使 `$IR/func` 的函数体可整体降级）；`$IR/macro_*` 在生成侧为 no-op（运行期注册语义仍留空，[compile.md](../compile.md) §6.2）。

### 5.2 生成序列（以 `import a.b as C` 为例）

```
; module 级：字符串常量 + 外部符号声明
llvm.mlir.global internal constant @__biu_str_0("a\00") {addr_space = 0 : i32}
llvm.func @biu_bytes_new(!llvm.ptr, !llvm.ptr, i64, i1) -> !llvm.ptr
llvm.func @biu_import(!llvm.ptr, !llvm.ptr, !llvm.ptr, !llvm.ptr) -> !llvm.ptr
llvm.func @biu_scope_define(!llvm.ptr, !llvm.ptr, !llvm.ptr, !llvm.ptr, i1)
llvm.func @biu_module$init$b(!llvm.ptr, !llvm.ptr, !llvm.ptr) -> !llvm.ptr   ; 有源文件的段

; 函数体（init 入口）
%0  = llvm.mlir.zero : !llvm.ptr                                ; base = NULL（根模块）
%1  = llvm.mlir.addressof @__biu_str_0 : !llvm.ptr
%2  = llvm.mlir.constant(1 : i64) : i64                         ; len
%3  = llvm.mlir.constant(false) : i1                            ; pin
%4  = llvm.call @biu_bytes_new(%arg0, %1, %2, %3) : … -> !llvm.ptr
%5  = llvm.mlir.zero : !llvm.ptr                                 ; 目录型段的 initFn = NULL
%6  = llvm.call @biu_import(%arg0, %0, %4, %5) : … -> !llvm.ptr  ; a
%7  = … @__biu_str_1("b") …
%10 = llvm.call @biu_bytes_new(…) -> !llvm.ptr
%12 = llvm.mlir.addressof @biu_module$init$b : !llvm.ptr
%13 = llvm.call @biu_import(%arg0, %6, %10, %12) : … -> !llvm.ptr ; b
%17 = … @__biu_str_2("C") …                                     ; 绑定名
%18 = llvm.mlir.constant(true) : i1                              ; isConst
llvm.call @biu_scope_define(%arg0, %arg1, %17, %13, %18) : … -> ()   ; 定义进模块 scope
llvm.return %arg1 : !llvm.ptr                                    ; init 返回构造好的 module
```

- `%arg0 / %arg1 / %arg2` = `$IR/func` 函数体的三个入口参数（`ctx` / `callee` / `args`，BIU_FN 契约，[runtime/layout.md](../runtime/layout.md) §6.2）；`biu_scope_define` 的目标模块就是 `callee`。
- 绑定值：`import_mod` → 第 0 段模块；`import_mod_alias` → 末段模块；`import_var*` → `llvm.call @biu_get(ctx, 末段模块, 变量名bytes)`。
- 参数名各段**逐段调用** `biu_import`（`base` 依次串联），与 [runtime.md](../runtime/runtime.md) §2 的逐级约定一致。
- **LLVM 方言的符号可见性**：被 `llvm.call` / `llvm.mlir.addressof` 引用的符号必须在 module 作用域可见，故生成前先写 `llvm.func` 外部声明（`irEnsureDecl`，已存在则跳过）。
- **名称 bytes 的 pin**：`biu_bytes_new` 以 `pin=false` 创建——名称在同一次调用内即被消费（`biu_import` 复制进完整名、`biu_scope_define` 写进 var_desc 后由模块可达）；本 runtime 的 GC 不在分配路径触发（只有显式 `GCCollect` / `GCLoop`），故安全。`unpinGCItem` 是 `gc.h` 的宏（无符号），因此生成代码不调用它。

### 5.3 接线

`CompileManager::compile` 协程顺序：设置 `importState.resolver` / `currentModule` → 编译器注释 → parse → `semanticCheck`（得 import 目标）→ 环检测 + `emit` + `co_await` → `resolveImportBindings`（收集各目标 `publics`）→ `runTransforms` → `generateIR` 并把 MLIR 文本存入 `CompileResult::mlir`。

## 6. 运行期原语（`src/biu_rt/ops.h` §7）

| API | 契约 |
|---|---|
| `biu_bytes *biu_bytes_new(ctx, const char *data, size_t len, bool pin)` | 新建 `biu_bytes`（复制 `data[0..len)`）；`data` 可为 NULL（`len == 0`）；失败返回 NULL 并置错 |
| `bool biu_scope_define(ctx, biu_ptr module, biu_ptr name, biu_ptr value, bool isConst)` | 把 `[name, 带 tag 的 value]` 追加进 module 的变量环境（重建更长的 closure，旧元素原样保留）；同名已存在 → 失败；`isConst` → `FIELD_TAG_CONST` |

两函数均遵循 ops 的「入口清 `ctx->error`、失败置哨兵」纪律，失败出口不遗留 pin 对象。`biu_get` 对模块变量的返回值经 `biu_slot_ptr` 归一化；`biu_set` 拒绝覆盖 const 变量。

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
libs/grammarlib/package.yaml  # name: grammarlib（依赖库根 = import/libs）
libs/grammarlib/mod.biu       # import builtin
```

`test/import_test.cpp`（`[import]`）分八组：解析（四形式 / 多变量 / 多段名）、解析负例、语义正例（builtin 特例、ROOT、LIBS、publics）、语义负例（裸头、模块不存在、缺 resolver、变量不存在、非公开名、名字冲突）、transform（`$IR/import` 结构 + `$IR/pass`）、MLIR 结构（`biu_import` / `biu_get` / `biu_scope_define` / `biu_bytes_new` 计数、全局常量数、`verify()`）、`CompileManager` 全流程（依赖编译 + `CompileResult::mlir` 文本）、**JIT 真实执行**（`convert-to-llvm` → `mlir::ExecutionEngine` → 调用 `biu_module$init$<名>`，断言模块变量环境真的多出 const 绑定且 `biu_set` 拒绝覆盖）。

## 8. 已知限制与非目标

- 运行期模块名不含包名（moduleCache 按点分名寻径）：不同 package 的同名 module 会共享缓存条目。
- 不支持 `import *` 批量导入、嵌套 / 条件导入、多行续写。
- 表达式求值 lowering（`expression-stmt` → MLIR）仍未实现，因此 import 之外的语句还不能生成代码；`$IR/macro_*` 的运行期注册语义同样留空（[compile.md](../compile.md) §6.2/§10）。
- 前端尚未产出变量定义语句，`publics` 目前只由 import 绑定贡献（[compile.md](../compile.md) §4 的完整登记规则仍留空）。
- 可执行文件生成（`link` 落盘）仍留空；MLIR 文本目前只存入编译结果。
