# grammar_test：语句示例程序目录

**约定**：每新增一种语句（语句层语法），必须在 `grammar_test/<类别>/` 下提供配套的
**示例程序**（`.biu` 源码），并在 `test/<类别>_test.cpp` 中提供**对应测试用例**，用示例
程序本身作为测试输入——验证它既能被**正确解析**，也能被**正确执行**（编译全流程 +
`$IR` 转换 + MLIR 生成；有运行期语义的语句还要经 MLIR JIT 真实执行并检查结果）。

示例程序是**规格的可执行副本**：它们是测试的 oracle，不是玩具文件——不要为了测试通过
而修改示例语义；反之示例语义变更必须同步更新测试与 `docs/`。

## 现行类别

| 目录 | 语句 | 规格 | 测试 |
|---|---|---|---|
| `import/` | `import` 语句四种形式（`import m`、`import m as x`、`from m import v…`、`from m import v as x`） | [docs/grammar/import.md](../docs/grammar/import.md) | `test/import_test.cpp`（`[import]`） |
| `exp/` | 表达式语句（`commonExp`：原子 / 括号 / 成员 / 下标 / 一元 / 二元 / 比较） | [docs/grammar/exp.md](../docs/grammar/exp.md) §9 | `test/exp_lowering_test.cpp`（`[ExpLowering]`） |
| `exp/`（组件） | ref 表达式组件 `refExp`（`ref(getter, setter)` / `ref(x)`），接在 `let` / `const` 的初始化槽 | [docs/grammar/ref.md](../docs/grammar/ref.md) | `test/ref_test.cpp`（`[ref]`） |
| `def/` | 函数定义语句 `def`：参数表 / 类型特化参数表 / 返回值约束 / 缩进函数体；参数默认值（thunk）与嵌套函数闭包捕获 | [docs/grammar/def.md](../docs/grammar/def.md) | `test/def_test.cpp`（`[def]`）+ `test/closure_test.cpp`（`[closure]`）+ `test/func_test.cpp`（`[func]`） |
| `control/` | 控制流语句：条件控制 `if` / `elif` / `else`（[if.md](../docs/grammar/if.md)）、循环与块区域 `while` / `for` / `block` / `~>` / `break` / `continue`（[loop.md](../docs/grammar/loop.md)）；后续 `match` 同目录 | [docs/grammar/if.md](../docs/grammar/if.md) / [loop.md](../docs/grammar/loop.md) | `test/control_test.cpp`（`[control]`）+ `test/loop_test.cpp`（`[loop]`）+ `test/exp_lowering_test.cpp`（`[ExpLowering][if]` / `[ExpLowering][loop]`） |
| `return/` | 返回语句 `return`：带值 / 裸 return（None）/ 落空返回；分支与循环体内返回、return 之后的死代码 | [docs/grammar/return.md](../docs/grammar/return.md) | `test/return_test.cpp`（`[return]`）+ `test/def_test.cpp` 的 `[return]` 段 + `test/call_test.cpp` 的返回约束校验用例 |
| `enum/` | enum 定义语句 `enum`：`enumBlock` 专用块（**只能**写枚举项）/ 多条 enum / 嵌套在 `def` 体内 | [docs/grammar/enum.md](../docs/grammar/enum.md) | `test/enum_test.cpp`（`[enum]`）+ `test/block_category_test.cpp`（`[BlockCategory]`） |
| `interface/` | interface 定义语句 `interface`：`interfaceBlock` 专用块（**只能**写 `iVar` / `iFunc`）/ 属性成员 `let` / `const` / 方法成员 `def 名 (参数) -> 返回`（**无类型特化参数、无参数默认值、无尾逗号、无函数体**）/ 嵌套在 `def` 体内 | [docs/grammar/interface.md](../docs/grammar/interface.md) | `test/interface_test.cpp`（`[interface]`）+ `test/block_category_test.cpp`（`[BlockCategory]`） |
| `decorator/` | 装饰器 `@` + 表达式：单层 / 多层叠加（求值外→内、应用内→外）/ 带实参的装饰器 / 装饰 `def`、`enum`、`interface`；装饰器后必须有定义（`tailable = false`） | [docs/grammar/decorator.md](../docs/grammar/decorator.md) | `test/decorator_test.cpp`（`[decorator]`） |
| `class/` | 类定义 `class` + `classBlock` 专用块：实例成员（`let` / `const` / 实例方法）/ 类方法 `@classmethod` / 运算符实现 `@op(Operator.<名>)`（`+` / `-` / `<` 等经 `__op_table` 分派）/ **`super(type, …)` 调用指定 mixin 的 `__init__`** / `mixin(...)` 基类列表 / 嵌套 `enum`、`interface`、`class` / 未定义 `__init__` | [docs/grammar/class.md](../docs/grammar/class.md) | `test/class_test.cpp`（`[class]`）+ `test/class_runtime_test.cpp`（`[class-runtime]`） |
| `op/` | 运算符实现装饰器 `@op(Operator.<名>)`：二元 `Add` / 一元 `Neg` / `Compare`（六比较符统一实现）与 `+` / `-` / `<` / `<=` 的 `__op_table` 分派 | [docs/grammar/class.md](../docs/grammar/class.md) §6.3 | `test/class_runtime_test.cpp`（`[class-runtime]` 的 `ClassRuntime.JitOpDemo`） |

