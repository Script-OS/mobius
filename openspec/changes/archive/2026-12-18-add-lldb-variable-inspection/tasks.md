# Tasks

## 1. 运行时调试读取口

- [x] 1.1 在 `src/biu_rt` 增加只读调试状态与 C ABI：运行期记录当前 `runtime_ctx`，实现当前帧/父帧、帧 closure/定义点 closure、closure 父链与槽计数/槽读取、帧变量槽读取，以及 debug frame 槽登记函数。用 `test/debug_inspection_test.cpp`（或等价 C++ 测试）验证当前上下文、替代 closure 链、帧变量槽与无上下文路径，并确认读取不改变异常/GC 状态。
- [x] 1.2 在同一调试 ABI 中实现 `var_desc` 名称、类型和值的只读格式化：`None`、任意长度的 `builtin.Int` 十进制、带引号/转义的 `builtin.Str`、GC/字段标签归一化，以及对未专门支持类型的安全类型/地址 fallback。用 C++ 单元测试覆盖大整数、Unicode、标签位、空值、类型对象和 fallback，并验证不设置异常或分配 GC 对象。
- [x] 1.3 新增运行时调试接口文档（如 `docs/runtime/debug.md`），说明当前上下文登记、保存 callee 的 debug 槽与定义点 closure 实时解析、只读读取口和格式化约束。验证文档中的函数/生命周期与实现、测试一致。

## 2. 编译期元数据与原生构建嵌入

- [x] 2.1 新增编译期 debug metadata collector，在代码生成时记录带帧函数的符号、源码作用域树、帧变量槽位和 debug 槽位字段，并输出带版本号的 JSON；仅在 `CompileManager` 的调试开关开启时收集。用编译器 C++ 测试验证入口/依赖函数、嵌套作用域、帧槽位和默认关闭路径。
- [x] 2.2 在带帧函数的调试代码生成中为帧追加 debug 槽，调用运行时登记函数写入 callee（运行时实时解析定义点 closure），并保持默认构建的帧布局、生成代码和运行行为不变。用生成的 MLIR/原生测试和现有 DebugInfo 测试验证开关隔离及槽位/调用存在性。
- [x] 2.3 将每模块 metadata 经由 `CompileResult` / `NativeModule` 传递，链接阶段聚合为单一版本化 JSON 并生成为可执行文件内的 `biu_debug_metadata` 字符串符号；默认构建不产生该符号。用 `biu build -g` 的 ELF/符号检查和默认构建对照验证。
- [x] 2.4 更新 `docs/compile.md` §11 的调试 metadata/额外 debug 槽（保存 callee）说明，以及原生链接和构建产物说明；验证文档与对应的 C++/CLI 测试一致。

## 3. LLDB Python 插件与集成测试

- [x] 3.1 新增 `tools/lldb/biu_lldb.py`，注册 `biu` 命令容器及 `vars`、`print`、`frames` 子命令，读取并校验 `biu_debug_metadata`，完成版本/错误处理和选中 Mobius 帧到运行时帧的映射。用 `lldb-20` 批处理验证插件加载、命令帮助及无 metadata/非 Mobius 帧错误路径。
- [x] 3.2 实现 `biu vars`、`biu print <name>`、`biu frames` 的实际行为：激活帧作用域名、closure 链、同名声遮蔽、外层所选帧、基础值/类型输出和运行期错误处理。用 `lldb-20` 对调试构建程序验证局部/参数/嵌套作用域、闭包/模块变量、外层帧和不存在名字。
- [x] 3.3 增加 Python LLDB 集成测试（如 `test/lldb_plugin_test.py`）和 CMake 测试注册：发现 `lldb`/`lldb-20`，构建临时 `.biu` 程序、设置 `.biu` 断点并断言三个命令输出以及默认构建/无 metadata 错误路径；LLDB 不可用时按构建配置跳过。验证 CTest 中对应测试通过。
- [x] 3.4 更新 `docs/debugging.md` 的阶段 2 状态/插件加载和使用说明、`tools/lldb/README.md` 以及 `docs/roadmap.md` 调试器条目；验证文档命令可在当前环境执行。

## 4. 集成验证

- [x] 4.1 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler -j2 && ctest --test-dir build --output-on-failure`，确认编译器、运行时、现有测试和新增 LLDB 集成测试通过。
- [x] 4.2 执行 `openspec validate "add-lldb-variable-inspection" --type change --strict`，确认 artifacts 全部完成、任务计数与文档一致。
- [x] 4.3 手工 smoke：用 `biu build -g` 构建临时程序，在 LLDB 中设置 `.biu` 断点，执行 `biu vars`、`biu print <name>`、`biu frames`，选择一层外层 Mobius 帧再次读取变量；确认默认构建命令给出清晰错误。更新 `docs/PROJECT_OVERVIEW.md` 的测试计数和受影响源文件行数，并用 `ctest -N` / `wc -l` 校验数字。

## Workflow follow-up

- 阶段 2 通过评审和实现验证后，再单独为阶段 3（完整调试体验）创建 OpenSpec change。
- 不要在本 change 中引入原生 `frame variable`、表达式求值、DAP/IDE 调试或 `biu run` 的 JIT 调试。
