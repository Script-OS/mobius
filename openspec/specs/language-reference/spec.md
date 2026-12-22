# language-reference Specification

## Purpose

为 Mobius 语言使用者提供独立于实现文档、以简体中文撰写、按标准语言参考组织、可构建并用 Pagefind 检索的 0.1.0 语言参考。

## Requirements

### Requirement: 独立文档边界

语言参考 MUST 作为独立文档源树（`language-reference/`）维护，拥有自己的目录、配置和构建入口；现有 `docs/` 实现文档 MUST NOT 被移动、合并进站点或被站点替代。参考引言 MUST 说明语言参考与实现文档的分工。

#### Scenario: 实现文档保持独立

- **WHEN** 仓库包含语言参考和现有 `docs/`
- **THEN** `language-reference/` 是一个独立的文档项目，`docs/` 中的实现文档保持原位且不作为语言参考的章节

#### Scenario: 说明文档边界

- **WHEN** 使用者阅读语言参考的引言
- **THEN** 引言明确说明本参考面向语言使用者，编译器内部、调试、CLI 等实现资料仍在 `docs/`

### Requirement: 语言参考内容覆盖

语言参考 MUST 按常规语言参考组织，覆盖 Mobius 0.1.0 已实现的语言：版本与规范性用语、词法结构、类型系统、表达式、语句与控制流、错误处理、函数/闭包/装饰器、类/接口/枚举、模块与包、程序执行与运行时、语言级内建类型与操作；并 MUST 包含 EBNF 文法摘要、关键字与运算符表以及已实现/未覆盖特性附录。

#### Scenario: 主要语言章节完整

- **WHEN** 使用者查看语言参考目录
- **THEN** 上述主要语言领域均有独立章节，并有引言、版本/规范性用语说明和附录入口

#### Scenario: 使用通用文法记法

- **WHEN** 使用者阅读文法附录
- **THEN** 语法使用 EBNF 等通用参考记法表达，而不是使用编译器内部的宏文法格式

### Requirement: 中文正文与语言元数据

语言参考的标题、说明性正文、章节导航、状态与术语说明 MUST 使用简体中文；代码、关键字、类型名、命令、错误原文和必要英文术语 MAY 保留原文。站点 HTML MUST 声明 `lang="zh-CN"`，Pagefind 索引 MUST 以中文构建并支持中文词语与英文标识符检索。

#### Scenario: 正文和导航为中文

- **WHEN** 使用者阅读语言参考的标题、正文、导航和状态/术语章节
- **THEN** 这些说明性内容使用简体中文，只有代码、关键字、类型名、命令和必要英文术语保留原文

#### Scenario: HTML 与搜索索引为中文

- **WHEN** 构建并检查站点 HTML 和 Pagefind 索引
- **THEN** 页面声明 `lang="zh-CN"`，中文词语和英文标识符都能被检索

### Requirement: 示例与语言版本一致性

语言参考 MUST 只把当前 0.1.0 实际支持的行为描述为稳定语言特性；完整可执行示例 MUST 能用当前 `biu` 编译并运行，未实现或实验性构造 MUST 在状态附录中明确标注且 MUST NOT 被描述为可用。正文 MUST 描述语言级行为，MUST NOT 以内部 AST、`$IR`、运行时 C 布局或私有符号定义语言规则。

#### Scenario: 完整示例可验证

- **WHEN** 检查语言参考中的完整可执行示例
- **THEN** 示例使用当前 `biu` 编译和运行均成功

#### Scenario: 未实现特性有明确状态

- **WHEN** 使用者查阅尚未实现或实验性的语言构造
- **THEN** 状态附录明确标出这些构造，正文不把它们描述为稳定可用特性

#### Scenario: 内部实现不进入用户规范

- **WHEN** 使用者阅读语言规则和类型/值语义
- **THEN** 正文以用户可见的语法和行为表述，不要求了解 `$IR`、运行时 C 布局或私有实现名称

### Requirement: 站点构建与 Pagefind 检索

语言参考 MUST 使用 mdBook 生成静态 HTML 站点，并在构建后使用 Pagefind 建立全文搜索索引、通过 Pagefind UI 提供搜索；mdBook 内置搜索 MUST 关闭。站点 MUST 提供按章节的目录/侧栏导航；仓库 MUST 提供 Node/npm 与文档构建入口说明，MUST NOT 提交生成的站点输出或 Node 依赖目录；站点构建 MUST NOT 依赖 CMake、`biu` 或测试程序。

#### Scenario: 独立构建与搜索索引

- **WHEN** 开发者在未构建 C++ 工程的仓库中执行文档构建入口
- **THEN** 生成 mdBook 静态 HTML 站点和 Pagefind 搜索索引，构建不要求先运行 CMake 或编译 `biu`

#### Scenario: 站点可导航和检索

- **WHEN** 使用者打开生成的站点并搜索中文词语或英文标识符
- **THEN** 可以通过目录/侧栏进入各语言章节，Pagefind 搜索返回对应页面

#### Scenario: mdBook 内置搜索关闭

- **WHEN** 检查生成站点使用的搜索实现和输出
- **THEN** search 由 Pagefind 提供，mdBook 内置搜索未启用

#### Scenario: 生成物不入库

- **WHEN** 构建语言参考后检查版本控制状态
- **THEN** 生成的站点输出和 `node_modules` 被忽略，不产生待提交的文件

### Requirement: 语言参考 GitHub Pages 部署

仓库 MUST 提供独立于 C++ 构建的语言参考部署工作流：推送到 `master` 且 `language-reference/` 或部署工作流文件发生变更时，以及 `workflow_dispatch` 时，使用现有 mdBook 与 Pagefind 构建入口生成站点，并将 `language-reference/book` 部署到 GitHub Pages。部署 MUST NOT 依赖 CMake 或 `biu`，MUST NOT 提交生成站点或 `node_modules`；构建失败 MUST 阻止部署。

#### Scenario: master 上的语言参考变更自动部署

- **WHEN** 变更推送到 `master` 且修改了 `language-reference/` 或语言参考部署工作流
- **THEN** 工作流构建 mdBook 站点和 Pagefind 索引，并将生成的 `language-reference/book` 部署到 GitHub Pages

#### Scenario: 手动部署语言参考

- **WHEN** 维护者通过 `workflow_dispatch` 手动启动语言参考部署工作流
- **THEN** 工作流执行相同的站点构建和 GitHub Pages 部署

#### Scenario: 构建失败不部署

- **WHEN** mdBook 构建、Pagefind 索引或站点构建脚本失败
- **THEN** 工作流失败，且不执行 GitHub Pages 部署

#### Scenario: 部署产物包含静态站点与搜索索引

- **WHEN** 部署成功
- **THEN** GitHub Pages 发布的内容包含生成的 HTML 站点及 Pagefind 搜索索引，不依赖 CMake 构建出的 C++ 产物