## `op/` 的目录结构

```
op/
  package.yaml             # name: op_demo（本包名）
  demo_op.biu              # class Number：Add / Neg / Compare + 四条使用语句
```

- `@op(Operator.<名>)` 把类体中的 `def` 声明为**运算符实现**（[docs/grammar/class.md](../docs/grammar/class.md) §6.3）：
  `op` 是 builtin 导出的**函数对象**，编译器在装饰器位置识别后从运行期装饰链摘除、按实参在编译期
  定位 `__op_table` 槽位，生成端再经 `biu_op_impl_add` 登记三元组。
- `demo_op.biu` 覆盖三种形态：**二元**（`Operator.Add`，arity 2）、**一元**（`Operator.Neg`，arity 1、
  右槽为 `None`）、**比较**（`Operator.Compare`，六比较符共用）；四条使用语句分别验证
  `a + a`（返回承载侧）、`-a`、`a < a`（符号 0 → `False`）与 `a <= a`（符号 0 → `True`）。
  每个实现至少有一个参数约束是 `Self`——这是 `__op_table` 匹配承载侧的必备条件。
- 示例只依赖 `builtin`，**自包含**：既可 `biu build`，也可经 MLIR JIT 真实执行。
- 测试以示例本身为 oracle：`test/class_runtime_test.cpp` 的 `ClassRuntime.JitOpDemo` 读取该文件、
  JIT 执行并断言 `__op_table` 的三个槽位、`Self` 约束与分派结果。非法形态（类体外使用、arity 不符、
  无 `Self` 约束、`@op(Operator.LT)` 等）属编译期错误，用例在 `test/class_test.cpp` 的
  `Class.OpDecoratorRejects`。

## `enum/` 的目录结构

```
enum/
  package.yaml             # name: enum_demo（本包名）
  demo_enum.biu            # enum Color / enum Size / def host 体内的嵌套 enum Inner
```

- `enum` 是**语句层**语法，且自带一个**专用 block** `enumBlock`（[docs/grammar/enum.md](../docs/grammar/enum.md) §1）：
  块内**只能**写枚举项（`enumBlock` 不配置 expression 规则 → 其它语句一律 `block parse failed.`），
  因此示例里不会出现 `let` / `if` / 表达式等写法。
- `demo_enum.biu` 覆盖三种形态：**多条 enum 各自成组**（`category=1` + `tail`，与相邻 `def` 不合并）、
  **嵌套在 `def` 体内**（enum 名是该函数的局部 `const` 变量，落栈帧）、以及枚举项的多寡。
- **源码层写不出「空 enum 体」**（缩进块至少要有一条语句，而唯一可用语句是 `enumItem`）——
  这是文法的直接后果，已记入规格的非目标（`enum.md` §6）；运行期原语 `biu_enum_new` 本身容忍
  0 项符号表，由 `test/enum_test.cpp` 的 `Enum.RuntimeEmptySymbolTable` 直接驱动原语覆盖。
- 示例只依赖 `builtin`，**自包含**，可经 MLIR JIT 真实执行：JIT 用例见
  `test/enum_test.cpp`（`Enum.JitModuleLevel` / `Enum.TypeRelations` / `Enum.JitNestedInDef`）。

## `import/` 的目录结构

```
import/
  package.yaml                 # name: import_demo（本包名）
  demo_import_mod.biu          # import builtin
  demo_import_mod_alias.biu    # import builtin as B
  demo_import_var.biu          # from builtin import Int
  demo_import_var_alias.biu    # from builtin import Int as MyInt
  demo_all.biu                 # 四种形式各一条（+ pass）
  sub_module.biu               # import builtin（供 demo_root 依赖）
  demo_root.biu                # import ROOT.sub_module / from ROOT.sub_module import builtin
  demo_libs.biu                # import LIBS.grammarlib.mod
  demo_cross_pkg.biu           # import LIBS.grammarlib.mod as A / import LIBS.other_lib.mod as B
  libs/grammarlib/package.yaml # name: grammarlib（依赖库根 = import/libs）
  libs/grammarlib/mod.biu      # pass（只作为依赖目标，无实际内容）
  libs/other_lib/package.yaml  # name: other_lib（第二个依赖包，与 grammarlib 有同名 module）
  libs/other_lib/mod.biu       # pass（同上）
```

