# project-readme Specification

## Purpose

为 Mobius 仓库提供根目录主 README，作为使用者与贡献者查阅项目简介、构建测试、文档、语言参考、CI 产物和许可证的统一入口。

## Requirements

### Requirement: 根 README 入口与内容

仓库根目录 MUST 提供简体中文 `README.md`。它 MUST 包含项目简介与当前版本、环境要求、CMake 构建与测试命令、语言参考的构建命令与 GitHub Pages 入口、实现文档与工具文档入口、CI 工作流及构建产物说明，以及 MIT 许可证和版权信息。

#### Scenario: 新使用者了解项目和构建方式

- **WHEN** 新使用者打开仓库根目录的 README
- **THEN** 可以读到项目简介、当前版本和主要能力，并找到环境要求、CMake 配置、构建和测试命令

#### Scenario: 从 README 进入文档与工具说明

- **WHEN** 使用者需要语言规范、编译器实现、打包方法或 VSCode/LLDB 工具资料
- **THEN** README 提供语言参考 GitHub Pages 入口、语言参考本地构建命令，以及 `docs/`、`tools/vscode`、`tools/lldb` 对应文档的链接

#### Scenario: 从 README 了解 CI 产物和许可证

- **WHEN** 使用者阅读 README 的 CI 或项目信息部分
- **THEN** README 说明 Actions 工作流的构建产物（安装树 tar.gz、Debian `.deb`、LLDB 插件包和 VSCode `.vsix`）以及 MIT 许可证和版权信息

### Requirement: README 与仓库事实一致

README 中的命令、路径、版本号、文档链接、CI 工作流名称和产物说明 MUST 与仓库当前内容一致；README MUST NOT 把未实现或不支持的能力描述为可用。

#### Scenario: README 命令可在前置条件满足时执行

- **WHEN** 开发者按 README 的构建和测试命令在满足环境要求的仓库中操作
- **THEN** 使用仓库现有 CMake/Ninja 构建入口和测试入口，不要求不存在的脚本或选项

#### Scenario: README 链接与工作流名称准确

- **WHEN** 读者检查 README 中的文档链接、语言参考入口和 CI 说明
- **THEN** 链接指向仓库内存在的文档或部署后的语言参考入口，工作流名称与仓库实际工作流一致

#### Scenario: README 不夸大语言能力

- **WHEN** README 描述 Mobius 的语言或工具能力
- **THEN** 描述与仓库当前实现状态和语言参考中的状态说明一致，未实现能力不作为稳定功能介绍
