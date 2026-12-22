# Tasks

## 1. `self` 关键字与函数对象接收者

- [x] 1.1 将 `self` 加入保留关键字和公共表达式词法/解析规则，新增与 `Self` 区分的值原子；在模块初始化、类声明表达式等没有用户 `def` 函数体的生成上下文拒绝 `self`。验证：`test/parser_test.cpp`、`test/tokenizer_test.cpp`、`test/class_test.cpp` 新增/调整用例，覆盖 `self` 不能作为参数、局部变量、成员名或具名实参，模块级 `self` 和 `self = ...` 编译失败，且 `Self` 类型占位符仍可解析。
- [x] 1.2 增加读取当前函数对象自身 `self` 槽的运行期原语并降低 `self` 表达式：实例方法与 `__init__` 返回当前实例，`@classmethod`、`@op` 实现、普通函数和嵌套函数返回 `None`；不得使用类 `Self` 上下文或外层实例闭包。验证：`test/class_runtime_test.cpp`、`test/jit_run_test.cpp` 新增真实执行用例，覆盖方法字段访问、`__init__`、类方法、`@op`、普通函数、嵌套函数，并确认函数参数清单和接口签名未增加隐式参数。
- [x] 1.3 更新 `docs/grammar/exp.md`、`docs/grammar/class.md`、`docs/grammar/def.md`、语言参考的词法/表达式/函数/类/关键字章节及 `language-reference/src/appendix/feature-status.md` 中 `self` 不是隐式参数的限制，并更新“有状态自定义迭代器”条目中把缺隐式 `self` 当作受阻原因的说明。验证：相关 `biu` 示例用当前编译器通过，文档中旧的“方法没有隐式 self 形参”表述消失。

## 2. 类体 `pass` 与空类

- [x] 2.1 在类体专用 block 规则中接受 `pass`，并在类成员抽取、mixin 首条检查、装饰器分组和成员索引生成中将其作为无操作忽略；仍拒绝普通表达式语句，完全无语句的类体仍解析失败。验证：`test/class_test.cpp` 增加 `class C: pass`、成员间 `pass`、`pass` 位于 `mixin` 前及真正空类体解析失败测试，`test/class_runtime_test.cpp` 验证实例化和既有成员行为不变。
- [x] 2.2 更新 `docs/grammar/class.md`、语言参考类章节及 `language-reference/src/appendix/feature-status.md` 中“空类体没有受支持写法”的限制。验证：类示例用 `biu run` 执行成功，文档中相关限制改为“空类用 `pass` 表示”。

## 3. `await` 右操作数解析

- [x] 3.1 扩展表达式解析器的二元右操作数路径，使其接受 `await` 前缀并保持 `await` 的低优先级关联：`a + await b` 解析为 `a + (await b)`，`await a + b` 仍为 `await (a + b)`；不改变 `not`/`-`/`~` 的前缀嵌套限制，也不实现 await 求值。验证：`test/common_exp_test.cpp` 增加两种分组和“继续因 await 未实现而编译失败”的解析/AST 用例，现有前缀嵌套拒绝用例保持通过。
- [x] 3.2 更新 `docs/grammar/exp.md`、语言参考表达式章节及 `language-reference/src/appendix/feature-status.md` 中 `a + await b` 不能解析的限制。验证：文档中旧限制消失，语言参考仍明确 await 求值未实现。

## 4. `Bool` 的 `not` 特判

- [x] 4.1 在运行期逻辑非分派路径中为 `builtin.Bool.True` / `False` 增加特判，直接返回相反布尔符号；不修改 Bool 的类成员/运算符表，其他值的 `not` 和用户类 `LogicNot` 行为保持不变。验证：`test/ops_test.cpp`、`test/builtin_test.cpp`、`test/jit_run_test.cpp` 覆盖 `not True`、`not False`、`not (value is T)`、用户类 `LogicNot` 以及 `not 1` 仍失败。
- [x] 4.2 更新 `docs/builtin.md`、`docs/grammar/exp.md`、语言参考内建类型/表达式章节及 `language-reference/src/appendix/feature-status.md` 中 `not True` 失败的说明，同时保留 Bool 比较和 Hash 仍受限的说明。验证：文档中旧错误示例替换为 Bool `not` 的成功语义，Bool 比较限制仍可检索到。

## 5. 枚举项访问

- [x] 5.1 在按名成员读取路径中增加枚举对象分支：查找枚举符号表中的同名项并返回符号；保留 `__name` / `__symbols` 优先路径；未知项和 `E.A = ...` 写入仍置运行期异常。验证：`test/enum_test.cpp`、`test/ops_test.cpp`、`test/jit_run_test.cpp` 覆盖用户枚举、`Bool.True`/`Operator.Add`、元字段、未知项和写入失败。
- [x] 5.2 更新 `docs/grammar/enum.md`、`docs/builtin.md`、语言参考接口与枚举/内建类型章节及 `language-reference/src/appendix/feature-status.md` 中枚举项不能点访问的限制。验证：枚举项访问示例可编译运行，文档不再声明 `E.A` 不支持。

