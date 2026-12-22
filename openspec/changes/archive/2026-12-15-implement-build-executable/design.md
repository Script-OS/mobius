# Design

## Context

`biu build` 已能通过 `CompileManager` 完成入口解析、`clean`、`emit`（parse / semanticCheck / import / transform / MLIR 文本生成）和 `link` 校验，但 `link` 是 stub：不生成最终文件，`-o` 只接收不写入。现有 JIT 测试证明生成的 MLIR 可在进程内经 MLIR ExecutionEngine 执行；`docs/compile.md` §7 已规定可执行入口应由“运行时初始化 + 调用入口 module init”组成。运行时库 `libbiu_rt.so` 已实现全部 C ABI 原语。

本次只实现默认可执行文件；`--lib` / 动态库输出明确推迟。用户确认输出命名：文件入口取 stem；目录入口自身含 `package.yaml` 时取 package 名，其他目录取目录名；`-o` 精确覆盖；运行时动态链接并写入 rpath。

## Goals / Non-Goals

**Goals**

- `biu build <module>` 在当前目录输出可运行的原生 ELF 可执行文件，`-o` 精确指定路径；目录入口自身为 package 时默认使用 package 名。
- 入口及所有 `import` / `#biu:macro` 依赖 module 被编译为原生对象并链接；`builtin` 由运行时提供。
- 生成程序入口：初始化运行时与 builtin、调用入口 module init，不创建编译环境/JIT；未捕获异常报告并以非零码退出。
- 执行真实原生链接（MLIR → LLVM → 对象 → `cc` 链接），动态链接 `libbiu_rt.so` 并写入 rpath。
- 构建失败不留下半成品，CLI 退出码与 `biu:` 错误格式保持既有约定。

**Non-Goals**

- 不实现 `--lib` 动态库输出；不新增 `--lib` 参数，当前 `build` 选项面仍为 `<module> [-o <file>]`。未来动态库命名约定为 `lib<entry-stem>.so`，导出模块 init（后续变更）。
- 不实现 Python 式 `main` 语法、命令行参数读取、运行时反射或交互 REPL。
- 不实现安装布局/跨机器可移植运行时查找；本次以构建环境可运行、rpath 指向构建配置的运行时库目录为准。
- 不改变编译器前端、MLIR 生成语义、builtin language 语义或现有方法/运算符。
- 不把 `-o` 解释为输出目录；输出路径是文件。
- 不改变入口 module 的 package/module 解析（`resolveEntryModulePath` 的包根查找规则）与规范全名/符号名；package 名仅在确定默认输出名时从目录自身的 `package.yaml` 读取。

## Decisions

### D1：依赖收集与编译结果快照

`CompileManager` 的 `ModuleRecord` 增加直接依赖集合（由 `enqueueTarget` 在登记 `macro-import` / `import` 目标时写入；保留既有 `dependents` 传递闭包用于环检测）。`link(entry, output)`：

1. 在锁内检查 entry 为 `Done`，按依赖集合做 BFS/DFS 收集可到达的全部 `Done` module，复制其 `ModulePath` 与 `CompileResult`（至少 `mlir`、`ast`、`publics`）。
2. 释放锁；后续 MLIR/LLVM/链接不得持 `CompileManager::mutex_`，避免阻塞 worker 或死锁。
3. 所有依赖或链接失败向调用方抛 `runtime_error`；退出码由 CLI 统一 1。

链路保留“编译阶段只做前端”的职责，不把链接混入 `emit`/协程。

### D2：原生后端

新增 `NativeBackend`（可与 `CompileManager::link` 同文件或独立 `.cpp`）：

- 对每个 module 的 `CompileResult.mlir` 文本：
  1. 解析为 MLIR module（加载 `func` / `llvm` / `cf` / `scf` 方言）；
  2. 运行与 JIT 测试相同的降级管线：`createConvertSCFToCFPass` → `createConvertToLLVMPass`；`verify()`；
  3. `mlir::translateModuleToLLVMIR` 到 LLVM IR；
  4. 使用 host 的 `llvm::TargetMachine`（`Reloc::PIC_`，object file）发出 `.o` 到 `.biu_cache/objects/`。
