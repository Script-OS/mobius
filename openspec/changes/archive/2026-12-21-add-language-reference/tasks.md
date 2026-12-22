# Tasks

> 写作语言约定：所有正文、章节标题、导航、状态与术语说明使用简体中文；代码、关键字、类型名、命令、错误原文和必要英文术语保留源码原文。

## 1. 文档项目骨架与搜索

- [x] 1.1 建立独立 mdBook + Pagefind 项目：创建 `language-reference/book.toml`（标题 `Mobius 语言参考`、`language = "zh-CN"`、关闭 mdBook 内置搜索）、`language-reference/package.json`/`package-lock.json`（固定 Pagefind 开发依赖，构建脚本依次运行 mdBook 和 Pagefind）、中文 `language-reference/README.md`（mdBook/Node/npm 前置条件、构建与 HTTP 预览命令、与 `docs/` 的分工、中文写作约定和语言行为变更同步规则）、`language-reference/src/SUMMARY.md` 与最小中文 `src/introduction.md` 占位页；在根 `.gitignore` 中加入 `language-reference/book/` 与 `language-reference/node_modules/`。验证：在仓库根运行 `npm --prefix language-reference ci` 和 `npm --prefix language-reference run build` 成功；生成页面含 `<html lang="zh-CN">` 且 `book/pagefind/` 搜索索引存在；`git status` 不显示生成的 `book/` 或 `node_modules/`；`docs/` 未被移动或改写。
- [x] 1.2 完成中文 `src/introduction.md`：说明参考针对 Mobius 0.1.0、与 `docs/` 的分工、`必须/不得/应当/可以` 等规范性用语、EBNF 与代码/示例记法、全书阅读顺序，并明确正文使用简体中文、代码和必要英文术语保留原文。验证：执行文档构建入口成功；检查引言页包含上述内容并可从站点首页进入。
- [x] 1.3 集成 Pagefind 搜索界面：通过 mdBook 主题覆盖或附加静态资源，在关闭 mdBook 内置搜索后提供 Pagefind 官方 UI，使用中文搜索文案与站点相对资源路径，确保用户可在站点中搜索中文词语和英文标识符。验证：构建后通过静态 HTTP 服务打开站点，在浏览器中分别搜索中文词（如“类型系统”）和英文标识符（如 `class`）并进入结果页面；搜索提示/按钮为中文，Pagefind 资源随站点加载。

## 2. 核心语法章节

- [x] 2.1 用简体中文编写 `src/lexical-structure.md` 并加入 `SUMMARY.md`：覆盖源码编码、缩进与行结构、注释、标识符/关键字/保留字、字符串/整数/浮点/集合与函数类型字面量的词法规则、运算符与标点，以及编译器注释与普通注释的边界。验证：文档构建入口成功；至少一个完整示例用当前 `biu` 编译并运行成功。
- [x] 2.2 用简体中文编写 `src/types.md` 并加入 `SUMMARY.md`：覆盖类型系统总览、类型表达式、`Any`/`None`、内建类型分类、函数类型、类型特化与类型变量、类/接口/枚举类型、扩展/兼容关系、`is` 与类型检查的用户规则。验证：文档构建入口成功；示例用当前 `biu` 编译并运行成功。
- [x] 2.3 用简体中文编写 `src/expressions.md` 并加入 `SUMMARY.md`：覆盖表达式求值、字面量与原子、命名参数调用、成员/下标访问、类型特化、运算符优先级与结合性、比较/逻辑/类型判断、`ref` 以及运算符重载的调用语义和已知限制。验证：文档构建入口成功；至少一个完整示例用当前 `biu` 编译并运行成功。
- [x] 2.4 用简体中文编写 `src/statements.md` 并加入 `SUMMARY.md`：覆盖块与词法作用域、`let`/`const`、赋值、表达式语句、`pass`、`if`/`elif`/`else`、`while`/`for`/`block`、标签与 `break`/`continue`、`return` 的语法与执行规则。验证：文档构建入口成功；控制流示例用当前 `biu` 编译并运行成功。
- [x] 2.5 用简体中文编写 `src/error-handling.md` 并加入 `SUMMARY.md`：覆盖 `raise`、`try`/`except`/`finally`、异常对象与 `as`、传播/重抛、入口异常边界和当前 trace 限制。验证：文档构建入口成功；异常处理示例用当前 `biu` 编译并运行成功。

## 3. 声明与模块章节

