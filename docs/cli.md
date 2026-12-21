# Mobius 命令行接口（CLI）参考

> 状态：反映当前实现（Mobius v0.1.0，程序 `biu`）。**本文件为编译器命令行接口规格：程序名、子命令结构（`pkg init` / `build` / `run` / `ls` / `fmt`）、参数规则、退出码与错误格式、示例**。
> 实现位置：`src/biuc/cli.hpp` / `cli.cpp`（argparse 解析，经 `main.cpp` 薄入口调用）；oracle：`test/cli_test.cpp`。
> 所有尚未实现 / 留空事项统一收录于 [roadmap.md](roadmap.md)（总表）并交叉引用本文件（见 §6）。

---

## 1. 概述

**程序名 `biu`**：编译器命令行可执行文件（CMake target 名 `compiler`，`OUTPUT_NAME "biu"`；入口 `src/biuc/main.cpp` 仅保留 `biuc::cli::run` 薄包装）。命令行参数经 **argparse v3.1.0**（header-only，C++17，CMake 包 `argparse::argparse`，经 `biuc_core` PUBLIC 传递）解析，构建接线见 `CMakeLists.txt`（`find_package(argparse CONFIG REQUIRED)`）。

当前子命令结构：

```
biu pkg init <name>                 # 在当前目录初始化 package（创建 package.yaml）
biu build <module> [-o <file>] [-g|--debug-info] # 编译入口 module，在当前目录/指定路径输出可执行文件
biu run <module> [-- <other-args>]  # 即时解析并 JIT 执行入口 module
biu ls                              # 启动 stdio language server（LSP）
biu fmt <path> [--check] [--stdout] # 格式化单个 .biu 文件或目录内全部 .biu 文件
```

版本号 **0.1.0**：`biu --version` / `-v` 输出 `0.1.0`。`biu --help` 与 `biu <子命令> --help` 打印用法并以退出码 0 结束。

其他功能（后续子命令 / 选项）后续补充，留空项登记 [roadmap.md](roadmap.md) §1（见 §6）。

---

## 2. `pkg init <name>`：初始化 package

在当前工作目录下创建 `package.yaml`（package 根标志，格式见 [module.md](module.md) §4；当前仅写入 `name` 字段）：

```
name: <name>
```

`<name>` 必选 positional 参数（缺失报参数错误，退出码 1）。**不做 name 校验**：所给名字原样写入 `package.yaml` 的 `name` 字段（`bad-name`、关键字 `pass` / `import` 等均可）。非法名（非标识符段）在**消费层** resolve 期由 `ModuleResolver::isValidSegment` 拒绝（[module.md](module.md) §1/§6；关键字不构成限制——`pkg init import` 等关键字名与普通名同样可用，见 [module.md](module.md) §1）。

`package.yaml` 已存在 → 报错且**不覆盖**（原内容保留）。

---

## 3. `build <module> [-o <file>] [-g|--debug-info]`：编译

`<module>` 必选 positional 参数：入口模块文件路径（相对工作目录解析），两种形态（[module.md](module.md) §2）：

- **`.biu` 文件**：扩展名为 `.biu` 的普通文件；
- **目录 module**：目录，且存在实现文件；普通目录为 `<dir>/<dir名>.biu`，含 `package.yaml` 的包根目录为 `<dir>/<package name>.biu`（package 名以 `package.yaml` 为准，可与目录名不同）。包根目录没有 `<package name>.biu` 时保持容器语义，**不能作为编译入口**（报错）。

`-g` / `--debug-info` 可选：让 `biu build` 为入口及全部可达用户 `.biu` module 生成 DWARF 行表，使 LLDB/GDB 可按 `.biu` 源文件行设置断点并显示函数调用栈。该选项只影响调试信息；不生成变量/类型/词法作用域 DIE，`biu run` 不接受该选项。未提供时仍按默认路径生成不含调试信息的产物。

