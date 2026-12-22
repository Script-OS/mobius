# Tasks

## 1. Raw AST comment preservation

- [x] 1.1 增加注释数据类型与原始 AST 根节点的注释集合，为 `CompileContext::parseTopLevel` 增加默认关闭的可选注释保留参数；验证默认模式 AST 行为不变、开启模式可通过测试检查注释集合。
- [x] 1.2 实现 tokenizer / TokenStream 的注释事件收集：覆盖文件头 `#biu:`/`#!`、独立注释行、行尾注释、块头冒号后注释与文件尾注释；记录原文、行/列和 trailing 归属，按源码位置去重并保证回溯重读不重复；验证解析成功/失败、注释顺序与 AST 结构不变。
- [x] 1.3 更新 `docs/grammar/parser.md`、`docs/grammar/tokenizer.md`、`docs/compile.md` 的原始解析/注释 API 说明，并确认文档示例与新增解析器测试一致。

## 2. Formatter core

- [x] 2.1 新增格式化器核心 API：以注释保留模式解析并校验源码，重置 token 流后渲染，输出前重新解析验证；验证语法错误时返回错误且不产生格式化结果。
- [x] 2.2 实现 4 空格缩进与 token 级规范空白规则（运算符、逗号、括号/花括号、成员访问、调用/类型特化、一元/二元、声明头与块头），不重写 token 文本、不重排语句、不自动折行；用 `grammar_test/` 的 `.biu` 语料验证 token 序列不变且输出可解析。
- [x] 2.3 实现注释保留与空行处理：行尾/独立行注释的原文、顺序和归属；不自动插入空行；保留内部原有空行、连续空行合并为一个、删除文件首尾空行；验证注释与空行测试场景。
- [x] 2.4 增加幂等性与往返测试（二次格式化字节一致、注释不丢失），并创建/更新 `docs/formatting.md`，记录格式规则、空行保留/压缩规则、注释规则和 CLI 交互；验证 `grammar_test/` 全量格式化可解析且二次运行无变化。

## 3. CLI `biu fmt`

- [x] 3.1 在 CLI 注册 `fmt <path>` 子命令，实现目标解析与默认原地格式化单文件；验证单文件路径、`.biu` 扩展约束及原有 `pkg`/`build` 命令解析不回归。
- [x] 3.2 实现目录递归：处理所有 `.biu`、跳过隐藏目录与 `.biu_cache`、稳定顺序、单文件失败继续处理其他文件并最终非零退出；验证目录遍历、跳过规则和部分失败测试。
- [x] 3.3 实现 `--check` 与 `--stdout`：互斥校验、`--check` 不写文件并报告变化/退出码、`--stdout` 仅单文件且输出格式化源码；验证差异/无差异、目录拒绝、互斥参数与 stdout 字节内容测试。
- [x] 3.4 实现原地写回的原子替换与权限/失败保护：仅内容变化时写入、失败保持源文件不变；验证写入失败路径、文件权限和失败后字节不变测试。
- [x] 3.5 更新 `docs/cli.md` 的 `biu fmt` 用法、选项、退出码和示例，并确认 CLI 测试与文档一致。

## 4. Integration and verification

- [x] 4.1 更新 `docs/roadmap.md` 与 `docs/PROJECT_OVERVIEW.md` 的 CLI/格式化/测试计数说明，确认文档数字与实际测试文件一致。
- [x] 4.2 重新 configure/build 并运行全量 ctest 与 OpenSpec 严格校验；验证既有解析、构建、运行时和 CLI 用例全部通过。

## Workflow follow-up

- 实现与审查完成后使用 `/opsx:archive` 归档本 change。