- 仅依赖 `builtin` 的示例（`demo_import_*` / `demo_all` / `sub_module`）是**自包含**的，
  可经 MLIR JIT 真实执行（`test/import_test.cpp` 的 JIT 用例）。
- `demo_root.biu` / `demo_libs.biu` 覆盖 `ROOT` / `LIBS` 头与依赖编译链（`ModuleResolver`）。
- `demo_cross_pkg.biu` 覆盖**跨 package 同名 module**：`grammarlib.mod` 与 `other_lib.mod`
  叶段同名，规范 module 名（含 package 首段）不同 → 符号名与 `moduleCache` 条目互不共享
  （`docs/module.md` §5.4、`test/import_test.cpp` 的 `Import.CrossPackageSymbols`）。

## `exp/` 的目录结构

```
exp/
  package.yaml             # name: exp_demo（本包名）
  demo_int.biu             # 1                                    （峰值 1）
  demo_nested.biu          # 1 + 2 * 3                            （峰值 3，右子树先算）
  demo_group.biu           # (1 + 2) * (3 - 4)                    （括号透传，子树峰值复用）
  demo_compare.biu         # 1 < 2                                （走比较协议 biu_compare）
  demo_var_member.biu      # import builtin / builtin.Int         （Var 取值 + Member 读成员；唯一保留 import 的示例）
  demo_builtin_default.biu # True and False                       （builtin 变量默认可见，无需 import；最小示例）
  demo_stmts.biu           # 1 / 2 / 1 + 2 / pass                 （多语句复用槽位，帧容量取峰值）
  demo_self.biu            # Self                                  （当前类型 → 不带名字的 TypeVar）
  demo_func_type.biu       # {Int -> Int}                             （函数类型表达式）
  demo_func_call.biu       # Int()                                 （调用：class → 实例化）
  demo_type_spec.biu       # Int{}                                 （类型特化）
  demo_is.biu              # Int() is Int                          （→ builtin.Bool.True）
  demo_logic.biu           # True and False / True xor True / False or True （逻辑三符）
  demo_bigint.biu          # 123456789012345678901234567890        （大整数字面量，十进制慢路径）
  demo_let.biu             # let a: Any = 1 / let b: Int / let c: Any = True  （变量定义三种写法）
  demo_const.biu           # const k: Int = 42                      （const：只读 + 必须初始化）
  demo_ref.biu             # let r: Any = ref(getter, setter) / const c: Any = ref(r) / let n: Any = 42 （ref 表达式组件）
  demo_assign.biu          # let x: Any = 1 / x = 2 / const k: Any = 3 / x = k  （赋值语句：变量通路）
```

- `demo_ref.biu` 是 **ref 表达式组件**（`refExp`，[docs/grammar/ref.md](../docs/grammar/ref.md)）的示例：
  2 参数形式构造 `biu_ref`（getter + setter）、1 参数形式**保持 ref 结构**（内层按 keep-ref 求值，
  非 ref 则运行期报错）、`let n: Any = 42` 覆盖初始化槽的 `commonExp` 回退分支。它的 `getter` / `setter`
  是外部注入的 0 参数 mock（语言层还写不出函数定义），由 `test/exp_lowering_test.cpp` 的
  `ExpLowering.MlirRefExamples` 夹具注入模块 closure 后再 JIT 执行，因此与其他示例的
  「完全自包含」略有不同（它也是**唯一**一个不能单独过 `biu build` 的 exp 示例）。
- `demo_let.biu` / `demo_const.biu` 是**变量定义语句**（`let` / `const`）的示例：
  变量名在当前控制流级词法作用域内不重复、**类型约束必写**（不约束就显式写 `Any`）、
  `const` 必须初始化且此后只读、`let` 无初始化时取 `builtin.None`
  （[docs/grammar/var.md](../docs/grammar/var.md)）。
- `demo_assign.biu` 是**赋值语句**（`assignStmt`，[docs/grammar/assign.md](../docs/grammar/assign.md)）的示例：
  `let x: Any = 1` 之后 `x = 2` / `x = k` 都是「变量目标」通路（按槽号直写模块 closure 的 `var_desc`，
  不追加变量）；`const k: Any = 3` 只作为**被读**的右值出现——给它赋值是编译期错误，故示例里不写。
  赋值语句另两条通路（成员写 `biu_set`、经 ref 的 setter）需要外部注入的成员 / 函数对象，
  由 `test/exp_lowering_test.cpp` 的 `[ExpLowering][assign]` 用例覆盖。