`-o <file>` / `--output <file>` 可选：指定输出可执行文件路径。未给时输出到**当前工作目录**：`.biu` 入口取文件名去掉 `.biu` 的 stem；目录入口若自身包含 `package.yaml`，取该 package 的合法 `name`；其他目录入口取目录名（例如 `demo.biu` → `./demo`，`lib/vec` → `./vec`，含 `package.yaml`（`name: mypkg`）的 `pkgdir` → `./mypkg`）。package 目录的 `package.yaml` 无法读取、缺少 `name` 或名字不合法时构建失败。目录入口仍必须存在对应实现文件：包根目录为 `<dir>/<package name>.biu`，普通目录为 `<dir>/<dir名>.biu`。相对 `-o` 按当前工作目录解析，绝对路径原样使用；不自动添加扩展名；父目录必须已存在。目标路径是目录、入口 `.biu` 文件或入口目录 module 时拒绝；已存在的普通文件在成功时被原子替换。**本次不实现 / 不添加 `--lib` 参数**（动态库输出留待后续，`--lib` 仍为未知参数错误；未来命名约定 `lib<entry-stem>.so`）。

**当前行为（build 流程）**：

1. **入口路径解析**：`resolveBuildEntry` 确认入口形态——`.biu` 文件，或带实现的目录 module（普通目录 `<dir>/<dir名>.biu`，含 `package.yaml` 的包根目录 `<dir>/<package name>.biu`）；包根目录没有 `<package name>.biu` 时不能作为入口（报错）。包根和普通目录的 `package name` / 目录名命名区分见 [module.md](module.md) §2。错误消息：非 `.biu` 文件「入口模块必须是 .biu 文件或带有实现的目录 module：<path>」；目录缺实现「目录 module 缺少实现文件（<impl>），不能作为编译入口」；不存在「找不到入口模块：<path>」。
2. **输出路径**：按上节规则计算并校验输出路径；校验先于编译，输出目录不存在/目标非法时直接失败。
3. **包路径与目标 ModulePath**：入口目录自身含 `package.yaml` 时它就是包根（`parts` 为空）；否则从入口所在目录**逐级向上**找最近的含 `package.yaml` 的目录为包根（找不到则以入口所在目录的父目录为包根），`parts` = 入口相对包根的分量（文件形态去掉 `.biu` 扩展名；目录形态保留目录名分量）。直接传入包根实现文件 `<package name>.biu` 时规范化为包根 module（空 `parts`），不要当成子 module；`Package.name` 经 `ModuleResolver::readPackageName` 读取（[module.md](module.md) §4/§6）。解析失败（非法段——如 `my-file` 的 `-` 非标识符；或 file-wins 严格失败）→ 「biu: 入口模块解析失败：<module>」。
4. **CompileManager 编译**：缓存目录 = 当前工作目录下 `.biu_cache`；构造 `ModuleResolver`（**单参** `libraryPath` = 当前工作目录，**无关键字列表**——段校验仅 `IdentifierRE` 全匹配，见 [module.md](module.md) §6）；基于二者构造 `CompileManager`（`--debug-info` 通过其调试信息开关进入编译），依次调用：
   - `clean()`——清理缓存（清空编译记录与队列、重建 `.biu_cache` 目录）；
   - `emit(ModulePath)`——注册入口 module 并启动编译，返回**可等待完成的对象**，随后 `.wait()` 同步等待编译完成（多 module 编译管理、`import` 语句与 macro-import 依赖处理、环检测见 [compile.md](compile.md) §6/§8/§9；import 语义见 [grammar/import.md](grammar/import.md)）。编译产物含 **MLIR 文本**（`CompileResult::mlir`，`generateIR` 生成）；`-g` 构建时该文本保留源码 Location/DI 元数据（见 [compile.md](compile.md) §11）；
   - `link(ModulePath, output)`——收集入口及其全部 `import` / `#biu:macro` 依赖，将各 module 的 MLIR 降为原生 PIC 对象（`.biu_cache/objects/*.o`），生成并编译入口 `main` 启动文件，最后用 `cc` 链接为可执行文件；可执行文件动态链接 `libbiu_rt.so`，链接时写入运行时库目录的 rpath（[compile.md](compile.md) §7/§8）。
