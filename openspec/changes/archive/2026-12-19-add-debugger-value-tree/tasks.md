# Tasks

## 1. Runtime generic value-child ABI

- [x] 1.1 在 `src/biu_rt/debug.h/.c` 增加 `biu_debug_value_has_children`、`biu_debug_value_child_count`、`child_name`、`child_type`、`child_value`、`child_value_ptr` 只读接口；复用现有 user class 数据成员路径，并接入 List / Dict / Set / Str / 内建 Iterator 的稳定顺序子值。验证 `cmake --build build --target unit_test compiler -j2` 通过且现有 `DebugInspection.*` 用例不回归。
- [x] 1.2 在上述通用接口接入函数对象、closure、class 对象和 type_spec 子值（closure/self、捕获绑定/parent、mixin、raw/type args），并让类型/值显示递归保留类型特化实参、类型深度/循环安全回退；验证继续通过编译且现有类型显示与成员读取用例不回归。
- [x] 1.3 扩展 `test/debug_inspection_test.cpp`，覆盖 `biu_debug_value_has_children`/child API 的 List、Dict 插入顺序与 key/value、Set、Str Unicode 字符、迭代器状态、空/畸形/越界值、嵌套展开、异常保持与 GC 堆用量不增长；运行 `ctest --test-dir build -R '^DebugInspection\.' --output-on-failure` 通过。
- [x] 1.4 扩展 `test/debug_inspection_test.cpp`，覆盖函数对象 closure/self、closure 捕获绑定与 parent、class mixin、type_spec raw/type args，以及类型特化实参显示、嵌套实参、畸形/过深/循环类型的有限降级；运行 `ctest --test-dir build -R '^DebugInspection\.' --output-on-failure` 通过。
- [x] 1.5 更新 `docs/runtime/debug.md` 的新 ABI 表、值种类/子值顺序、合成子值与 `has_children` 语义、类型显示约定；对照 `debug.h` 与新增测试核对文档一致性。

## 2. Plugin value tree and commands

- [x] 2.1 让 `tools/lldb/biu_lldb.py` 的 `variablesReference` 判定与 `debug_children` 改用通用子值 API，保留 stop 引用生命周期、合成叶节点值为 0、以及 `biu members` / `biu print p.x` 的 class-only member ABI 路径；验证现有 `lldb_plugin_test` 与插件导入通过。
- [x] 2.2 扩展 `test/lldb_plugin_test.py`：覆盖服务值树的 List/Dict/Set、Str、迭代器、函数/closure、class/type_spec、嵌套展开、顺序/类型文本、同一 stop 重复展开和 continue 后旧引用失效；运行 `ctest --test-dir build -R '^lldb_plugin_test$' --output-on-failure` 通过。
- [x] 2.3 在 `test/lldb_plugin_test.py` 增加命令回归：泛型类型特化值的 `type` 文本包含实参、`biu vars`/`biu print`/`biu members` 的变量集合、类成员范围、遮蔽和错误文本保持；运行 CTest `lldb_plugin_test` 通过。
- [x] 2.4 更新 `tools/lldb/README.md` 的值树 API、子值名称/顺序/合成节点、class-only 命令边界和 CodeLLDB 使用说明，并用 `lldb-20` 执行更新后的服务调用示例确认可用。

## 3. Documentation and integration verification

- [x] 3.1 更新 `docs/debugging.md` 的阶段 3 进度、`docs/roadmap.md` 的调试器条目和 `docs/debugging-codelldb.md` 的值树能力/原生 Variables 限制说明，确认阶段 3 仍按多个独立 change 表述。
- [x] 3.2 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler -j2 && ctest --test-dir build --output-on-failure`，确认全量 CTest 通过。
- [x] 3.3 执行 `openspec validate "add-debugger-value-tree" --type change --strict`，确认 artifacts、任务和 spec delta 校验通过。
- [x] 3.4 更新 `docs/PROJECT_OVERVIEW.md` 的测试计数和受影响源文件行数，并用 `ctest --test-dir build -N` 与 `wc -l` 校验。

## Workflow follow-up

- 先归档 `add-debugger-service` 并确认 `debugger-service` 主 spec 已同步，再归档本 change；否则本 change 的 `MODIFIED Requirements` 没有可合并的基线。
- 本 change 完成后按项目流程审阅并归档。