- 全部示例**自包含**，可经 MLIR JIT 真实执行；`test/exp_lowering_test.cpp`
  既断言生成的 MLIR 结构（帧容量 = `BIU_FRAME_VAR_BASE` + 槽位峰值、`biu_frame_push` /
  `read` / `pop` 的槽位序列、`biu_op_symbol_at` 的运算符位置常量），也断言执行后 `ctx->error`
  与 `ctx->callerFrame` 复原（栈帧纪律）。
- **builtin 导出变量默认可见**（[docs/grammar/exp.md](../docs/grammar/exp.md) §9.8）：除
  `demo_var_member`（它演示的正是「导入的模块按名绑定为模块变量」+ 成员读取）之外，示例
  都直接写 `Int` / `True` / `False`，不需要 `import builtin`。
- `builtin.Int` 尚未生成 `__op_table`（算术属后续轮次），故 `1 + 2` 这类示例**结构正确、
  运行期置错**；运算符分派链路本身由 `ExpLowering.JitOperatorDispatch` 用手建
  `__op_table[Add]` 的测试类验证（示例程序不背这个语义）。
- `demo_logic` 的 `and` / `or` **短路**：生成的 MLIR 里右操作数在 `scf.if` 的区域内，因此
  消费方（JIT 管线）要先 `convert-scf-to-cf` 再转 LLVM 方言（`test/exp_lowering_test.cpp`
  已按此装配；见 `docs/compile.md` §3）。
- `demo_bigint` 的字面量超出 i64 → 走 `biu_int_from_decimal`（`mpn` 逐位累加，任意精度）；
  十进制**输出**仍留空。
- `demo_func_call` / `demo_type_spec` / `demo_is` / `demo_logic` / `demo_bigint` 只依赖 `builtin`，求值链路完整
  （`biu_invoke` / `biu_type_spec` / `biu_bool_*` / `biu_int_from_decimal`，见 `docs/grammar/exp.md` §9.3 / §9.5）；它们的
  **结果对象**由 `test/exp_lowering_test.cpp` 的 `cap(...)` 夹具（把子表达式作为实参传给 mock
  函数后在 C 侧断言）验证；变量定义 / 赋值 / 条件控制均已落地（`demo_let` / `demo_const` / `demo_ref` / `demo_assign` / `control/demo_if`）。

## `control/` 的目录结构

```
control/
  package.yaml             # name: control_demo（本包名）
  demo_if.biu              # let x: Any = 0 / if True: x = 1 / elif False: x = 2 / else: x = 3
  demo_while.biu           # let n: Any = 0 / while True: n = 1; break
  demo_block.biu           # let x: Any = 0 / ~> L block: x = 1; break L; x = 2（死代码）
```

- 控制流语句**单独成目录**（不放 `exp/`）：它们是**语句层**语法（`commonBlock` 的语句规则 +
  BlockCategory 分组 + `$IR/if` / `$IR/loop` 降级），与 `exp/` 的表达式语句不是一类；
  `while` / `for` / `block` / `~>` / `break` / `continue` 的示例已放进本目录，后续 `match` 同样放这里。
- `demo_if.biu` 的包名是 `control_demo`（与 `exp/` 的 `exp_demo` 不同），因此规范 module 名是
  `control_demo.demo_if`——测试里的符号名 / `$IR` 模块名随之改变。
- `demo_if.biu` 是**条件控制语句**（`if` / `elif` / `else`，[docs/grammar/if.md](../docs/grammar/if.md)）的示例：
  三支链被 BlockCategory 阶段打包成一个分组 block、再组装成 `$IR/if`，代码生成是**语句级 CFG**
  （`cf.cond_br`，条件 `biu_bool_test` 严格真值化，非 `Bool` → 运行时报错且不进任何分支）；
  `True` 命中第一支，JIT 后 `x == 1`。分支体内的 `x = 1` 是**闭包变量写**（`x` 定义在文件根、落模块
  closure）；分支体内的 `let` 则落本函数栈帧、体外不可见（`[ExpLowering][if]` 的 `JitIfBodyVar` 覆盖）。
- `demo_while.biu` / `demo_block.biu` 是**循环 / 块区域语句**（[docs/grammar/loop.md](../docs/grammar/loop.md)）的示例：
  都是自包含的（只依赖 `builtin` 导出变量与 `let` / 赋值），可被 JIT 直接执行。
  `demo_block.biu` 里 `break L` 之后的 `x = 2` 是死代码——生成期照常降级，函数收尾时随不可达块剪除。
- **`for` 没有示例**：它的迭代对象需要 `builtin.Iterable` / `builtin.Iterator` 的实现者，而语言还没有
  类 / 接口的定义语法，自定义迭代器只能由宿主构造（[docs/grammar/iter.md](../docs/grammar/iter.md) §1.1）。
  `for` 的端到端用例因此放在 `[ExpLowering][loop]`，用测试夹具注入的 mock 迭代器完成。