5. **生成程序的启动**：可执行文件包含原生 `main(int argc, char **argv)`，启动时初始化 GCState、`runtime_ctx`、底部帧与 `builtin` module，构造入口 module shell，并把 OS `argc/argv`（`argv[0]` 为调用时的可执行文件路径）原样写入运行期上下文后调用入口 init `biu_module$init$*`；不创建编译环境 / 不执行 JIT。入口 init 正常完成后退出 0；未捕获异常经入口边界输出 stderr 并退出 1；运行期初始化失败退出 1。用户不需要编写 `main`；本次不增加语言级参数读取 API。
6. **错误传播**：词法/语法解析失败、编译器注释格式错误（「编译器注释格式错误：…」，见 [compile.md](compile.md) §6.4）、语义检查失败（如「macro 语句必须在文件根 block 下」「import 模块解析失败：…」「import 变量不存在：…」）、macro-import 依赖成环（「import 循环依赖：<a> -> <b>」）、原生代码生成 / 启动文件编译 / 系统链接器失败等均经 `CompileManager` 抛 `runtime_error`（错误文本与原异常一致），统一输出 `biu: <what>` 到 stderr、退出码 1。
7. **成功输出**：stdout 输出 `已生成：<最终输出路径>`。`.biu_cache` 保存原生对象和启动文件；编译结果本身尚未落盘复用（增量编译见 [roadmap.md](roadmap.md) §1）。

**本次范围**：可执行文件输出、默认输出名、`-o`、原生链接、运行期启动与动态运行时链接；**`--lib` / 动态库输出明确延期**。构建环境需有可用的 `cc` 与 `libbiu_rt.so` 及其系统依赖；可执行文件的 rpath 指向编译器构建配置的运行时库目录。

---

## 4. 退出码与错误格式

| 退出码 | 含义 |
|---|---|
| 0 | 成功（`pkg init` 创建 `package.yaml`；`build` 生成可执行文件并正常完成；`run` 入口 init 正常完成；`fmt` 完成格式化或 `--check` 无差异；`--help` / `--version`） |
| 1 | 错误：参数错误（未知参数 / 缺必选参数 / 未知子命令，含 `--lib`）、`package.yaml` 已存在、找不到入口 module、目录 module 缺实现文件、入口 module 解析失败（非法段 / file-wins 严格失败）、package 目录的 `package.yaml` 无法读取/缺少合法 `name`、输出路径非法/父目录不存在、词法 / 语法解析失败、编译器注释格式错误（`#biu:macro` 指令格式非法）、语义检查失败、macro-import 依赖成环、原生代码生成 / 启动文件编译 / 链接器失败、`fmt` 读取/解析/写入失败或 `--check` 发现差异、`run` 的入口/JIT/运行期/临时目录失败 |

构建失败不修改入口源码，不把最终输出替换为半成品。错误统一输出到 **stderr**，格式 `biu: <原因>`（子命令上下文内为 `biu pkg: <原因>`；解析错误带 `文件:行:列` 定位）。参数错误附 `（--help 查看用法）`。

---

## 5. 示例

