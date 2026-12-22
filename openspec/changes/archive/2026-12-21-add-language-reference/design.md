# Design

## Context

现有 `docs/` 是约一万行的实现资料，主题包括 tokenizer/parser 框架、`$IR`、MLIR 生成、运行时 C 对象布局、GC、LSP、LLDB 和 VSCode 集成。它没有面向语言使用者的章节结构，也没有独立的文档站点；仓库目前没有 README、静态站点配置或 CI，文档仍是普通 Markdown。

语言参考需要与 `docs/` 分工：`docs/` 保存实现细节，语言参考只描述用户可见的语法、类型、语义和运行行为。参考正文使用简体中文，使用与源码一致的英文关键字、类型名和标识符，必须支持中文词与英文标识符的联合检索。内容以当前 0.1.0 的实现为边界，并从源码、测试和现有规格中核对；不把 roadmap 中未实现的能力写成稳定特性。

环境已安装 `mdbook` v0.4.18 和 Node.js；Pagefind 作为文档开发的 npm 依赖引入。mdBook 的内置搜索对中文分词较弱，因此采用 mdBook 生成页面、Pagefind 建立静态搜索索引的方案。参见 `proposal.md` 与 `specs/language-reference/spec.md`。

## Goals / Non-Goals

**Goals:**

- 用 mdBook + Pagefind 承载语言参考：mdBook 生成书籍式静态 HTML，Pagefind 提供中文搜索索引和搜索界面。
- 按常规语言参考结构覆盖 Mobius 0.1.0 已实现的语言表面。
- 保证标题、正文、章节导航、状态说明和术语解释为简体中文，同时保留英文代码标识符的检索能力。
- 让语言示例与当前编译器的实际行为一致，并明确区分稳定、实验性和未实现特性。
- 保持与 `docs/` 的清晰边界，不改动现有实现文档。

**Non-Goals:**

- 不建立完整的内置库/标准库 API 手册；只覆盖语言语义所需的内建类型和操作。
- 不把 CLI、调试器、LSP、VSCode、编译管线、运行时布局或 GC 实现写进语言参考。
- 不实现新的语言特性，不修复编译器行为，不把 roadmap 的未实现项写成规范。
- 不建立 GitHub Pages/CI 自动发布、分版本文档站点或英文/双语版本；这些可在后续变更中处理。
- 不引入搜索后端或外部搜索服务；搜索只在构建时生成并随静态站点分发。
- 不在本变更中重做代码语法高亮；初版使用 mdBook 默认代码块呈现，`biu` 高亮可后续补充。

## Decisions

### 1. 文档工具：mdBook + Pagefind

| 工具 | 优点 | 代价 / 限制 | 结论 |
|---|---|---|---|
| **mdBook + Pagefind** | Markdown 书稿和目录/侧栏/主题完整；Pagefind 对中文进行分词，生成静态搜索索引；不依赖搜索服务 | 文档构建增加 Node/npm 和自定义搜索界面；需区分 mdBook 构建与 Pagefind 索引步骤 | **选用** |
| mdBook（仅内置搜索） | 工具最少、已安装 | 内置搜索对中文分词较差，不能满足中文参考的处理体验 | 不选用 |
| Sphinx + MyST | 成熟的交叉引用、索引、术语表和 HTML/PDF 输出 | 需引入 Python 文档依赖；中文搜索和主题仍需额外配置；配置偏重 | 后续如需要多格式/自动索引/API 文档再评估 |
| MkDocs + Material | Markdown 友好、站点主题成熟 | 同样需要 Python 依赖，中文分词搜索仍需插件或替换；增加维护面 | 不选用 |
| Astro Starlight + Pagefind | 现代文档站点，内置 Pagefind 和组件化页面 | 需要完整的 Node/Astro 文档站点工具链；对当前“写一本参考书”的目标偏重 | 仅在需要组件化站点或更多交互时考虑 |
| 纯 Markdown | 零工具、零构建 | 没有站点导航、搜索和统一主题 | 不选用 |

选择 mdBook + Pagefind 的核心理由是：语言参考天然是“书”，mdBook 的 Markdown/SUMMARY 结构适合分层章节；Pagefind 作为构建后索引器，能在不改变 Markdown 源和目录结构的前提下补足中文分词搜索。需要接受 Node/npm 文档工具链和少量自定义主题工作。

### 2. Pagefind 集成与构建流程

- `language-reference/book.toml` 设置 `language = "zh-CN"`，并关闭 mdBook 内置搜索（`[output.html.search] enable = false`）。
- 文档目录维护 `package.json` 与 `package-lock.json`，将 Pagefind 固定为开发依赖；构建脚本依次执行 mdBook 构建和 `pagefind --site book`。
- 通过 mdBook 主题覆盖或附加静态资源接入 Pagefind 官方 UI：搜索结果入口、资源加载和必要的样式放在 `language-reference/theme/`（或等价静态资源）中，资源路径使用站点相对路径；Pagefind UI 使用中文文案。
- mdBook 与 Pagefind 的运行顺序固定为“先生成 HTML，再由 Pagefind 建立索引”；生成的 `book/pagefind/` 是构建产物，不提交。
- Pagefind 通过站点 `<html lang="zh-CN">` 识别中文并分词；不得把语言元数据改成英文，否则中文切词会退化。
- Pagefind 搜索依赖浏览器通过 HTTP 读取索引，不能保证从 `file://` 直接打开站点可用；README 提供构建后通过静态 HTTP 服务器预览的方式。`mdbook serve` 只用于内容预览，Search 需在 Pagefind 构建后验证。
- 文档构建完全独立于 CMake；不修改 CMake、安装规则或 `.deb`。

### 3. 中文写作约定与语言元数据

