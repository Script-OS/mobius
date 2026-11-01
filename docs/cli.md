# Mobius 命令行接口（CLI）参考

> 状态：反映当前实现（Mobius v0.1.0，程序 `biu`）。**本文件为编译器命令行接口规格：程序名、子命令结构（`pkg init` / `build`）、参数规则、退出码与错误格式、示例**。
> 实现位置：`src/biuc/cli.hpp` / `cli.cpp`（argparse 解析，经 `main.cpp` 薄入口调用）；oracle：`test/cli_test.cpp`。
> 所有尚未实现 / 留空事项统一收录于 [roadmap.md](roadmap.md)（总表）并交叉引用本文件（见 §6）。

---

## 1. 概述

**程序名 `biu`**：编译器命令行可执行文件（CMake target 名 `compiler`，`OUTPUT_NAME "biu"`；入口 `src/biuc/main.cpp` 仅保留 `biuc::cli::run` 薄包装）。命令行参数经 **argparse v3.1.0**（header-only，C++17，CMake 包 `argparse::argparse`，经 `biuc_core` PUBLIC 传递）解析，构建接线见 `CMakeLists.txt`（`find_package(argparse CONFIG REQUIRED)`）。

当前子命令结构：

```
biu pkg init <name>                 # 在当前目录初始化 package（创建 package.yaml）
biu build <module> [-o <file>]      # 编译入口 module（默认生成可执行文件；当前生成到解析通过，可执行文件生成未实现）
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

## 3. `build <module> [-o <file>]`：编译

`<module>` 必选 positional 参数：入口模块文件路径（相对工作目录解析），两种形态（[module.md](module.md) §2）：

- **`.biu` 文件**：扩展名为 `.biu` 的普通文件；
- **目录 module**：目录，且存在实现文件 `<dir>/<dir名>.biu`；仅有 `package.yaml` 的包根 module 无实现文件，**不能作为编译入口**（报错）。

`-o <file>` / `--output <file>` 可选：指定输出文件名（当前**接收并预留**；默认输出名规则随代码生成阶段定义，见 §6）。

**当前行为（build 流程）**：

1. **入口路径解析**：`resolveBuildEntry` 确认入口形态——`.biu` 文件，或带实现的目录 module（`<dir>/<dir名>.biu`）；包根 module（仅有 `package.yaml`）无实现文件，**不能作为编译入口**（报错）。错误消息：非 `.biu` 文件「入口模块必须是 .biu 文件或带有实现的目录 module：<path>」；目录缺实现「目录 module 缺少实现文件（<impl>），不能作为编译入口」；不存在「找不到入口模块：<path>」。
2. **包路径与目标 ModulePath**：从入口所在目录**逐级向上**找最近的含 `package.yaml` 的目录为包根（找不到则以入口所在目录为包根）；`parts` = 入口相对包根的分量（文件形态去掉 `.biu` 扩展名；目录形态保留目录名分量，且包根查找从入口的父目录起——避免「目录自身是包根 → parts 为空 → 包根 module 无实现」边界）；`Package.name` 经 `ModuleResolver::readPackageName` 读取（[module.md](module.md) §4/§6）。解析失败（非法段——如 `my-file` 的 `-` 非标识符；或 file-wins 严格失败）→ 「biu: 入口模块解析失败：<module>」。
3. **CompileManager 编译**：缓存目录 = 当前工作目录下 `.biu_cache`；构造 `ModuleResolver`（**单参** `libraryPath` = 当前工作目录，**无关键字列表**——段校验仅 `IdentifierRE` 全匹配，见 [module.md](module.md) §6）；基于二者构造 `CompileManager`，依次调用：
   - `clean()`——清理缓存（清空编译记录与队列、重建 `.biu_cache` 目录）；
   - `emit(ModulePath)`——注册入口 module 并启动编译，返回**可等待完成的对象**，随后 `.wait()` 同步等待编译完成（多 module 编译管理、`import` 语句与 macro-import 依赖处理、环检测见 [compile.md](compile.md) §6/§8/§9；import 语义见 [grammar/import.md](grammar/import.md)）。编译产物含 **MLIR 文本**（`CompileResult::mlir`，`generateIR` 生成）——目前只在内存中，尚未落盘；
   - `link(ModulePath, output)`——链接输出可执行文件（当前为**校验 stub**：仅确认入口已编译，不写入文件）。
4. **编译错误传播**：词法/语法解析失败、编译器注释格式错误（「编译器注释格式错误：…」，见 [compile.md](compile.md) §6.4）、语义检查失败（如「macro 语句必须在文件根 block 下」「import 模块解析失败：…」「import 变量不存在：…」）、macro-import 依赖成环（「import 循环依赖：<a> -> <b>」）等均经 `CompileManager` 抛 `runtime_error`（错误文本与原异常一致），统一输出 `biu: <what>` 到 stderr、退出码 1。

**可执行文件生成未实现**（[roadmap.md](roadmap.md) §1「build 产物生成（可执行文件、默认输出名）」）。

---

## 4. 退出码与错误格式

| 退出码 | 含义 |
|---|---|
| 0 | 成功（`pkg init` 创建 `package.yaml`；`build` 解析通过；`--help` / `--version`） |
| 1 | 错误：参数错误（未知参数 / 缺必选参数 / 未知子命令）、`package.yaml` 已存在、找不到入口 module、目录 module 缺实现文件、入口 module 解析失败（非法段 / file-wins 严格失败）、词法 / 语法解析失败、编译器注释格式错误（`#biu:macro` 指令格式非法）、语义检查失败（macro 语句不在文件根 block 下）、macro-import 依赖成环 |