```
$ biu --version
0.1.0

$ biu pkg init vec
已初始化 package 'vec'（package.yaml）
$ cat package.yaml
name: vec

$ biu build demo.biu
已生成：/path/to/cwd/demo
$ ./demo

$ biu build lib/vec -o build/vec-app
已生成：/path/to/cwd/build/vec-app

$ biu build demo.biu -o out.bin
已生成：/path/to/cwd/out.bin

$ biu pkg init bad-name            # 名字原样写入，不做校验；非法名由消费层 resolve 期拒绝
已初始化 package 'bad-name'（package.yaml）
$ cat package.yaml
name: bad-name

$ biu pkg init import              # 关键字名同样原样写入（关键字不构成限制，消费层按普通标识符解析）
已初始化 package 'import'（package.yaml）

$ biu build imp.biu                    # imp.biu 内容：#biu:macro lib.vec（resolve 失败静默跳过）
已生成：/path/to/cwd/imp

$ biu build lib/empty
biu: 目录 module 缺少实现文件（lib/empty/empty.biu），不能作为编译入口

$ cat package.yaml                     # 包内构建：包根 = package.yaml 所在目录
name: pkg
$ cat foo.biu
pass
$ biu build foo.biu                    # 编译后在工作目录生成 foo 与 .biu_cache/
已生成：/path/to/cwd/foo

$ cat pkgdir/package.yaml               # 目录自身是 package：默认输出使用 package 名
name: mypkg
$ cat pkgdir/mypkg.biu                    # 包根实现文件取 package 名，不是目录名
pass
$ biu build pkgdir
已生成：/path/to/cwd/mypkg

$ cat a.biu                            # macro-import 依赖成环：a -> b -> a（编译器注释）
#biu:macro b
pass
$ cat b.biu
#biu:macro a
pass
$ biu build a.biu
biu: import 循环依赖：b -> a

$ biu build my-file.biu                # 入口名含非法段（'-' 非标识符）→ 入口解析失败
biu: 入口模块解析失败：my-file.biu

$ biu build demo.biu --lib             # 动态库输出延期；未知参数
biu: ...（--help 查看用法）

$ biu build demo.biu -o missing/app     # 输出父目录不存在
biu: 输出目录不存在：missing

$ biu build demo.biu -o demo.biu       # 不得覆盖入口源
biu: 输出路径不能是入口 module：/path/to/cwd/demo.biu

$ biu fmt demo.biu                     # 原地规范化格式；无输出表示成功
$ biu fmt demo.biu --check             # 只检查；有差异则输出路径并退出 1
/path/to/cwd/demo.biu
$ biu fmt demo.biu --stdout            # 只输出格式化结果，不写文件
let x: Any = 1
$ biu fmt src/                         # 递归格式化 src/ 下全部 .biu
$ biu fmt . --check                     # 检查目录，任一差异/错误退出 1

$ biu run demo.biu                     # JIT 执行入口 init；成功时不输出编译器消息
$ biu run demo.biu -- --help value     # -- 后的参数交给程序运行期上下文
$ biu run lib/vec                     # 目录 module
```

---

## 6. 留空清单

> 按 [roadmap.md](roadmap.md) §8 维护约定：留空事项先在规格文档标注，再在 roadmap 登记。

| 事项 | 本文件位置 | roadmap 登记 |
|---|---|---|
| `--lib` 动态库输出（未来 `lib<entry-stem>.so`，导出 module init） | §3（本次延期，不新增参数） | roadmap §1「build 产物生成（动态库 / --lib）」 |
| `.biu_cache` 编译结果增量复用（原生对象/启动文件已落盘） | §3（对象与启动文件写入，编译结果缓存复用未实现） | roadmap §1「.biu_cache 缓存落盘」 |
| 宏入口注入（macro-import 依赖流程已实现，宏规则注入未实现） | §3（依赖流程已实现，宏入口注入未实现） | roadmap §1「macro-import 语句格式」 |
| 更完备的格式化空行规范（当前不自动插入；保留/压缩内部空行、删除首尾） | §7 / [formatting.md](formatting.md) §2.3 | roadmap §1「fmt 空行规范完善」 |
| Mobius 语言级命令行参数读取 API（build/run 仅写入运行期上下文） | §3 / §8 | roadmap §1「程序参数语言 API」 |
| CLI 其他功能（后续子命令 / 选项） | §1 | roadmap §1「CLI 其他功能（后续子命令）」 |

---

## 7. `fmt <path> [--check] [--stdout]`：格式化

`<path>` 为单个 `.biu` 文件或目录。格式化只做语法解析，不解析 import / `#biu:macro`、不做语义检查、不触发编译或执行。

- **默认**：原地写回；内容未变化时不改写。写回使用同目录临时文件 + 原子替换，保留文件权限。
- **目录**：递归处理全部 `.biu`；跳过名称以 `.` 开头的目录（含 `.biu_cache`），不跟随目录符号链接；按稳定路径顺序处理。
- **`--check`**：不写文件；输出会变化的文件路径到 stdout；存在差异或任一读取/解析/写入错误时退出 1；全部已规范退出 0。
- **`--stdout`**：只接受单个 `.biu` 文件；格式化内容输出到 stdout，不写文件；遇目录或非 `.biu` 文件退出 1；与 `--check` 互斥。
- **错误处理**：目录中单个文件失败时报告错误、保持该文件不变并继续处理其他文件，最终退出 1；单文件失败保持源文件不变并退出 1。
- **格式规则**：4 空格缩进、项目风格的 token 间空白、不自动插入空行、保留/压缩内部原有空行、删除文件首尾空行、完整保留注释。完整规则见 [formatting.md](formatting.md)；更完备的空行规范留待后续 change。
- **`--lib` 无关**：`fmt` 不接受构建选项，也不读写 `.biu_cache` 作为编译缓存。

