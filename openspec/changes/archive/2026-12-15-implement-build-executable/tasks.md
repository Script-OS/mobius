# Tasks

## 1. Runtime startup

- [x] 1.1 新增 `src/biu_rt/startup.c` / 声明 `biu_runtime_run_module(BIU_FN, const char *)`；加入 `biu_rt` 源码与 CMake。
- [x] 1.2 实现运行期启动：创建 GCState / 底部帧 / `runtime_ctx`，构造并初始化 `builtin` module，构造入口 module shell，以 entryDepth=1 调用入口 init，异常时在 depth=0 走入口边界报告并返回 1，正常返回 0，最后释放 GCState。
- [x] 1.3 为生成 C 启动文件提供稳定 include（`startup.h` / `runtime.h`）及接口声明；确保不依赖编译环境或 JIT。

## 2. Native backend and link

- [x] 2.1 `CompileManager` 的 `ModuleRecord` 记录直接依赖；`link(entry, output)` 在锁内收集可达依赖的 `CompileResult`/ModulePath，释放锁后执行原生生成与链接。
- [x] 2.2 新增原生后端：解析各 module 的 MLIR 文本，运行 SCF→CF→LLVM 转换与校验，经 `translateModuleToLLVMIR` + host TargetMachine（PIC）在 `.biu_cache/objects/` 生成 `.o`；初始化 LLVM native target/asm printer。
- [x] 2.3 生成入口 `main` 的 C/启动对象：声明入口 `biu_module$init$*` 符号并调用 `biu_runtime_run_module(entry, fullModuleName)`；符号名按既有 mangle 规则并正确 C 转义。
- [x] 2.4 用 `cc` 编译启动文件并链接全部模块对象与 `libbiu_rt.so`：注入 `-L<runtime-dir> -Wl,-rpath,<runtime-dir> -lbiu_rt`；目标先写目标父目录临时文件，成功后 rename，失败清理。
- [x] 2.5 配置 CMake：为编译前端/CLI 提供 `BIU_RT_INCLUDE_DIR`、`BIU_RT_LIBRARY_DIR`，并让 `compiler` 依赖 `biu_rt`；对缺少 `cc`/运行时库/对象生成失败给出明确错误。

## 3. CLI output behavior

- [x] 3.1 `cmdBuild` 计算默认输出：当前工作目录下 `.biu` stem 或非 package 目录 module 名；`-o/--output` 相对路径按 cwd、绝对路径原样，不自动加扩展名。
- [x] 3.2 校验输出目标：父目录存在、目标不是目录、不是入口 `.biu` 文件/入口目录 module；允许替换普通文件。
- [x] 3.3 `manager.link(*mp, output)` 在生产物后打印最终路径；失败统一 `biu: ...` + 退出码 1；保持现有错误传播。
- [x] 3.4 不新增 `--lib` 参数；确认 `<module> [-o <file>]` 选项面保持不变，`--lib` 仍是未知参数错误；文档记录动态库延期。
- [x] 3.5 目录入口自身含 `package.yaml` 时，读取并校验 package name 作为默认输出名；非 package 目录仍取目录名，保留 `<dir>/<dir>.biu` 要求与既有 package/module 解析。

## 4. Tests

- [x] 4.1 更新现有 CLI build 测试：默认文件/目录 module 产物存在，`-o` 目标写入；保留入口解析失败用例。
- [x] 4.2 新增集成测试：构建由 `pass` 等构成的入口并实际执行（退出码 0）；含 `import` / macro-import 依赖的 module 可链接并运行。
- [x] 4.3 新增异常测试：入口 init 中未捕获 `raise` 时产物向 stderr 报告且退出码非零。
- [x] 4.4 新增输出/失败测试：默认名冲突目录、输出父目录缺失、输出等于入口源、语法/链接失败不留下输出、`-o` 精确路径；验证 `--lib` 仍失败。
- [x] 4.5 跑全量 ctest / JIT；确认 pkg 行为、既有 CLI 解析错误与运行时 ABI 不变。
- [x] 4.6 新增 package 目录默认命名测试：package 名与目录名不同、package 名缺失/非法、package 目录缺少实现；验证默认产物名与失败时不产生输出。

## 5. Documentation and validation

- [x] 5.1 更新 `docs/cli.md`：`build` 产物、默认输出、`-o`、错误/退出码、`--lib` 延期及实例；更新 `docs/compile.md` §7/§8 与 `docs/runtime/runtime.md` 启动说明。
- [x] 5.2 更新 `docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md` 的 build 产物/启动条目、文件与测试计数；记录未来 `--lib` 的命名约定。
- [x] 5.3 验证 `openspec validate "implement-build-executable" --type change --strict` 与 `openspec validate --specs`；确认 4.1–4.5 全部通过。
- [x] 5.4 实现后更新 `docs/cli.md`、`docs/compile.md`、`docs/roadmap.md`、`docs/PROJECT_OVERVIEW.md` 的默认命名说明与测试计数。
- [x] 5.5 实现后重新运行全量 ctest 与 OpenSpec 严格校验。

## Workflow follow-up

- 实现完成并经审查后，使用 `/opsx:archive` 归档本 change。