- [x] 3.1 用简体中文编写 `src/functions.md` 并加入 `SUMMARY.md`：覆盖 `def` 声明、参数/类型约束/默认值、返回类型、类型特化参数、函数值调用、闭包捕获、装饰器的求值与应用顺序，以及当前限制。验证：文档构建入口成功；闭包/装饰器示例用当前 `biu` 编译并运行成功。
- [x] 3.2 用简体中文编写 `src/classes.md` 并加入 `SUMMARY.md`：覆盖 `class`/`mixin`、成员种类与可见性、实例化与 `__init__`、`super`、`classmethod`、装饰器、运算符重载与类成员合并规则。验证：文档构建入口成功；类示例用当前 `biu` 编译并运行成功。
- [x] 3.3 用简体中文编写 `src/interfaces-and-enums.md` 并加入 `SUMMARY.md`：覆盖 `interface` 的声明、成员约束、结构式判定与 `is`，以及 `enum`、枚举项、符号和当前访问限制。验证：文档构建入口成功；接口/枚举示例用当前 `biu` 编译并运行成功。
- [x] 3.4 用简体中文编写 `src/modules-and-packages.md` 并加入 `SUMMARY.md`：覆盖 package/module 命名与解析、`package.yaml`、模块公开名、四种 `import`/`from` 形式、别名、只读绑定、模块初始化与导入错误语义。验证：文档构建入口成功；多模块或 package 示例按当前 `biu` 的构建入口运行成功。

## 4. 执行与内建类型章节

- [x] 4.1 用简体中文编写 `src/execution-and-runtime.md` 并加入 `SUMMARY.md`：覆盖源码到可执行文件/JIT 的用户可见执行模型、模块入口与初始化顺序、程序参数、未捕获异常入口行为、对象/值语义、GC 可见约束和单线程模型；不描述内部 C ABI 或布局。验证：文档构建入口成功；示例用当前 `biu` 的构建/运行入口验证。
- [x] 4.2 用简体中文编写 `src/builtin-types.md` 并加入 `SUMMARY.md`：覆盖 `None`/`Any`/`Bool`/`Int`/`Float`/`Str`/`List`/`Dict`/`Set`/`Exception` 及函数/类/接口/枚举等语言级内建类型，说明公开操作、转换和迭代协议；不展开 `biu_*` 内部接口和完整库方法目录。验证：文档构建入口成功；每类核心操作的示例用当前 `biu` 验证。

## 5. 附录

- [x] 5.1 用简体中文编写 `src/appendix/grammar.md` 并加入 `SUMMARY.md`：以 EBNF 汇总词法、表达式、语句、声明、类和模块的语法，不使用 `macro stmt` 等实现内部记法。验证：文档构建入口成功；对照语法文档与测试核对关键产生式和示例。
- [x] 5.2 用简体中文编写 `src/appendix/keywords-and-operators.md` 与 `src/appendix/glossary.md` 并加入 `SUMMARY.md`：列出关键字/保留字、运算符及优先级、用户可见术语及中英文对照。验证：文档构建入口成功；表格与正文、源码常量一致。
- [x] 5.3 用简体中文编写 `src/appendix/feature-status.md` 并加入 `SUMMARY.md`：汇总未实现、实验性、部分实现和有已知限制的语言构造，说明本参考的覆盖边界。验证：文档构建入口成功；对照 `docs/roadmap.md`、相关规格和源码确认状态；正文不把这些构造描述为稳定能力。

## 6. 集成验证

- [x] 6.1 全量验证：从仓库根运行 `npm --prefix language-reference run build`，确认有效构建入口同时生成 mdBook 页面和 Pagefind 索引；通过静态 HTTP 服务打开站点，确认 `SUMMARY.md` 中每个章节都有中文页面、无占位内容，目录/侧栏导航可用，Pagefind 搜索中文词语和英文标识符都能返回结果且 Pagefind UI 为中文；检查所有完整可执行示例使用当前 `biu` 编译/运行成功；确认正文、导航、状态与术语说明为简体中文（代码/关键字/必要英文术语除外），`docs/` 未变更，`language-reference/book/` 与 `node_modules/` 被忽略，没有把站点加入 CMake 安装或 `.deb`。验证：上述构建、浏览器搜索、示例执行和 `git status --short` 检查逐项通过。

## Workflow follow-up

- 实现与验证完成后按项目流程审阅并归档本 change。