示例：

```
$ biu fmt demo.biu
$ biu fmt demo.biu --check
$ biu fmt demo.biu --stdout
$ biu fmt src/ --check
```


---

## 8. `run <module> [-- <other-args>]`：即时 JIT 执行

`<module>` 沿用 `build` 的入口规则：`.biu` 文件，或带实现的目录 module。`run` 不提供 `-o` 或其他构建选项；成功时不生成可执行文件、对象文件，不调用 `cc`，也不创建当前目录的 `.biu_cache`。

- **执行**：使用现有解析、语义检查、transform、import 依赖解析与 MLIR 生成流程；入口及其可达 `import` module 在进程内逐个建立 MLIR JIT 引擎。运行时 C 符号来自 `libbiu_rt.so`，JIT 产物的 module init 入口按依赖关系注册。入口 init 的语义与 `biu build` 产物启动时相同，不要求用户编写 `main`。
- **程序参数**：`<module>` 后第一个 `--` 分隔出的 token 原样交给运行期启动上下文（`runtime_ctx.programArgc` / `programArgv`），数组为 `[调用时的 <module> 原文, -- 后的参数...]`；没有 `--` 时只含 `argv[0]`（`argc = 1`）。program args 不由 `biu` 解析，`--` 之前的额外位置参数报错。本次不增加 Mobius 语言级参数读取 API；`build` 产物同样把 OS `argc/argv`（含可执行文件路径为 `argv[0]`）写入运行期上下文，见 §3。
- **临时目录**：编译管理使用系统临时目录下的独立目录，正常与失败结束都清理；不修改当前目录和入口源码。
- **输出与退出码**：成功静默，stdout/stderr 只来自程序与运行期错误；参数、入口、编译、依赖、JIT 与临时目录错误写 stderr 并退出 1。入口 init 的未捕获异常沿用运行期入口边界（`uncaught ...`）并非零退出。
- **宏语义**：编译期 `#biu:macro` 依赖解析保持与 `build` 相同；`run` 不实现编译期 macro 入口的 JIT 注入。
- **代码位置**：`src/biuc/jit_backend.*`（生产 JIT 后端）、`src/biuc/cli.cpp`（参数分隔/临时目录/子命令）、`src/biu_rt/startup.c`（带参数启动 API）。

示例：

```
$ biu run demo.biu
$ biu run lib/vec
$ biu run demo.biu -- --help --check value
$ biu run demo.biu --                # 空参数列表
```


---

## 9. `ls`：stdio language server（LSP）

`biu ls` 启动一个通过标准输入/输出通信的 language server，供编辑器获得 `.biu` 文档的编译诊断、格式化和 semantic highlighting。它不接受模块路径、输出路径或其他位置参数；`biu ls <module>` 与未知选项按 CLI 参数错误退出 1。成功启动后进程不自行退出，直到 LSP 客户端发送 `exit` 或连接关闭。

