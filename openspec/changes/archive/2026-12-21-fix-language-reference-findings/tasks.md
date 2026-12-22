# Tasks

## 1. 异常清理：finally 的受控保存与恢复

- [x] 1.1 在异常运行期增加 finally 专用的异常保存/恢复原语，保存异常对象与 trace、保护其 GC 存活、处理 bootstrap 标记并清空活动异常；验证：在 `test/exception_test.cpp` 增加保存/恢复、无异常、新异常、trace 保持、内部标记物化和 GC 存活测试并通过。
- [x] 1.2 改造 `src/biuc/mlir_gen.hpp` 的 `$IR/try` finally 生成：进入 finally 时保存活动异常，finally 正常结束后按“无新异常则恢复，否则保留新异常”收尾；将隐藏保存槽计入帧变量容量，并确保 finally 内新异常、return、break、continue 不被原异常阻断或恢复。验证：相关编译期/IR 测试验证 finally 入口与收尾形状、隐藏槽计数和所有退出路径。
- [x] 1.3 增加 finally 执行级回归矩阵：多语句 finally、嵌套 try/finally、finally 抛出新异常、finally 中 return/break/continue、循环内 continue/break、finally 中算术与赋值、异常入口与 trace；同时在未捕获异常/入口场景确认退出行为不变。验证：通过 `test/jit_run_test.cpp` 或等价的 JIT/CLI 测试基础设施运行所有新用例通过。
- [x] 1.4 更新 `docs/grammar/exception.md`、`docs/runtime/exception.md`、`language-reference/src/error-handling.md` 和 `language-reference/src/appendix/feature-status.md` 中关于 finally 只执行第一条语句、异常覆盖和粘性边界的说明，并更新/新增语言参考示例。验证：受影响示例用当前 `biu` 编译运行通过，搜索旧限制表述不再命中。

## 2. 定义装饰器：class、类成员与帧容量

- [x] 2.1 修正装饰器帧峰值与容量规划：让 `irDecoratedPeak` 覆盖 class 定义，让本地被装饰 class 的变量槽和 class 成员/嵌套 class 的装饰器临时槽被统计，并让 class 预填充函数统计实例成员装饰链；装饰器计数必须与实际运行期装饰列表一致（排除 `@op` 和编译器摘除的 `@classmethod` 标记）。验证：新增 planner/编译期用例和“多个装饰器、多个被装饰成员、class 装饰器、局部 class、嵌套 class”的执行用例通过。
- [x] 2.2 增加 class 定义与类成员装饰链的执行级回归用例：class 装饰器原样返回和替换返回、类成员普通装饰器、`@classmethod` 与普通装饰器的顺序组合、`Self` 上下文、类成员落点、实例不可见性和 class 装饰后的绑定只读性。验证：在 `test/decorator_test.cpp`、`test/class_runtime_test.cpp` 等现有 JIT 测试中新增用例通过。
- [x] 2.3 更新 `docs/grammar/decorator.md`、`docs/grammar/class.md`、`docs/roadmap.md` 和 `language-reference/src/functions.md`、`classes.md`、`appendix/feature-status.md` 中关于 class 装饰器/classmethod 组合和帧容量限制的说明，并补/改语言参考示例。验证：相关示例编译运行通过，文档中不再声明 `@dec class` 或 `@classmethod` 叠加普通装饰器必然运行期失败。

## 3. 类型特化：结构等价

- [x] 3.1 在 `src/biu_rt/type_sys.c/.h` 增加递归的类型特化结构等价判定（原始类型对象、层数、逐层实参数与嵌套实参递归比较），并在类型关系中让双方均为 type_spec 时使用它；保持类对象身份与原始类型扩展语义。验证：`test/type_sys_test.cpp` 新增独立求值、嵌套、不同实参、原始类型和类身份测试通过。
- [x] 3.2 增加类型特化的约束、`is` 和精确目标类型匹配集成测试，覆盖 `let l: List{Int} = List{Int}()`、不同实参拒绝、`convert` 目标匹配以及嵌套特化；审计并更新依赖旧对象身份行为的既有测试。验证：相关 `[type_sys]`、JIT 和转换测试全部通过。
- [x] 3.3 更新 `docs/type_sys.md`、`docs/grammar/def.md`/`exp.md` 中受影响的类型特化说明，以及 `language-reference/src/types.md`、`builtin-types.md`、`appendix/feature-status.md` 中的对象身份限制和示例。验证：语言参考中关于独立求值特化不匹配的旧表述消失，相关示例及类型转换示例重新验证通过。

