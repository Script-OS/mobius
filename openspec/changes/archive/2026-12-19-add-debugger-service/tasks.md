# Tasks

## 1. Runtime member value pointer

- [x] 1.1 在 `src/biu_rt/debug.h/.c` 增加 `biu_debug_member_value_ptr(value, index)` 只读接口，复用用户 class 数据成员过滤和实例解析逻辑，返回指定字段归一化后的值指针；验证编译通过、不分配 GC、不改变 `ctx->exception`。
- [x] 1.2 扩展 `test/debug_inspection_test.cpp`：覆盖嵌套 class 字段值指针、`None` 字段、非法/越界索引、非用户 class 值和异常保持；运行 `ctest --test-dir build -R DebugInspection --output-on-failure` 通过。
- [x] 1.3 更新 `docs/runtime/debug.md` 的新 ABI 表格与成员读取说明，并对照 `debug.h` 和测试确认文档一致。

## 2. Structured plugin debugger service

- [x] 2.1 在 `tools/lldb/biu_lldb.py` 建立结构化语言帧模型和查询：枚举选中线程中的 Mobius 帧，保留源码位置/选中标记，并实现任意语言帧到运行时帧的映射；验证嵌套调用栈不出现运行期 C 帧，外层所选帧读取正确。
- [x] 2.2 在服务中实现作用域与变量查询：`Locals`/`Closure` 分离、词法遮蔽、closure 链和现有 builtin 过滤规则；暴露模块级 Python 查询 API 和服务版本号，并验证结果与 `biu vars` 的可见变量集合一致。
- [x] 2.3 实现 stop 级引用表：按进程/stop id/线程隔离帧、作用域和值引用，继续运行或切换线程后拒绝旧引用；验证同一 stop 内重复展开稳定、新 stop 的引用与旧 stop 隔离。
- [x] 2.4 实现用户 class 值展开：使用成员计数/名称/类型/值和新增值指针接口按需生成子值引用，递归支持嵌套 class 字段；验证方法/隐式 `__init__`/内建 class 内部槽不出现，`None`/`Int`/`Str` 和其他不支持值返回无子值摘要。
- [x] 2.5 让 `biu frames` / `biu vars` / `biu print` / `biu members` 复用新服务并保持原有文本、错误和遮蔽行为；扩展 `test/lldb_plugin_test.py` 覆盖服务 API 的帧、作用域、变量、嵌套 class 展开、旧引用失效以及现有命令回归，运行 CTest `lldb_plugin_test` 通过。
- [x] 2.6 在 `tools/lldb/README.md` 记录 Python 服务 API、返回字段、引用生命周期和纯 LLDB/CodeLLDB 调用方式，并用 `lldb-20` 执行文档示例确认可用。

## 3. CodeLLDB feasibility boundary

- [x] 3.1 用本机 CodeLLDB 1.12.1 + VSCode，通过 launch 配置的 `initCommands` 加载 `biu_lldb.py`，在 Mobius 调试构建的源码断点处验证 `biu` 命令和模块级 Python 服务可调用；将配置、验证结果和无法直接显示变量/作用域的现象记录到 `docs/debugging-codelldb.md`。
- [x] 3.2 在 `docs/debugging-codelldb.md` 记录 CodeLLDB 可行性结论、原生 Variables/Scopes/Watch 与 Mobius 表达式限制、插件当前能力，以及后续必需的表达式求值、完整值树、原生 DI 或 CodeLLDB webview/自定义 DAP/扩展层；验证文档中的结论能对应本机扩展行为和本 change 的服务接口。
- [x] 3.3 更新 `docs/debugging.md` 的阶段 3 路线和 `docs/roadmap.md` 的调试器条目，指向 CodeLLDB 评估与后续集成 change；验证不再把“阶段 3”描述成单个完整调试器 change。

## 4. Integration verification

- [x] 4.1 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler -j2 && ctest --test-dir build --output-on-failure`，确认编译器、运行时、现有测试和 LLDB 集成测试全部通过。
- [x] 4.2 执行 `openspec validate "add-debugger-service" --type change --strict`，确认 artifacts、任务和文档一致且全部任务可追踪。
- [x] 4.3 更新 `docs/PROJECT_OVERVIEW.md` 的测试计数和受影响源文件行数，并用 `ctest --test-dir build -N` 与 `wc -l` 校验。