## 6. 成员访问的 `ref`

- [x] 6.1 增加运行期成员引用构造：创建普通 `biu_ref`，其 getter 读取成员、setter 调用既有成员写入路径；getter/setter 使用闭包保存目标对象和成员名，构建过程遵守 pin/GC 生命周期。验证：`test/ops_test.cpp`、`test/exp_lowering_test.cpp` 覆盖 getter 当前值、可写成员更新、const/类型约束/接口只读拒绝和 GC 后仍可读取。
- [x] 6.2 在 `refExp` 的单参数成员形态中接入新的成员引用构造：目标对象表达式只求值一次，并保持 `ref` 只在既有表达式位置有效；不新增解引用语法或嵌套 ref 支持。验证：`test/ref_test.cpp`、`test/exp_lowering_test.cpp` 验证 `ref(a.b)` 的 IR 形状、目标单次求值和 JIT 行为，既有变量/引用/括号/调用形态回归通过。
- [x] 6.3 更新 `docs/grammar/ref.md`、语言参考表达式章节及 `language-reference/src/appendix/feature-status.md` 中成员访问不能保持 ref 的限制，保留嵌套 ref 等其他限制说明。验证：文档示例验证通过，成员 ref 限制条目删除且嵌套 ref 限制仍在。

## 7. 模块公开名与包根实现文件

- [x] 7.1 将模块公开名改为从模块根 scope 收集所有非 `_` 开头的声明和导入绑定，保留下划线名字的非公开判定；同步 `CompileContext.publics`/编译管理器对目标公开名的读取。验证：`test/import_test.cpp`、`test/compile_manager_test.cpp` 覆盖模块级 `let`/`def`/`class`/`interface`/`enum` 及导入绑定均可被导入、`_` 前缀失败和无实现 module 空表。
- [x] 7.2 在 `ModuleResolver` 的 ROOT/LIBS 包根解析中支持可选实现文件 `<package name>.biu`；扩展 CLI/LSP 入口解析，使含 `package.yaml` 的目录使用该文件，非 package 目录仍使用 `<dir>/<dir>.biu`，并规范化直接传入的包根实现文件路径。验证：`test/package_test.cpp`、`test/cli_test.cpp` 覆盖包名与目录名不同、目录/文件入口、无实现失败、普通目录 module 和包目录默认输出名。
- [x] 7.3 将包根源文件接入依赖登记、`$IR/import_pkg`/代码生成和导入链根初始化；`biu_import` 在包根有实现时传入 init，无实现时继续传 NULL，并验证 moduleCache 不重复执行。验证：`test/import_test.cpp`、`test/compile_manager_test.cpp`、`test/module_cache_test.cpp`、`test/jit_run_test.cpp` 覆盖包根公开名导入、初始化先于子 module、重复导入、缓存命中和无实现包根。
- [x] 7.4 更新 `docs/module.md`、`docs/grammar/import.md`、`docs/compile.md`、`docs/cli.md`、语言参考模块与包章节及 `language-reference/src/appendix/feature-status.md` 中公开名只来自导入、包根无实现文件/非入口的限制。验证：文档示例验证通过，公开名规则和包根实现文件约定与实现一致。

## 8. 表达式级异常检查

- [x] 8.1 在 `IrGenState` 和表达式降低器中建立异常检查目标/landing-pad 机制，增加可复用的 guard helper，并在一个代表性运行期调用或运算后生成待处理异常检查和分支；保持表达式栈/帧槽契约和代码生成可达块收尾。验证：`test/exp_lowering_test.cpp` 检查 guard 的 `biu_exception_pending` 调用、分支目标和无主路径可达性，既有 finally/异常结构测试通过。
- [x] 8.2 将 guard 覆盖所有可能产生异常的表达式节点和运行期操作，包括 callee/实参求值、成员/下标、运算符、短路条件、默认值 thunk、类预填充和模块初始化；每个可能失败操作返回后、任何后续求值或副作用前必须检查，失败后不得继续实参/子表达式。验证：`test/exp_lowering_test.cpp`、`test/mlir_gen_test.cpp`、`test/jit_run_test.cpp` 增加失败点后的副作用示例（如 `mark(1) + mark(fail()) + mark(2)` 只保留 `mark(1)`）、callee/实参失败、条件和无 try 函数立即退出用例。
- [x] 8.3 修正 try/except/finally、嵌套 try、循环清理和 except 类型表达式的异常目标：try 体进入当前 dispatch，except 类型表达式失败进入后续 except/finally，except 体进入外层处理器，finally 体进入外层目标，失败分支必须执行经过的清理链并保持 finally 保存/恢复。验证：`test/exception_test.cpp`、`test/jit_run_test.cpp`、`test/mlir_gen_test.cpp` 覆盖表达式失败、无匹配、新异常、finally 内新异常、嵌套 finally、return/break/continue 和入口兜底回归。
- [x] 8.4 更新 `docs/grammar/exception.md`、`docs/runtime/exception.md`、语言参考错误处理章节及 `language-reference/src/appendix/feature-status.md` 中“按语句边界检查、表达式失败可能有后续副作用”的限制。验证：文档不再将语句边界描述为唯一检查点，相关失败副作用示例重新验证通过。

