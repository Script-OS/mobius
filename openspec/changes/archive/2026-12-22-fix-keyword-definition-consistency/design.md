# Design

## Context

动机见 `proposal.md`；行为契约见 `keyword-definition-consistency` delta spec。

当前一致性审计的结果：

- 编译器实际保留关键字集合为 35 个；它与语言参考的[词法表](../../../language-reference/src/lexical-structure.md)及[关键字附录](../../../language-reference/src/appendix/keywords-and-operators.md)完全一致。
- 编译器关键字由各 `init*` 装配器分别向共享 `keywordSet` 插入：宏文法、`commonExp`、`pass`、变量/导入/控制流/循环/函数/返回/异常/枚举/接口/类/引用等装配点共同形成完整集合。没有集中的关键字数组。
- VSCode 的 TextMate keyword 正则包含 34 个词，缺少小写 `self`；扩展测试仅抽查 9 个关键字。
- 实现文档存在多处旧快照：`docs/grammar/tokenizer.md` 仍把当前词表写成 13 个词并称 `block` 不是关键字；`docs/grammar/macro.md` 的宏文法、说明和实测 token 输出仍使用 `Identifier("block")` / `<Word,0> block`；`docs/grammar/var.md`、`docs/module.md`、`docs/compile.md`、`docs/grammar/parser.md`、`docs/PROJECT_OVERVIEW.md` 及部分源码/测试注释也有旧词表、旧数量或遗漏 `self` 的说明。
- `docs/grammar/loop.md` 已正确说明 `block` 是新增关键字，并保留了“此前是普通标识符”的历史说明；该历史说明本身正确，不应删除。

## Goals / Non-Goals

**Goals:**

- 以编译器实际 35 词集合和语言参考为基准，修复静态插件、实现文档和注释，使它们表达同一套当前关键字定义。
- 用编译器完整集合测试和 VSCode grammar 完整集合测试阻止集合漂移。
- 保持语言行为、现有关键字语义和语言参考词表不变。

**Non-Goals:**

- 不新增、删除或重命名关键字，不改变 `block`、`self`、`Self` 或运算符关键字的语义。
- 不重构/集中化编译器的关键字装配，也不引入由源文件生成文档或 grammar 的流程。
- 不修改 `language-reference/src/` 中已经正确的 35 词定义。
- 不新增 Markdown 解析式文档测试；文档同步通过实现任务和人工/grep 验证。
- 不重写 `docs/PROJECT_OVERVIEW.md` 的完整历史里程碑，只修正其中作为“当前实现”陈述的关键字信息。

## Decisions

### 1. 以 35 词表为权威，不做关键字装配重构

保留当前各 grammar 装配器自行插入关键字的机制，避免把语言词法表与语法装配解耦带来新的生命周期和初始化顺序问题。编译器和语言参考已经一致，因此本次只把其余产物同步到该集合，并增加断言。

备选方案是把 35 个词集中到一个数组，再由各装配器消费；这能减少声明重复，但会改动多个初始化文件并扩大回归范围。本次已选定只做一致性修复，因此不在范围内。

### 2. 编译器回归测试放在 `Compile` 测试组

在 [test/compile_test.cpp](../../../test/compile_test.cpp) 新增一个 `Compile.KeywordSetExact` 用例：

- 使用现有 `makeCtx("")` 或等价上下文构造方式获得完整装配后的 `CompileContext`；
- 将 `ctx.keywords` 与一个包含 35 个词的 `std::set<std::u8string>` 做精确比较（并断言大小为 35）；
- 测试不依赖文档解析，直接验证编译器实际集合，因此当前值来自 `keywordSet`，而不是代码注释。

这个测试会在未来新增/删除关键字而忘记同步权威表/插件/文档时暴露差异。其硬编码列表是预期行为，不是重复定义；后续修改关键字时必须同步更新。

### 3. VSCode 静态 grammar 与完整集合测试

在 [tools/vscode/syntaxes/mobius.tmLanguage.json](../../../tools/vscode/syntaxes/mobius.tmLanguage.json) 的 `repository.keywords` 正则中加入 `self`，使其覆盖语言参考列出的 35 个词。

扩展 [manifest.test.ts](../../../tools/vscode/test/manifest.test.ts) 的 grammar 测试：从 `repository.keywords.patterns[0].match` 中提取 `(?:...)` 内的 `|` 分隔词项，排序后与测试内 35 词预期集合比较，而不是只做 `includes` 抽查。这样能同时发现缺词和多词。`self` 与 `Self` 必须分别按关键字处理；`async`、`yield`、`super`、`stmt`、`inf` 等非关键字不得进入该集合。