- **协议与通道**：使用带 `Content-Length` 头的 LSP/JSON-RPC 消息；**stdout 仅供协议消息**，运行日志、启动错误和其他诊断写 stderr。LSP 生命周期为 `initialize` / `initialized` → `shutdown` → `exit`；初始化前与 `shutdown` 后的普通请求由服务拒绝。正常 `shutdown` + `exit` 退出 0，未先 `shutdown` 的 `exit` 退出 1。
- **能力**：`initialize` 声明 `positionEncoding = utf-16`、全文文档同步（`openClose=true`、`change=Full`）、`documentFormattingProvider=true` 和 `semanticTokensProvider`（legend 见下，`full=true`，不声明 range 或 full delta）。不声明或提供补全、悬停、跳转/定义、代码操作等能力。
- **文档状态**：只跟踪 `.biu` 文件；`textDocument/didOpen` 记录客户端文本，`textDocument/didChange` 以全文更新，`textDocument/didClose` 移除并清除诊断。诊断、格式化和语义高亮使用编辑器中未保存的当前内存文本；被打开的 `.biu` 文档作为 `import` 依赖时也使用其未保存文本。`initialize` 记录第一个 workspace folder / `rootUri` 作为 library root；未提供时使用触发文档所在目录。首版只支持一个根。
- **诊断**：打开/修改 `.biu` 文档后编译该文档并发布 `textDocument/publishDiagnostics`，编译失败发布 Error 诊断，消息保留完整编译器错误文本。与触发文档相同文件的 `file:row:col` 位置转换为 LSP 0-based 行/UTF-16 列，范围从错误位置到该行末尾；错误属于其他文件或无法解析位置时，向触发文档的 `(0,0)` 发布，并在消息中保留原始文件位置。编译成功发布空诊断清除旧错误。诊断编译不运行入口 init，不生成可执行文件。
- **位置编码**：LSP 诊断、语义 token 和全文编辑的字符偏移按 UTF-16 code unit 计算；编译器源码位置为 1-based 行/列。首版不协商其他 position encoding。
- **语义高亮**：`textDocument/semanticTokens/full` 对已编译的打开文档返回覆盖当前内存文本的 `SemanticTokens`。legend 固定为 token types `namespace`、`class`、`enum`、`interface`、`parameter`、`variable`、`property`、`enumMember`、`function`、`method`、`keyword`、`comment`、`string`、`number`、`operator`，modifiers 为 `declaration`、`readonly`、`defaultLibrary`。语义标识符来自 compiler 的声明/引用解析（成员访问按调用上下文区分 method/property，builtin 使用内置类别并带 `defaultLibrary`）；词法类别来自同一编译的 TokenStream；未识别或不支持类别的标识符不返回 token。数据按位置排序、互不重叠，位置和长度均为 UTF-16 相对 5 整数编码。token 缓存与当前文档版本绑定，`didChange` 重新编译刷新、编译失败清空；未打开、非 `.biu` 或未成功编译的文档返回空 `data` 而非 LSP 错误。不提供 `semanticTokens/range` 或 `full/delta`。
- **格式化**：`textDocument/formatting` 对已打开 `.biu` 文档的当前内存文本应用项目既有格式规则，不写磁盘；内容变化时返回覆盖全文的 `TextEdit`，无变化时返回空编辑列表。解析/格式化失败返回 LSP 请求错误，服务保持运行。
- **临时编译与错误**：每次诊断编译使用独立系统临时目录并在成功/失败后清理；不在工作区生成 `.biu_cache`、ELF、对象或启动文件。编译、格式化和语义高亮处理错误不终止服务；CLI 参数错误、初始化失败或不可恢复 I/O 错误写 stderr 并以非零退出码结束。
- **依赖**：服务依赖通过 CMake FetchContent 固定引入的 `lsp-framework` 2.0.0；框架自带 JSON 与生成的 LSP 类型，不加入 `nlohmann_json`。首次 CMake 配置需要获取依赖源码，锁定的版本/许可证与供应要求见 [PROJECT_OVERVIEW.md](PROJECT_OVERVIEW.md) §2。
- **VSCode 客户端**：`add-vscode-language-support` 在 `tools/vscode` 提供 Mobius 扩展（语言 ID `mobius`、`.biu`），通过 `vscode-languageclient` 以 stdio 启动本节的 `biu ls`（服务不接受参数，客户端不追加额外参数），并把诊断、全文格式化和 full semantic tokens 接入编辑器；本地 TextMate grammar、language configuration、`mobius.compilerPath`、构建/运行与重启命令见 [tools/vscode/README.md](../tools/vscode/README.md)。扩展还通过 `add-vscode-debug-session` 提供 CodeLLDB 调试入口（自动加载随包 `biu_lldb.py`、`Mobius: Debug Current File`），并通过 Run and Debug 侧栏原生 TreeView 提供 `Mobius` 语言调试视图（随包 `biu_codelldb_ui.py` 只读桥接、`Mobius: Show Language View`、`mobius.debug.showLanguageView`；见 [tools/vscode/README.md](../tools/vscode/README.md)）。该视图不注入 CodeLLDB 原生 Variables/Scopes/Watch，也不是自定义 DAP 适配器。

示例（编辑器配置中的命令）：

```
biu ls
```
