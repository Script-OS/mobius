# Tasks

## 1. 运行时成员读取 ABI

- [x] 1.1 在 `src/biu_rt/debug.h/.c` 增加 `biu_debug_var_value_ptr`、`biu_debug_member_supported`、`biu_debug_member_count`、`biu_debug_member_name`、`biu_debug_member_type`、`biu_debug_member_value`；实现用户 class 实例到合并成员索引表的解析、字段过滤（排除方法和隐式空 `__init__`，保留 `None` 字段）及成员文本格式化。验证编译通过，且读取路径不分配 GC、不改变 `ctx->exception`。
- [x] 1.2 在 `test/debug_inspection_test.cpp` 增加运行时成员测试，覆盖字段、mixin/继承合并、`None` 字段、函数值字段、方法/隐式 `__init__` 排除、非实例值、越界索引、原始值指针、无 GC 分配和异常保持；运行 `ctest --test-dir build -R DebugInspection --output-on-failure` 通过。
- [x] 1.3 更新 `docs/runtime/debug.md`，说明新增 ABI、数据成员判定、类型/值格式化、继承合并和无副作用约束；对照 `debug.h` 与测试确认文档一致。

## 2. LLDB 插件命令与集成测试

- [x] 2.1 扩展 `tools/lldb/biu_lldb.py` 的变量解析，取得基变量 `var_desc` 与原始值指针；注册 `biu members <name>`，并让 `biu print <name>` 支持一级 `基变量.成员` 路径。验证 `lldb-20` 批处理中 `help biu`、字段列表、按名读取、成员缺失、非实例和多级路径错误均符合预期。
- [x] 2.2 扩展 `test/lldb_plugin_test.py`：在临时 `.biu` class 实例上断言 `biu members p`、`biu print p.x`、继承/mixin 字段、`None` 字段、方法不出现、函数值字段、非实例/缺失成员/多级路径错误，并回归 `biu vars`、`biu frames`、`biu print p`；运行 CTest `lldb_plugin_test` 通过。
- [x] 2.3 更新 `tools/lldb/README.md`、`docs/debugging.md` 和 `docs/roadmap.md` 的成员命令、输出格式、限制与阶段状态；按文档命令在 `lldb-20` 中验证字段读取和错误路径。

## 3. 集成验证

- [x] 3.1 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler -j2 && ctest --test-dir build --output-on-failure`，确认编译器、运行时、现有测试和 LLDB 集成测试全部通过。
- [x] 3.2 执行 `openspec validate "add-lldb-member-inspection" --type change --strict`，确认 artifacts、任务计数和文档一致。
- [x] 3.3 手工 smoke：构建带字段和方法的 class 实例，在 LLDB 中验证 `biu members`、`biu print p.x`、错误路径及默认构建；更新 `docs/PROJECT_OVERVIEW.md` 的测试计数和受影响源文件行数，并用 `ctest -N` / `wc -l` 校验。

## Workflow follow-up

- 本 change 建立在已实现的 `add-lldb-variable-inspection` 调试 ABI 与插件上；归档前确认前序 change 的状态和顺序。
