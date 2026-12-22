# Spec Delta

## ADDED Requirements

### Requirement: 项目许可证与 Debian 版权信息

`cmake --install` 与 `cpack -G DEB` MUST 以仓库根目录的 `LICENSE` 为唯一项目许可证来源，将完整文本安装到 `<prefix>/share/doc/mobius/copyright`（Debian 包内 `/usr/share/doc/mobius/copyright`）；CPack 的许可证资源 MUST 指向该 `LICENSE`，包构建 MUST NOT 用 CMake 通用许可证替代。

#### Scenario: CMake 安装许可证

- **WHEN** 用户在构建后执行 `cmake --install <build> --prefix <prefix>`
- **THEN** `<prefix>/share/doc/mobius/copyright` 存在，且其内容与仓库根目录的 `LICENSE` 完全一致

#### Scenario: Debian 包包含许可证

- **WHEN** 用户执行 `cpack -G DEB` 并检查生成的 `.deb` 内容或解包后的文件
- **THEN** 包内存在 `/usr/share/doc/mobius/copyright`，其内容保留 `MIT License` 标题和 `Copyright (c) 2026 Script-OS` 版权行，并与仓库 `LICENSE` 一致

#### Scenario: 不使用通用许可证

- **WHEN** 用户检查生成的 CPack 配置和包内容
- **THEN** 项目许可证资源指向仓库根目录的 `LICENSE`，包内不以 CMake 的通用许可证文本作为项目许可证
