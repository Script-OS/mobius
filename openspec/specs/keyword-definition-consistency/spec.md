# keyword-definition-consistency Specification

## Purpose

为 Mobius 维护当前 35 个保留关键字在编译器、语言参考、实现文档、VSCode 静态语法高亮规则和回归测试中的一致性，避免文档与插件对关键字集合的定义发生漂移。

## Requirements

### Requirement: 保留关键字集合精确一致

Mobius 0.1.0 MUST 只将语言参考列出的 35 个词视为保留关键字。编译器实际保留关键字集合与语言参考的词法结构表、关键字附录 MUST 精确相等，不得多出或缺少词项。`block` 与 `self` MUST 是关键字；未列入该集合的普通名称 MUST NOT 被词法分类为关键字。

#### Scenario: 编译器与语言参考集合一致

- **WHEN** 比较编译器实际保留关键字集合与语言参考的 35 词表
- **THEN** 两者都恰好包含 35 个词，且词项完全相同

#### Scenario: block 与 self 是关键字

- **WHEN** 词汇扫描或解析遇到 `block` / `self`，或尝试把它们用作标识符、成员名或具名实参名
- **THEN** 它们以关键字 token 出现，且不能作为普通标识符使用

#### Scenario: 非关键字不被保留

- **WHEN** 使用 `stmt`、`inf`、`async`、`yield` 等未列入 35 词表的名称
- **THEN** 它们不属于关键字；已有的普通标识符或特殊上下文规则不被改变

### Requirement: 实现文档与示例同步当前关键字定义

实现文档在描述当前关键字集合、关键字注册来源、关键字数量或关键字 token 示例时 MUST 与编译器实际集合和词形一致。相关文档 MUST NOT 继续把 `block` 描述为普通标识符，也 MUST NOT 以“当前词表”口径遗漏 35 词表中的词或 `self`。

#### Scenario: tokenizer 文档给出当前完整集合

- **WHEN** 查阅 `docs/grammar/tokenizer.md` 的关键字词表说明
- **THEN** 它列出当前完整的 35 个关键字，并明确 `block` 属于关键字集合

#### Scenario: 宏文法与示例使用关键字 block

- **WHEN** 检查 `docs/grammar/macro.md` 的宏语句文法和示例 token 输出
- **THEN** `macro block` 按 `Keyword("block")` 描述，示例输出为 `<Word,1> block`，不再使用 `Identifier("block")` 或 `<Word,0> block`

#### Scenario: 摘要文档的关键字注册说明同步

- **WHEN** 检查 `docs/grammar/var.md`、`docs/module.md`、`docs/compile.md`、`docs/grammar/parser.md` 和 `docs/PROJECT_OVERVIEW.md` 中关于当前关键字或注册来源的说明
- **THEN** 说明包含 `self`、`block` 等当前词项和准确数量，不再声称只有旧子集或 `commonExp` 只注册七个关键字

#### Scenario: 历史说明保留

- **WHEN** 阅读 `docs/grammar/loop.md` 中关于 `block` 从普通标识符变为关键字的说明
- **THEN** 该历史说明保留且仍与当前行为一致

### Requirement: VSCode 静态关键字规则覆盖完整集合

VSCode 扩展的静态关键字语法规则 MUST 包含当前 35 个保留关键字的全部词项，包括小写 `self`，且 MUST NOT 把非关键字词分类为关键字。静态规则与编译器语义高亮 MUST 使用同一保留关键字集合。

#### Scenario: 静态关键字规则完整

- **WHEN** 检查 VSCode 扩展的 TextMate keyword 规则
- **THEN** 它精确包含全部 35 个关键字，包括 `self` 与 `Self`

#### Scenario: self 获得关键字高亮

- **WHEN** 在 VSCode 中打开包含 `self` 和 `Self` 的 Mobius 源文件
- **THEN** 两个词都按关键字高亮，`self` 不再作为普通标识符显示

#### Scenario: 非关键字不被静态规则误判

- **WHEN** 静态关键字规则遇到 `stmt`、`inf`、`async`、`yield` 等非关键字名称
- **THEN** 它们不被该规则分类为关键字

### Requirement: 全量集合回归测试

仓库 MUST 提供自动化回归测试，断言编译器实际保留关键字集合精确等于语言参考的 35 词表，并断言 VSCode 静态关键字规则精确覆盖这 35 个词。任一集合新增、缺失或替换而未同步测试时，对应测试 MUST 失败。

#### Scenario: 编译器集合测试

- **WHEN** 运行编译器关键字集合测试
- **THEN** 测试断言实际集合与 35 词表精确相等，而不是只检查若干子集

#### Scenario: VSCode 关键字测试

- **WHEN** 运行 VSCode 扩展 manifest 测试
- **THEN** 测试断言 TextMate keyword 规则的词项集合与 35 个保留关键字精确相等

#### Scenario: 集合漂移被检测

- **WHEN** 编译器或 VSCode 静态关键字规则新增、缺少或替换了关键字，但预期集合未同步
- **THEN** 相应回归测试失败
