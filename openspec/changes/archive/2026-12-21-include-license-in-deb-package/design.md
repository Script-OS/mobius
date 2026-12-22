# Design

## Context

仓库根目录已有 `LICENSE`（MIT License，`Copyright (c) 2026 Script-OS`）。当前构建与打包仍按“无许可证”实现：`CMakeLists.txt` 只安装 `biu`、`libbiu_rt` 和两个 runtime 头文件，`cmake/MobiusPackaging.cmake` 明确不设置许可证资源，已生成的 `.deb` 没有 `/usr/share/doc` 下的许可证文件；`docs/packaging.md` 和 `docs/roadmap.md` 也仍写着不包含 LICENSE。

CPack 的 DEB 生成器不会仅凭 `CPACK_RESOURCE_FILE_LICENSE` 自动把文件放进 `.deb`（当前生成的 CPack 配置仍指向 CMake 的通用许可证文件）；因此许可证既需要显式安装，也需要让 CPack 的许可证资源指向项目 `LICENSE`。参见 `proposal.md` 和 `specs/distribution-packaging/spec.md`。

## Goals / Non-Goals

**Goals:**

- 安装树和 `.deb` 都包含仓库根 `LICENSE` 的完整、未修改文本。
- Debian 包使用标准文档路径 `/usr/share/doc/mobius/copyright`；CPack 不再引用 CMake 通用许可证。
- 文档与 roadmap 准确描述 MIT 许可证、版权归属和包内路径。

**Non-Goals:**

- 不修改 `LICENSE` 文本、版权年份或版权持有人。
- 不修改包名、版本、维护者、Vendor、依赖或运行时内容。
- 不新增 DEP-5 机器可读版权文件、`debian/` 源码包目录或 Debian 政策级 lint 认证。
- 不引入其他项目许可证或为第三方依赖生成新的许可文件。

## Decisions

### 1. 以仓库根目录 `LICENSE` 为唯一许可证来源，并安装为 `copyright`

在根 CMake 文件中增加安装规则：

- 将 `${CMAKE_CURRENT_SOURCE_DIR}/LICENSE` 安装到 `${CMAKE_INSTALL_DOCDIR}`，目标文件名为 `copyright`。
- 使用 `GNUInstallDirs` 的 docdir；在默认项目中该变量为 `share/doc/mobius`，因此 CMake 安装路径是 `<prefix>/share/doc/mobius/copyright`，`.deb`（打包前缀 `/usr`）中是 `/usr/share/doc/mobius/copyright`。
- 文件内容直接复制根 `LICENSE`，不新建或改写许可证文本。MIT 许可证本身包含版权与许可声明，以 `copyright` 文件名分发符合 Debian 的文档惯例。
- 只安装一份许可证文件；不额外增加 `/usr/share/doc/mobius/LICENSE`，避免同一文本在包内重复。

### 2. CPack 许可证资源指向项目 `LICENSE`

将 `CPACK_RESOURCE_FILE_LICENSE` 设为 `${PROJECT_SOURCE_DIR}/LICENSE`。这样 CPack 的许可证资源不再使用 CMake 的 `CPack.GenericLicense.txt`，即使后续增加其他使用该资源的包生成器也不会回退到通用许可证。

Debian 包内的许可证仍由安装规则保证；不依赖 CPack 资源自动安装。实施后检查生成的 `CPackConfig.cmake` 和包文件清单，确认没有 CMake 通用许可证混入、也没有重复许可证文件。

### 3. 更新许可证相关文档，不改动其他包元数据

- `docs/packaging.md`：将顶部“没有 LICENSE”的说明改为 MIT 许可证与 `Copyright (c) 2026 Script-OS`；在 CMake 安装布局、Debian 包内容、验证命令中加入 `share/doc/mobius/copyright`；删除包内不包含许可证的旧陈述。
- `docs/roadmap.md`：更新 CMake 安装与 Debian 包的行，说明包内携带 MIT 许可证。
- 保留当前包名、版本、维护者、Vendor、描述与依赖；这些字段不因许可证文件而变更。

## Risks / Trade-offs

- [直接将 MIT `LICENSE` 作为 Debian `copyright` 文件，不是 DEP-5 机器可读格式] → 当前目标为内部二进制包，先保留许可证原文并记录限制；如未来进入 Debian 仓库，再单独增加 `debian/copyright`，不在本 change 中伪造或拆分许可证文本。
- [CPack 后续版本可能自动处理许可证资源，导致与显式安装重复] → 在实施验证中检查 `.deb` 文件清单，确保只有预期的 `/usr/share/doc/mobius/copyright` 一份许可证文件。
- [许可证安装路径依赖 docdir 配置] → 使用 `GNUInstallDirs` 的 `CMAKE_INSTALL_DOCDIR`，并在 `/usr` 打包前缀下用 `dpkg-deb --contents` 验证实际路径。
- [文档仍可能出现“无许可证”旧表述] → 作为实现任务更新 `docs/packaging.md` 与 `docs/roadmap.md`，并用全文搜索确认没有矛盾的“无 LICENSE/不包含许可证”描述。

## Migration Plan

- 增加许可证安装规则和 CPack 许可证资源，更新打包文档与 roadmap；重新生成临时安装树和 `.deb`，对比许可证文本并确认旧包元数据未变化。
- 回滚时移除许可证安装规则、恢复 CPack 许可证资源默认值并还原文档；该变更不涉及数据或运行时迁移。