## 9. 接口成员写入上下文

- [x] 9.1 在运行期引入透明的接口视图：从现有 `biu_iface`/vtable 能力构造视图，并让类型检查、`is`、读取、方法调用、运算符和常用运行期入口按底层数据解释视图；保留视图对接口成员标记的查询能力，并验证 GC/缓存生命周期。验证：`test/type_sys_test.cpp`、`test/ops_test.cpp`、`test/gc_test.cpp` 增加接口视图的类型判定、成员读取、方法调用、运算符和两轮 GC 用例。
- [x] 9.2 在变量/常量定义、赋值、成员写入、参数装配、返回值检查和类成员初始化等约束点统一附加/移除接口视图：接口约束上下文保留接口类型，非接口上下文读取底层数据；接口字段传播也必须走同一路径。验证：`test/interface_test.cpp`、`test/type_sys_test.cpp`、`test/jit_run_test.cpp` 覆盖接口变量、参数、字段和返回值的视图传播。
- [x] 9.3 在按名和按索引成员写入路径执行接口 `let` / `const` 检查：接口 `const` 成员在修改数据前拒绝，接口 `let` 成员继续受具体类和类型约束限制，直接以具体类访问仍按类规则。验证：`test/interface_test.cpp`、`test/ops_test.cpp`、`test/jit_run_test.cpp` 覆盖接口只读与可写成员、具体类只读覆盖、不同接口上下文和对象不被修改。
- [x] 9.4 更新 `docs/grammar/interface.md`、`docs/type_sys.md`、语言参考接口/类型章节及 `language-reference/src/appendix/feature-status.md` 中接口可读写标记缺少运行期检查的限制。验证：接口写入示例和限制说明同步更新，接口方法签名/内建迭代协议的既有回归通过。

## 10. 泛型类型参数的声明作用域

- [x] 10.1 增加命名 type_var 创建和函数/类特化环境解析原语；扩展参数约束装配和 `biu_func_param`，使函数类型参数和类类型参数能按“函数特化 → 外层类特化”的层次解析，同时保持 `Self` 和既有类型参数默认值/尾部省略语义。验证：`test/type_sys_test.cpp` 增加命名 type_var、嵌套占位符和环境消去用例，既有类型特化测试全部通过。
- [x] 10.2 在 `def` / `class` 声明作用域绑定类型参数名，支持值参数约束、返回约束、类成员约束及函数/类体内读取实际类型值；类型参数名为只读，未特化定义中保存占位符，特化调用/实例化时解析实际类型。验证：`test/def_test.cpp`、`test/class_test.cpp`、`test/jit_run_test.cpp` 覆盖 `def same{T: Any}(x: T) -> T`、函数体返回 `T`、类字段 `let value: T`、类型参数只读和默认值回归。
- [x] 10.3 扩展泛型类的方法、`@classmethod` 和 `@op` 实现的类特化环境，使类类型参数在方法参数/返回约束、方法体和方法内嵌套函数中可见；泛型函数内嵌套函数按外层函数特化捕获实际类型，不被自身空环境覆盖；类型参数解析为接口约束时按接口成员视图规则附加和检查上下文。验证：`test/class_runtime_test.cpp`、`test/def_test.cpp`、`test/jit_run_test.cpp` 增加实例方法、类方法、`@op`、嵌套函数以及泛型约束与接口只读写入组合用例。
- [x] 10.4 更新 `docs/grammar/def.md`、`docs/grammar/class.md`、`docs/type_sys.md`、语言参考函数/类/类型章节及 `language-reference/src/appendix/feature-status.md` 中类型参数不能用作声明内类型名的限制。验证：相关泛型示例编译运行通过，文档中旧的 T 未定义限制消失。

## 11. 集成验证

- [x] 11.1 重新构建编译器、运行期库和测试目标，运行完整 Catch2/JIT/CLI 测试；确认新增能力与既有异常、接口、类型特化、模块、GC 回归全部通过。验证：项目配置的完整测试命令（如 `ctest --test-dir build-release --output-on-failure`）全绿。
- [x] 11.2 重新构建语言参考，运行全部完整示例、链接检查和 Pagefind 中文搜索/结果导航；确认本次 11 组限制在实现文档与 `language-reference` 中的旧表述均已改写。验证：`npm --prefix language-reference run build`、完整示例和语言参考站点检查通过。
- [x] 11.3 运行 `openspec validate fix-feature-status-limitations --strict` 和全量 specs 校验，检查任务勾选、变更差异和临时文件清理，确认没有超出规格范围的行为改动。验证：校验通过，`git status` 只包含预期实现/测试/文档改动。

## Workflow follow-up

- 实现、全量测试和语言参考验证完成后，按项目流程审阅并归档本 change。
