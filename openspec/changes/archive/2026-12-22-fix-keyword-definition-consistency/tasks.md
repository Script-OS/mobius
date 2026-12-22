# Tasks

## 1. 回归测试与 VSCode 静态关键字表

- [x] 1.1 在 `test/compile_test.cpp` 增加 `Compile.KeywordSetExact`：构造完整装配的 `CompileContext`，断言 `keywords` 的集合大小为 35，并与包含 `block`、`self`、`Self` 等全部 35 个词的预期集合精确相等。验证：重新构建并运行 `ctest --test-dir build-release --output-on-failure -R "Compile.KeywordSetExact"` 通过；临时缺少任一关键字时该断言应失败。
- [x] 1.2 在 `tools/vscode/syntaxes/mobius.tmLanguage.json` 的 keyword 正则中加入 `self`；更新 `tools/vscode/test/manifest.test.ts`，从 keyword 正则中提取完整词项集合并与 35 词预期集合精确比较（不再只做子集 `includes` 抽查）。验证：`npm --prefix tools/vscode test` 通过，且测试能报告缺失或多出的关键字。

## 2. 实现文档与示例同步

- [x] 2.1 修正 `docs/grammar/tokenizer.md`、`docs/grammar/macro.md` 和 `docs/grammar/var.md`：tokenizer 的当前词表改成完整 35 词并明确 `block` 是关键字；宏文法的 `macro_block` / `macro_block_add` 改用 `Keyword("block")`，示例 token 输出改为 `<Word,1> block`，关键字注册说明不再把 `block` 当普通标识符；var 文档移除用 `block` 对比 `Keyword("let")` 的旧例子。验证：检查三份文档中不再有把 `block` 称为当前普通标识符或 `<Word,0> block` 的表述，并保留 `docs/grammar/loop.md` 中正确的历史说明。
- [x] 2.2 修正 `docs/module.md`、`docs/compile.md`、`docs/grammar/parser.md` 和 `docs/PROJECT_OVERVIEW.md` 中作为当前实现陈述的关键字摘要：补上 `self`、`block` 和当前注册来源，纠正 `commonExp` 的关键字数量及旧 `macro`/`pass`/`import` 词表快照，保持模块名解析不受关键字限制的既有说明。验证：grep 检查这些文件中不再保留“只列出旧子集”“共七个保留关键字”或把旧词表称为当前词表的表述。
- [x] 2.3 清理源码与测试注释中把旧词表或 `block` subtype 0 当事实的描述：至少修正 `src/biuc/macro.hpp` 的 `Identifier("block")` 注释、`src/biuc/compile.hpp` 的 `commonExp` 关键字说明，以及 `test/compile_test.cpp`、`test/macro_test.cpp`、`test/common_exp_test.cpp`、`test/grammar_test_util.hpp` 中的旧词表注释。验证：grep 检查 `src/`、`test/` 中不再有 `Identifier("block")` 或把 `block` 称为 subtype-0/keyword 词表旧子集的误导性注释；测试行为不变。

## 3. 集成验证

- [x] 3.1 运行完整构建与测试：`cmake --build build-release -j 4`、`ctest --test-dir build-release -j 4 --output-on-failure`、`npm --prefix tools/vscode test` 全部通过；确认语言参考仍保持 35 词表且无需修改（可运行 `npm --prefix language-reference run build` 验证站点仍可构建）。
- [x] 3.2 跨产物复核：确认编译器实际 `keywordSet`、语言参考词法表与关键字附录、VSCode TextMate keyword 规则都恰好包含同一 35 个词；确认 `docs/grammar/tokenizer.md`、`docs/grammar/macro.md`、`docs/grammar/var.md`、`docs/module.md`、`docs/compile.md`、`docs/grammar/parser.md`、`docs/PROJECT_OVERVIEW.md` 以及相关源码/测试注释不再存在已识别出的旧关键字定义；最后运行 `openspec validate fix-keyword-definition-consistency --strict`。

## Workflow follow-up

- 实现完成后使用 `openspec-verify-change` 核对实现与 spec、design、tasks 的一致性。
- 审查通过后使用 `openspec-archive-change` 同步主 spec 并归档本变更。
