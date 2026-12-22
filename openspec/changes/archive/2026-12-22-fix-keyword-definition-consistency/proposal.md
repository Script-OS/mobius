# Proposal

## Why

Mobius 的编译器实际 `keywordSet` 与语言参考已经一致地定义了 35 个保留关键字，但 VSCode 的 TextMate 语法表仍缺少 `self`，`docs/grammar/` 及 `docs/PROJECT_OVERVIEW.md` 中的多个“当前关键字”说明、宏文法示例和 token 输出仍停留在旧快照：它们把 `block` 当作普通标识符，只列出部分关键字，或遗漏 `self`。这会让作者、插件用户和贡献者看到不同的关键字定义，也会掩盖后续新增关键字的回归。

## What Changes

- 保持当前 35 个保留关键字的语言语义不变，不新增、删除或重命名关键字，也不重构编译器中分散的关键字注册机制。
- 修复 VSCode TextMate grammar 的 keyword 正则，补上 `self`；把扩展的 manifest 测试从抽查子集改为对完整 35 个关键字的断言。
- 在编译器测试中新增完整 `keywordSet` 断言，使编译器实际关键字集合与权威 35 词表不一致时能够失败。
- 同步实现文档中的当前关键字定义：完整列出 35 个词，纠正 `block` 为关键字的描述，修正宏文法中的 `Keyword("block")`、示例 token 输出及关键字注册/数量摘要。
- 清理源码和测试中仍按旧词表或“`block` 是普通标识符”描述的过时注释；保留 `docs/grammar/loop.md` 中明确说明历史变化的内容。
- 不修改语言参考中已经正确的 35 词表，不改变编译器、运行时、CLI、ABI 或打包行为。

## Capabilities

### New Capabilities

- `keyword-definition-consistency`: 定义编译器、语言参考、实现文档、VSCode TextMate grammar 与回归测试对当前保留关键字集合的一致性要求。

### Modified Capabilities

_无。_

## Impact

- VSCode 插件：`tools/vscode/syntaxes/mobius.tmLanguage.json`、`tools/vscode/test/manifest.test.ts`。
- 测试：`test/compile_test.cpp` 的 keywordSet 全量回归测试，以及相关测试/源码注释。
- 实现文档：`docs/grammar/tokenizer.md`、`docs/grammar/macro.md`、`docs/grammar/var.md`、`docs/module.md`、`docs/compile.md`、`docs/grammar/parser.md`、`docs/PROJECT_OVERVIEW.md`。
- 语言参考无需修改；本次不新增关键字，也不改变 `block`、`self`、`Self` 的既有语义。