- LLVM native target 初始化一次（`InitializeNativeTarget` / asm printer / asm parser）；失败带 `biu:` 错误。
- 目标模块名与对象名需无冲突；对象名可用稳定 hash/索引生成，避免模块全名里的 `.`/`$`/非 ASCII 影响文件名；实际符号保持既有 `biu_module$init$<mangle>` 契约。
- 对象必须为 PIC，以便默认 PIE 链接；若本机目标不支持原生代码生成，构建失败而非回退 JIT。

### D3：运行期启动 API 与生成 main

新增运行期 API（`runtime.h` 声明、独立 `startup.c` 实现，加入 `biu_rt`）：

```c
int biu_runtime_run_module(BIU_FN entry, const char *module_name);
```

行为：

1. 创建 `GCState`、pin 的底部栈帧、`runtime_ctx`；`ctx.entryDepth = 0`。
2. 创建并填充 `builtin` module shell（`body[0] = "builtin"`），调用 `biu_module$init$builtin`；如 builtin init 留下异常，走入口边界报告并返回 1。
3. 创建入口 module shell（`body[0] = module_name`），`ctx.entryDepth = 1` 后调用 `entry(ctx, shell, emptyTuple)`；调用期间生成 init 内部的入口边界不清理异常（depth>0）。
4. 返回后若有未捕获异常：置 `ctx.entryDepth = 0`，调用 `biu_exception_entry_boundary` 报告并清理，返回 1；否则返回 0。
5. `releaseGCState` 释放运行时资源。

选择 `entryDepth=1` 再在 startup 统一收口的原因：需要在进程退出前判断入口 module 是否留下未捕获异常，以给出非零退出码；普通 import module 的 entryDepth 保护语义不变。生成的 module init 仍可在 depth 0 下由其他宿主直接调用并自行报告。

生成器为每个可执行文件写一个极小的 C 启动文件：

```c
#include "startup.h"
extern biu_ptr module_entry(runtime_ctx *, biu_ptr, biu_ptr)
    __asm__("biu_module$init$<mangled-entry>");
int main(void) { return biu_runtime_run_module(module_entry, "<full-module-name>"); }
```

符号字符串由入口 module 全名按既有 `irMangleModuleName` 生成并做 C 转义；不在 C 中使用 `$` 作为标识符。该文件由 `cc -I<runtime-include-dir> -c` 编译；参数由编译器以 argv 向量传递，不拼接 shell 命令。

CMake 为 `biuc_core`/`compiler` 配置：

- `BIU_RT_INCLUDE_DIR` = `src/biu_rt`（生成启动 C 的 include 路径）；
- `BIU_RT_LIBRARY_DIR` = `$<TARGET_FILE_DIR:biu_rt>`（链接与 rpath 的运行时库目录）；
- `compiler` 依赖 `biu_rt` 构建目标。

### D4：链接与输出

`link(entry, output)` 在完成对象与启动文件后，以 `cc` 调用：

```
cc -o <temp> <module objects...> <startup.o> \
   -L<runtime-dir> -Wl,-rpath,<runtime-dir> -lbiu_rt
```

- 使用系统 PATH 的 `cc` 作为 C 编译器/链接驱动；找不到 `cc`、找不到 `libbiu_rt.so`、编译启动文件失败或链接器非零均抛错。
- 输出先写到目标父目录下的临时文件，成功后 `rename` 到最终路径；失败删除临时文件，不留下新的/截断的最终文件。已有普通文件在成功时被替换。
- 输出路径在 CLI 层规范化：默认名按 D5（文件入口 stem、package 目录 package 名、其他目录目录名）；`-o` 相对路径按 cwd，绝对路径原样；父目录必须存在；输出是目录、入口 `.biu` 文件或入口目录 module 目录时拒绝。
- 当前不生成 `.so`、不增加 `--lib`；`build --lib` 保持未知参数错误。
- 成功 stdout 输出最终路径；失败 stderr 统一 `biu: ...`，退出码 1（沿用 CLI 约定）。