- 所有新增文档（包括 `language-reference/README.md`）的标题、说明性正文、章节导航、状态说明和术语解释使用简体中文。
- 代码块、关键字、类型名、标识符、命令、错误原文和必要英文术语保留原文；不得用整段英文替代中文说明。
- 站点标题为 **Mobius 语言参考**，`book.toml` 的 `language = "zh-CN"`，生成页面的 `<html lang>` 为 `zh-CN`；Pagefind 使用中文语言元数据进行索引。
- 引言明确说明本参考面向语言使用者，编译器内部、调试、CLI 等实现资料仍在 `docs/`；`docs/` 不作为参考的章节，也不被移动或改写。
- 维护说明要求：语言行为变更时同步对应参考章节，且保持中文正文约定；示例使用当前 `biu` 验证。

### 4. 源树和章节结构

文档源位于仓库根目录的 `language-reference/`，与 `docs/` 并列：

```text
language-reference/
├─ book.toml
├─ package.json / package-lock.json
├─ README.md
├─ src/
│  ├─ SUMMARY.md
│  ├─ introduction.md
│  ├─ lexical-structure.md
│  ├─ types.md
│  ├─ expressions.md
│  ├─ statements.md
│  ├─ error-handling.md
│  ├─ functions.md
│  ├─ classes.md
│  ├─ interfaces-and-enums.md
│  ├─ modules-and-packages.md
│  ├─ execution-and-runtime.md
│  ├─ builtin-types.md
│  └─ appendix/
│     ├─ grammar.md
│     ├─ keywords-and-operators.md
│     ├─ feature-status.md
│     └─ glossary.md
└─ theme/（Pagefind 搜索入口与必要的样式/脚本）
```

章节顺序和内容范围：

- **引言**：版本 0.1.0、与 `docs/` 的边界、规范性用语、记法约定、阅读顺序。
- **词法结构**：源码编码、缩进块、注释、标识符/关键字、字面量、运算符和标点；编译器注释只作为边界说明，不把内部宏文法当作语言语法。
- **类型与表达式**：类型表达式、类型关系（`is`/扩展/特化）、函数类型、集合字面量、运算优先级、调用/成员/下标/特化、引用语义和运算符重载的用户规则。
- **语句、错误处理与声明**：块/作用域、`let`/`const`、赋值、控制流、`return`、`raise`/`try`/`except`/`finally`、函数/闭包/装饰器、类、接口、枚举。
- **模块与执行**：package/module 解析、导入、模块初始化、执行入口、对象/值语义、GC 的可见约束与单线程模型；不复制运行时 C ABI。
- **内建类型与操作**：`None`/`Any`/`Bool`/`Int`/`Float`/`Str`/`List`/`Dict`/`Set`/`Exception` 等语言级类型及其公开操作、转换和迭代协议；不把 `biu_*` 内部接口和完整库方法目录写进正文。
- **附录**：EBNF 摘要、关键字与运算符、实现状态与未覆盖特性、术语表。

### 5. 与源码/规格保持一致的编辑规则

- 语言参考不自动从 `docs/` 或现有规格生成；它是面向读者的手写参考，内容需要重新组织。
- 以当前源码、测试和 `openspec/specs/` 中的行为契约为准；现有 `docs/` 只作为索引和交叉核对材料。
- 完整可执行示例优先从 `grammar_test/`、`test/` 和实际 `biu` 运行结果中验证；只展示片段时明确标为片段，避免伪装成完整程序。
- 未实现、实验性或有已知限制的语言构造在“实现状态与未覆盖特性”中集中列出，正文不把它们描述成稳定能力。
- 每个语言章节在实现时用当前 `biu` 至少跑一条有代表性的完整示例；文档构建入口必须同时生成 mdBook 页面和 Pagefind 索引。

## Risks / Trade-offs

- [Pagefind 集成依赖 Node/npm 和自定义主题，增加文档构建复杂度] → 将 Pagefind 固定在 `package-lock.json`，只覆盖必要的搜索入口和资源，不重建整套主题；README 明确安装和构建步骤。
- [直接在 `file://` 打开站点时 Pagefind 搜索可能不可用] → 文档要求使用静态 HTTP 服务预览站点，并在验收中通过 HTTP 检查搜索。
- [中文写作和导航文案可能混入英文] → 在规格和逐章任务中固定中文正文约定，最终验收检查正文、导航、状态/术语页和搜索 UI 文案。
- [语言参考可能与快速演进的实现漂移] → 以源码、测试和 openspec 规格为核对来源；维护说明要求语言行为变更时同步对应章节；示例持续用 `biu` 验证。
- [与 `docs/` 内容重叠、读者混淆] → 在目录和引言中明确“语言参考/实现文档”的分工；不移动、不合并 `docs/`，正文不以内部实现作为规范。
- [0.1.0 的部分语言构造只实现了一部分] → 状态附录集中列出实验性/未实现项，正文按已实现行为描述并标注限制，避免把 roadmap 当规范。
- [mdBook 或 Pagefind 版本差异导致构建差异] → README 记录已验证的 mdBook 版本；Pagefind 由 lockfile 固定，后续若引入 CI 再固定 mdBook 版本。

## Migration Plan

- 新建 `language-reference/` 文档源、mdBook 配置、Pagefind 构建配置与搜索界面，逐步加入各语言章节与附录；根 `.gitignore` 增加生成目录和 `node_modules` 目录。
- 使用文档构建入口验证 mdBook 页面和 Pagefind 索引，通过静态 HTTP 服务验证中文/英文搜索，并用当前 `biu` 验证完整示例；现有 `docs/`、CMake 和运行时文件不迁移。
- 回滚时删除 `language-reference/` 及 `.gitignore` 中对应条目即可，不涉及数据、ABI 或安装布局迁移。