## 4. 接口方法签名

- [x] 4.1 扩展接口运行期描述：在接口对象中增加按成员索引对齐的方法参数签名元数据，更新接口代码生成（保留并求值接口方法参数约束）、`biu_interface_new`、内建 `Iterable`/`Iterator` 接口构造、`biu_fill_composite` 对接口的复制/占位符填充及相关测试夹具。验证：接口对象形状、生成代码、内建接口和 GC/占位符填充测试通过。
- [x] 4.2 实现实例值的接口方法签名判定：检查实例方法成员为函数对象，按参数数量、按序参数名、双方无默认值、参数逆变、返回协变和实例类型解析后的 `Self` 比较；不得再用方法返回值约束直接比较函数对象。验证：`test/interface_test.cpp` 新增具体返回、`Any` 返回、参数逆变、参数名/默认值不匹配、`Self` 及类型约束场景的 JIT 测试通过。
- [x] 4.3 增加接口兼容性回归：属性接口判定不变，class/type 侧既有接口检查路径不被误改为不完整实例检查，内建 `Iterable`/`Iterator` 与 `for` 协议保持可用；补充对应 `[interface]`、`[iter]` 和类型测试。验证：上述回归测试全部通过，既有内建容器与迭代用例无回归。
- [x] 4.4 更新 `docs/grammar/interface.md`、`docs/type_sys.md` 和 `language-reference/src/interfaces-and-enums.md`、`types.md`、`builtin-types.md`、`appendix/feature-status.md` 中“只检查返回约束/参数不参与判定”的说明和示例。验证：接口示例用当前 `biu` 编译运行通过，文档中旧的接口方法限制被新的签名规则取代。

## 5. 模块公开名导入诊断

- [x] 5.1 修改 import 绑定解析：利用 `ImportEntry` 的目标源文件信息，把包根和无实现文件目录 module 的公开名表确定为空表；对 `from` 变量导入停止“找不到公开名表就跳过”的行为，有源目标缺少编译结果时报编译错误而不是静默通过。验证：`test/import_test.cpp` 新增当前包根、`ROOT`/`LIBS` 包根、无实现子目录、合法普通 module、builtin 和既有 `import` 形式测试通过，并确认编译失败时不会生成可执行产物。
- [x] 5.2 更新 `docs/grammar/import.md`、`docs/compile.md`、`language-reference/src/modules-and-packages.md` 和 `language-reference/src/appendix/feature-status.md` 中包根/目录 module 导入的已知限制，明确 `from` 包根导入现在是编译期错误而非运行期失败。验证：文档中旧“编译通过、运行期失败”的表述消失，相关模块示例验证通过。

## 6. 集成验证

- [x] 6.1 重建编译器、运行期库和测试目标，清理旧 `.biu_cache` 后运行全量编译器/JIT/CLI 测试；确认新增测试与既有测试全部通过，且没有帧容量、接口对象或异常状态相关回归。验证：项目配置的完整测试命令（如 `ctest --test-dir build-release --output-on-failure`）全绿。
- [x] 6.2 重新构建语言参考并重新运行其所有完整示例，检查 Pagefind 中文搜索和结果导航；确认之前记录的五类限制在 `docs/` 与语言参考中都已按新语义改写，且站点无断链或占位内容。验证：`npm --prefix language-reference run build` 成功，示例执行成功，页面搜索和链接检查通过。
- [x] 6.3 运行 `openspec validate fix-language-reference-findings --type change --strict`，检查变更差异、任务状态和临时文件清理情况，确认没有超出范围的对外行为改动。验证：校验通过，`git status` 只包含预期变更，全部 tracked tasks 可完成并标记。

## Workflow follow-up

- 实现与全量验证完成后，按项目流程审阅并归档本 change。