### D5：CLI 命名与 `-o`

`cmdBuild`：

1. 先按既有逻辑解析入口 `BuildEntry` 和 `ModulePath`。
2. 计算默认输出：文件入口 `entry.stem()`；目录入口若自身含 `package.yaml`，用 `ModuleResolver::readPackageName(entry)` 读取并按合法 package 名规则校验（失败则构建失败），否则 `entry.filename()`；结果加入 `cwd`。仍保留目录入口 `<dir>/<dir>.biu` 实现要求。
   - 若 package 名与入口目录同名且 `cwd` 是入口目录的父目录，默认目标会等于入口目录，按既有目标校验失败；此时需要 `-o` 指定其他路径。
3. 若提供 `-o`，按 `cwd` 解析相对路径，不做自动扩展名；不把 `-o` 当目录。
4. 校验目标不是入口源文件/目录、不是目录；父目录存在。
5. `manager.clean()` → `manager.emit()` → `.wait()` → `manager.link(*mp, output)`。
6. 成功打印包含输出路径的消息；异常 `runtime_error` 输出 `biu: <what>` 并返回 1。

`-o` 的旧“接收并预留”行为被替换；`--lib` 不在本次 CLI 解析中。

### D6：测试与兼容性

- 单元/集成测试通过 `runArgs` 在临时目录构建并运行产物：
  - 默认文件入口生成 `<stem>`、非 package 目录入口生成 `<dir-name>`、package 目录入口生成 `<package-name>`；`-o` 精确路径；
  - 能运行生成的 ELF（正常 module 退出 0；未捕获异常退出非零并输出 stderr）；
  - import/macro-import 依赖 module 的 init 符号链接后可执行；
  - 语法/链接失败不产生默认输出，`--lib` 仍为参数错误；
  - 入口源文件不被覆盖；package 目录缺少实现、package 名缺失/非法时默认构建失败。
- 现有 CLI 测试更新：`build` 成功用例改为同时断言产物存在；`-o` 用例断言目标文件；不改变 `pkg init` 行为。
- 不改写 `.biu_cache` 的清理语义；测试后临时目录清理。

## Risks / Trade-offs

- **系统链接器依赖**：原生产物生成依赖 `cc`；缺少工具链时构建失败。该依赖与当前 CMake/GCC 构建环境一致，测试显式覆盖。
- **rpath 是构建环境路径**：产物在构建环境可运行，移动后需要提供运行时库或重写 rpath；这是本次动态链接 + rpath 选择的直接代价。
- **运行时头文件路径**：生成启动 C 需要 `runtime.h` / `startup.h` 的 include 目录；本仓库无 install 规则，使用构建期配置路径。未来安装布局需要随之扩展。
- **入口异常语义**：startup 以 depth=1 调用入口并以 depth=0 统一报告，保证未捕获异常退出非零；直接宿主调用 module init 的既有 depth=0 语义不变。
- **新增二进制产物命名冲突**：默认产物可能覆盖当前目录同名普通文件（成功时原子替换）；若同名是目录、入口源文件或入口目录则拒绝。package 名与目录名相同且 `cwd` 为入口父目录时，默认输出会与入口目录冲突，需 `-o`。文档需明确默认输出名。
- **package 目录的编译身份**：本变更只改变默认输出名，入口仍按现有目录 module 规则解析和编译；若要把它当作 package 根 module 并使用 package 名作为 module 全名，需要另行变更模块解析与符号规则。
- **MLIR 文本重解析**：原生后端从已保存 MLIR 文本重解析；若将来 `CompileResult` 改为序列化模块，需同步。测试会覆盖实际构建链路。
- **`--lib` 延期**：相关共享库输出、导出符号/依赖部署、rpath/SONAME 不在本次范围；README/roadmap 记录为后续工作。