### 4. 实现文档按“当前实现描述”同步，保留正确的历史说明

逐类修正：

- `docs/grammar/tokenizer.md`：将两处“当前词表”更新为 35 个词及正确注册来源；删除 `block` 不是关键字的错误断言；保留 `stmt`、`None`、`inf` 等非关键字说明，并把 `block` 加入关键字说明。
- `docs/grammar/macro.md`：`macro_block` / `macro_block_add` 文法和实现索引改用 `Keyword("block")`；token 示例输出改用 `<Word,1> block`；关键字注册说明补上 `block`、`self` 及其他装配器来源，不再称 `block` 为普通标识符。
- `docs/grammar/var.md`：用仍为普通标识符的词（例如 `stmt` / `None`）替换 `Identifier("block")` 的对比示例，或直接说明 `block` 当前已是关键字。
- `docs/module.md`：把“关键字词表（`macro`、`pass`、`import`）”改为当前完整集合的引用/准确摘要，保持“模块名段不做关键字限制”的既有规则不变。
- `docs/compile.md`、`docs/grammar/parser.md`：修正 `initCommonExp` 注册 `not`/`is`/`and`/`xor`/`or`/`await`/`Self`/`self`（8 个）以及 `initMacrosStmt` 注册 `macro`/`block`/`import` 等说明；列出语句装配器关键字时补全遗漏。
- `docs/PROJECT_OVERVIEW.md`：修正作为当前实现陈述的关键字原子、`commonExp` 关键字数量和宏文法词表；不重写历史里程碑的大段记录。
- `docs/grammar/loop.md`：保留正确历史说明（`block` 此前是普通标识符，现为关键字），无需修改。

### 5. 源码与测试注释同步到实际词表

修正那些把旧词表当事实的注释，特别是：

- `src/biuc/macro.hpp` 中 `macro_block` / `macro_block_add` 的 `Identifier("block")` 注释；
- `src/biuc/compile.hpp` 中 `commonExp` 关键字原子的注释；
- `test/compile_test.cpp`、`test/macro_test.cpp`、`test/common_exp_test.cpp`、`test/grammar_test_util.hpp` 中旧词表、旧数量和 `block` subtype 0 的注释。

行为代码本身不改；这些注释用于说明现有装配，应和新增测试及修正后的文档一致。

### 6. 不新增文档自动解析测试

本次用户选定“同步文档/注释/插件并补回归测试”，测试目标是编译器实际集合和 VSCode grammar 全量集合。Markdown 中同时存在历史说明（例如 `loop.md` 的“block 此前是普通标识符”）和当前说明，机械解析容易产生假阳性；本次不引入文档解析器。文档同步通过具体文件修改、grep 检查和相关测试验证。

## Risks / Trade-offs

- [35 词列表硬编码在编译器测试和 VSCode 测试中，未来新增关键字需要同步多个位置] → 这是有意设置的回归保护；变更关键字时测试失败会提醒同步，必要时后续再设计集中生成机制。
- [VSCode 正则抽取实现可能脆弱] → 在测试中按现有 `(?:... )` 结构提取并以排序后的集合比较；若正则结构调整，测试应显式失败并更新测试，而不是静默跳过。
- [文档仍有历史说明，grep 会命中“block 此前是普通标识符”] → 只检查“当前/不是关键字”等断言，保留 `loop.md` 的明确历史说明。
- [实现文档仍可能在未来再次漂移] → 本次以语言参考为权威并更新所有已知旧快照；后续新增关键字时应按同一变更同步文档/注释/语法表，编译器与 VSCode 测试提供基础保护。
- [不集中化意味着关键字仍由多个初始化器注册] → 当前集合与语言参考一致且已由完整测试锁定；不在本次引入架构重构。

## Migration Plan

没有运行时、ABI、CLI 或数据格式迁移。合并后：

1. 修复后的 VSCode grammar、文档和注释随构建/测试提交。
2. 运行 `cmake --build build-release -j 4` 与完整 CTest，确认新增的编译器 keyword 集合测试通过。
3. 运行 `npm --prefix tools/vscode test`，确认 grammar 全量测试通过；按需运行扩展构建/打包验证。
4. 不修改已正确的语言参考词表；回滚仅需撤回本次文档/注释/grammar/测试改动。
