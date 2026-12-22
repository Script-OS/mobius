# Tasks

## 1. 许可证安装与打包配置

- [x] 1.1 在 `CMakeLists.txt` 中增加 `LICENSE` 的安装规则，使其安装为 `${CMAKE_INSTALL_DOCDIR}/copyright`；在 `cmake/MobiusPackaging.cmake` 中把 `CPACK_RESOURCE_FILE_LICENSE` 指向仓库根 `LICENSE`，并移除“仓库没有 LICENSE”的注释。重新配置并执行临时 prefix 安装，确认 `<prefix>/share/doc/mobius/copyright` 存在且与仓库 `LICENSE` 字节一致；检查生成的 CPack 配置确认许可证资源不再是 CMake 通用许可证。
- [x] 1.2 更新 `docs/packaging.md` 与 `docs/roadmap.md`：将“无 LICENSE”的说明替换为 MIT 许可证与 `Copyright (c) 2026 Script-OS`，在安装布局、Debian 包内容和验证命令中加入 `share/doc/mobius/copyright`，删除“包内不包含许可证”的旧描述。搜索仓库内相关许可表述，确认不再有与“项目没有 LICENSE/包内不包含许可证”矛盾的文字，并按文档命令核对安装路径。
- [x] 1.3 重新生成 Release `.deb`，用 `dpkg-deb --contents` 与 `dpkg-deb -x` 确认包内 `/usr/share/doc/mobius/copyright` 与仓库 `LICENSE` 一致、包含 MIT 标题和 Script-OS 版权行，且没有 CMake 通用许可证或重复许可证文件；确认包名、版本、架构、维护者、描述与依赖未变化，并验证解包后的 `biu` 仍可构建和运行 `.biu` 文件。

## Workflow follow-up

- 实现与验证完成后按项目流程审阅并归档本 change。