错误统一输出到 **stderr**，格式 `biu: <原因>`（子命令上下文内为 `biu pkg: <原因>`；解析错误带 `文件:行:列` 定位）。参数错误附 `（--help 查看用法）`。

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
解析通过：demo.biu；可执行文件生成未实现（见 docs/roadmap.md）

$ biu build lib/vec -o vec
解析通过：lib/vec（-o vec 已接收）；可执行文件生成未实现（见 docs/roadmap.md）

$ biu pkg init bad-name            # 名字原样写入，不做校验；非法名由消费层 resolve 期拒绝
已初始化 package 'bad-name'（package.yaml）
$ cat package.yaml
name: bad-name

$ biu pkg init import              # 关键字名同样原样写入（关键字不构成限制，消费层按普通标识符解析）
已初始化 package 'import'（package.yaml）

$ biu build imp.biu                    # imp.biu 内容：#biu:macro lib.vec（resolve 失败静默跳过）
解析通过：imp.biu；可执行文件生成未实现（见 docs/roadmap.md）

$ biu build lib/empty
biu: 目录 module 缺少实现文件（lib/empty/empty.biu），不能作为编译入口

$ cat package.yaml                     # 包内构建：包根 = package.yaml 所在目录
name: pkg
$ cat foo.biu
pass
$ biu build foo.biu                    # 编译后在工作目录生成 .biu_cache 缓存目录
解析通过：foo.biu；可执行文件生成未实现（见 docs/roadmap.md）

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
```

---

## 6. 留空清单

> 按 [roadmap.md](roadmap.md) §8 维护约定：留空事项先在规格文档标注，再在 roadmap 登记。

| 事项 | 本文件位置 | roadmap 登记 |
|---|---|---|
| build 产物生成（可执行文件；默认输出名规则） | §3 | roadmap §1「build 产物生成（可执行文件、默认输出名）」 |
| link 可执行文件写入 | §3（link 校验 stub） | roadmap §1「build 产物生成（可执行文件、默认输出名）」 |
| `.biu_cache` 中间结果落盘 | §3（目录已创建，内容未落盘） | roadmap §1「.biu_cache 落盘」 |
| 宏入口注入（macro-import 依赖流程已实现，宏规则注入未实现） | §3（依赖流程已实现，宏入口注入未实现） | roadmap §1「macro-import 语句格式」 |
| CLI 其他功能（后续子命令 / 选项） | §1 | roadmap §1「CLI 其他功能（后续子命令）」 |
