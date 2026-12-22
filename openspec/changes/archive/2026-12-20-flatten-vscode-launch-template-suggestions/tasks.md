# Tasks

## 1. 直接平铺模板补全项与文档

- [x] 1.1 在 `tools/vscode/src/core/launchTemplates.ts` 增加按 kind 解析模板的纯辅助函数，并在 `tools/vscode/src/launchTemplates.ts` 将单个 `Mobius` 聚合补全项替换为基于 `mobiusLaunchTemplateChoices()` 的两个直接补全项；移除 `pickMobiusLaunchTemplate` 与 File/Package quick pick；内部插入命令增加模板 kind 参数并通过辅助函数校验/解析模板，保留文档与光标位置校验。验证：`npm run typecheck` 通过，补全 provider 返回两个模板条目且不再返回聚合 `Mobius` 项。
- [x] 1.2 扩展 `tools/vscode/test/launchTemplates.test.ts`，覆盖 File/Package 模板按 kind 解析及未知 kind 被拒绝，并确认两个模板条目的名称与配置数据完整；运行 `npm test` 并记录新的用例总数。验证：`npm test` 全部通过。
- [x] 1.3 在 VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证：只打开 `launch.json` 冷启动触发 Add Configuration，suggestions 直接出现 `Mobius: Debug File` 与 `Mobius: Debug Package`；选择各自条目后直接插入配置且不显示 File/Package 选择器；普通 Ctrl+Space 同样直接显示两项；CodeLLDB 自带 suggestions 仍在，非 Mobius 工作区不出现 Mobius。验证：逐项记录结果。
- [x] 1.4 更新 `tools/vscode/README.md`、`docs/debugging.md` 和 `docs/debugging-codelldb.md`，移除聚合 `Mobius` 项与 File/Package 选择器说明，明确 Add Configuration 与普通 JSON 补全都直接显示两个模板条目并立即插入。验证：文档与实现一致，相对链接检查通过。
- [x] 1.5 更新 `docs/PROJECT_OVERVIEW.md`、`docs/roadmap.md`：替换仍称“聚合 `Mobius` 入口 / 随后 File/Package 选择”的当前行为描述，记录本 change 的直接平铺行为，并同步 Node 测试计数、相关文件行数和变更摘要。验证：测试计数与 `npm test` 一致，行数与 `wc -l` 一致，相对链接可解析。

## 2. 集成验证

- [x] 2.1 运行 `npm run typecheck`、`npm test`、`npm run build`、`npm run package`；检查 VSIX manifest 仍包含 `onCommand:debug.addConfiguration`、无 `onDebugInitialConfigurations`、无 `debuggers` 贡献。验证：命令全部通过，VSIX 存在，manifest 符合预期。
- [x] 2.2 在 VSCode 1.143.1 + CodeLLDB 1.12.1 做完整回归：冷启动 Add Configuration 直接出现并插入两个模板、普通 JSON 补全同样直接插入、直插的 File/Package 配置仍能自动构建并命中断点、CodeLLDB suggestions/generic Launch、初始配置无 Mobius、语言服务器按需启动与非 Mobius 工作区行为保持。验证：逐项记录结果，异常回到对应任务修复。
- [x] 2.3 将最终 VSIX 安装到独立扩展目录并重复冷启动 Add Configuration 直接两项及至少一次模板插入/启动冒烟。验证：打包产物在独立扩展目录中行为一致。
- [x] 2.4 运行 `openspec validate flatten-vscode-launch-template-suggestions --type change --strict`、文档相对链接检查和 `git diff --check`。验证：全部通过。

## Workflow follow-up

- Archive this change after review and verification.
- Re-run tests, link checks, and VSIX smoke after any review fixes.
