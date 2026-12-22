# Proposal

## Why

`biu build <module>` 目前只完成入口解析与前端/依赖编译（`.biu_cache`、`clean`/`emit`），`CompileManager::link` 仍是校验 stub：不生成可执行文件，`-o` 只接收不写入，构建成功后无法运行产物。

需要补齐真正的构建输出链路：把已生成的 MLIR 编译为原生对象，链接入口 module 及其依赖模块和运行时，并在当前目录输出一个可执行文件。

## What Changes

- `biu build <module> [-o <file>]` 生成并输出可执行的 ELF 产物：
  - 默认输出到当前工作目录：`.biu` 文件取 stem；目录入口自身含 `package.yaml` 时取该 package 的合法 `name`，其他目录取目录名；目录入口仍须有 `<dir>/<dir>.biu` 实现；
  - `-o <file>` 精确覆盖输出路径（相对路径按当前工作目录解析）；
  - 不把入口 `.biu` 文件或目录 module 自身当作输出；失败不留下半成品。
  - package 目录的 `package.yaml` 无法读取、缺少 `name` 或不满足合法 package 名规则时构建失败；该规则只改变默认输出名，不改变入口 module 的 package/module 解析与规范符号名。
- 新增原生后端：将每个已编译 module 的 MLIR 降至原生对象（PIC），并链接入口 module 的所有 `import` / `#biu:macro` 依赖；运行时的 `builtin` 仍来自 `libbiu_rt.so`。
- 新增运行期启动 API 与生成的可执行 `main`：
  - 初始化 GC、`runtime_ctx`、底部帧和 `builtin` module；
  - 构造入口 module 的 module shell，调用入口 module 的 `biu_module$init$*`；
  - 不创建编译环境、不执行 JIT；不新增用户可见的 `main` 语法；
  - 未捕获异常沿用入口兜底报告并返回失败退出码；正常完成退出 0。
- 链接使用动态 `libbiu_rt.so`：通过 `cc` 链接，写入指向当前运行时库目录的 rpath；运行时库路径由编译器构建配置提供。`.biu_cache` 保存原生对象与启动文件，最终产物写到目标路径。
- 本次**不实现 `--lib` / 动态库输出**，CLI 选项面保持 `<module> [-o <file>]`；动态库留待后续 change（未来命名约定为 `lib<entry-stem>.so`）。

## Capabilities

### New Capabilities

- `build-output`: `biu build` 原生可执行文件输出、命名、启动初始化、原生链接、错误原子性与运行期可见行为。

### Modified Capabilities

无。

## Impact

- **修改**：`src/biuc/cli.cpp`（默认输出名、package 名读取与 `-o` 解析）、`src/biuc/compile_manager.*`（原生对象/链接流程）、`CMakeLists.txt`（运行时 include/library 路径与链接依赖）。
- **新增**：原生后端/链接实现、运行期 startup API、生成 C 启动模板；测试覆盖构建产物与运行结果。
- **修改文档**：`docs/cli.md`、`docs/compile.md`、`docs/runtime/runtime.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md`。
- **不变**：编译前端、builtin/Set/Exception 语言语义、`-o` 之外现有 CLI 选项、运行时 ABI symbol 约定、入口 module 的 package/module 解析与规范符号名。
