# Spec Delta

## ADDED Requirements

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
