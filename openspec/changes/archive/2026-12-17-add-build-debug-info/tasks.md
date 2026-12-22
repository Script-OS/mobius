# Tasks

## 1. 编译阶段保留调试元数据

- [x] 1.1 为 `CompileManager` 增加默认关闭的调试信息选项，使 `compile()` 在开启时用 `OpPrintingFlags::enableDebugInfo()` 打印生成 MLIR，并保持默认 `CompileResult::mlir` 路径不变。用 `test/compile_manager_test.cpp` 验证：开启时 MLIR 文本含源码位置/DI 元数据，默认时既有编译结果不变。
- [x] 1.2 更新 `docs/compile.md` §11 中“MLIR 文本默认丢弃 Location/DI 元数据”的相关说明，写清 `-g` 构建如何保留并传递调试文本。验证文档中的管线描述与实现、测试一致。

## 2. build 调试选项与原生行表

- [x] 2.1 为 `biu build` 增加 `-g` / `--debug-info` 选项，并经 `cmdBuild` 传入 `CompileManager`；保持 `run`、`ls` 和其他构建路径不接收该选项。用 CLI 帮助/参数测试验证选项存在、合法位置可用，且既有 build/run 测试不回归。
- [x] 2.2 修改原生后端降级管线，确保 `llvm.func` 保留/重新 materialize `DISubprogram` 调试作用域，并确认翻译到 LLVM IR 后行表数据存在。用一次 `biu build -g` 后检查对象/ELF 的 `readelf` 调试段与源码行条目验证。
- [x] 2.3 增加 CLI 集成测试覆盖：`-g`/`--debug-info` 产物包含入口及依赖 `.biu` 源文件行表；默认构建不要求/不生成行表；调试构建仍可正常运行且退出码/输出语义不变。测试通过 `readelf --debug-dump=decodedline` 或等效 ELF 检查验证源码文件名和行号。
- [x] 2.4 更新 `docs/cli.md` §3 的 build 用法/选项、`docs/compile.md` §7/§11 的调试构建说明，并更新 `docs/debugging.md` 的阶段 1 状态与 `docs/roadmap.md` 调试器条目。验证文档中的命令和选项与实现一致。
- [x] 2.5 更新 `docs/PROJECT_OVERVIEW.md` 的测试清单/测试计数和受影响源文件行数；用 `ctest --test-dir build -N` 与 `wc -l` 校验文档中的当前数字。

## 3. 集成验证

- [x] 3.1 执行 `cmake -S . -B build && cmake --build build --target unit_test compiler && ctest --test-dir build --output-on-failure`，确认既有和新增的编译器/CLI/LSP 测试全部通过。
- [x] 3.2 执行 `openspec validate "add-build-debug-info" --type change --strict`，并确认 change 的 artifacts 全部完成、任务计数与文档一致。
- [x] 3.3 手工 smoke：用 `biu build -g` 构建临时 `.biu` 程序，在当前可用的 GDB 中按 `.biu` 源文件行设置断点、命中后查看 `bt` 和单步；若环境已安装 LLDB，再执行等价检查。验证调试对象是 build 产物而不是 `biu` 编译器进程，且工作区不产生额外的调试文件/`.biu_cache` 变化。

## Workflow follow-up

- 阶段 1 通过评审和实现验证后，再单独为阶段 2（LLDB Python 插件与运行时变量查看）创建 OpenSpec change。
- 不要把阶段 2 的变量 DIE、调试 ABI 或插件需求混入本 change；本 change 完成后按项目流程归档。
