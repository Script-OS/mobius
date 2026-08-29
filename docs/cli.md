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
biu build <module> [-o <file>]      # 编译入口 module（默认生成可执行文件；当前实现到解析阶段）
```

版本号 **0.1.0**：`biu --version` / `-v` 输出 `0.1.0`。`biu --help` 与 `biu <子命令> --help` 打印用法并以退出码 0 结束。

其他功能（后续子命令 / 选项）后续补充，留空项登记 [roadmap.md](roadmap.md) §1（见 §6）。

---

## 2. `pkg init <name>`：初始化 package

在当前工作目录下创建 `package.yaml`（package 根标志，格式见 [module.md](module.md) §4；当前仅写入 `name` 字段）：

```
name: <name>
```

`<name>` 必选 positional 参数（缺失报参数错误，退出码 1）。**不做 name 校验**：所给名字原样写入 `package.yaml` 的 `name` 字段（`bad-name`、关键字 `pass` / `import` 等均可）。非法名（非标识符段 / 关键字）在**消费层** resolve 期由 `ModuleResolver::isValidSegment` 拒绝（[module.md](module.md) §1/§6）。

`package.yaml` 已存在 → 报错且**不覆盖**（原内容保留）。

---

## 3. `build <module> [-o <file>]`：编译

`<module>` 必选 positional 参数：入口模块文件路径（相对工作目录解析），两种形态（[module.md](module.md) §2）：

- **`.biu` 文件**：扩展名为 `.biu` 的普通文件；
- **目录 module**：目录，且存在实现文件 `<dir>/<dir名>.biu`；仅有 `package.yaml` 的包根 module 无实现文件，**不能作为编译入口**（报错）。

`-o <file>` / `--output <file>` 可选：指定输出文件名（当前**接收并预留**；默认输出名规则随代码生成阶段定义，见 §6）。

**当前行为**：解析入口 module 到词法 + 语法阶段（`CompileContext` 构造 + `parseTopLevel`，[compile.md](compile.md) §2）并报告错误；随后执行 **transform 管线**（`CompileContext::runTransforms`，[compile.md](compile.md) §5）——语义检查阶段经 `transforms` 表注册的规则（四条内置 macro 语句规则）仅校验 macro 语句位于文件根 block 下（直接 parent 为文件根 block、祖父 rule 为 `builtin/moduleRoot`——`parseTopLevel` 返回的包装根，见 [compile.md](compile.md) §2；否则报「macro 语句必须在文件根 block 下」；不再登记——宏注册运行期经模块 macro 入口 `biu_module$macro$*` 进行，见 [compile.md](compile.md) §6.2）；macro-import 包名段合法性由**解析层**覆盖——关键字恒为 subtype-1、`qualified_name` 只消费 subtype-0 标识符，含非标识符字符（如 `bad-name` 的 `-` 拆为 Symbol）同样不匹配，故关键字段 / 非法名包名均在解析期即失败（`block parse failed.`，见 [macro.md](grammar/macro.md) §2.8）。**可执行文件生成未实现**（[roadmap.md](roadmap.md) §1「build 产物生成（可执行文件、默认输出名）」）。

---

## 4. 退出码与错误格式

| 退出码 | 含义 |
|---|---|
| 0 | 成功（`pkg init` 创建 `package.yaml`；`build` 解析通过；`--help` / `--version`） |
| 1 | 错误：参数错误（未知参数 / 缺必选参数 / 未知子命令）、`package.yaml` 已存在、找不到入口 module、目录 module 缺实现文件、词法 / 语法解析失败、语义检查失败（macro 语句不在文件根 block 下） |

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

$ biu pkg init import              # 关键字名同样原样写入（消费层覆盖）
已初始化 package 'import'（package.yaml）

$ biu build imp.biu                    # imp.biu 内容：macro import lib.vec
解析通过：imp.biu；可执行文件生成未实现（见 docs/roadmap.md）

$ biu build lib/empty
biu: 目录 module 缺少实现文件（lib/empty/empty.biu），不能作为编译入口
```

---

## 6. 留空清单

> 按 [roadmap.md](roadmap.md) §8 维护约定：留空事项先在规格文档标注，再在 roadmap 登记。

| 事项 | 本文件位置 | roadmap 登记 |
|---|---|---|
| build 产物生成（可执行文件；默认输出名规则） | §3 | roadmap §1「build 产物生成（可执行文件、默认输出名）」 |
| CLI 其他功能（后续子命令 / 选项） | §1 | roadmap §1「CLI 其他功能（后续子命令）」 |
