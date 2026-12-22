# Proposal

## Why

仓库已经加入项目根目录的 `LICENSE`（MIT License，`Copyright (c) 2026 Script-OS`），但当前安装与打包流程仍明确按“没有 LICENSE”处理：CMake 安装规则不安装许可证，`cmake/MobiusPackaging.cmake` 不设置 CPack 许可证资源，生成的 `.deb` 中没有 `/usr/share/doc/mobius/copyright`，文档和 roadmap 仍声称包内不包含许可证。MIT 许可证要求随软件副本保留版权与许可声明，Debian 包也应携带项目版权/许可文件；因此需要更新构建与打包信息，使许可证正式成为安装树和二进制包的内容。

## What Changes

- 为 CMake 增加许可证安装规则：将仓库根 `LICENSE` 安装为 `<prefix>/share/doc/mobius/copyright`，在 `/usr` 打包前缀下即 Debian 包内的 `/usr/share/doc/mobius/copyright`；内容保持原始 MIT 许可证和 `Copyright (c) 2026 Script-OS` 版权行。
- 将 CPack 的项目许可证资源指向仓库根 `LICENSE`，并更新打包配置注释和 Debian 构建说明，不再使用 CMake 通用许可证代替项目许可证。
- 更新 `docs/packaging.md` 与 `docs/roadmap.md`，移除“无 LICENSE / 包内不包含许可证”的旧描述，补充 MIT 许可证信息、许可证文件路径和验证命令。
- 不改变许可证文本、包名、版本、维护者、Vendor、依赖、其他安装文件或运行时行为；不新增 DEP-5 机器可读版权文件或 Debian 源码包配置。

## Capabilities

### New Capabilities

- 无。

### Modified Capabilities

- `distribution-packaging`: 增加安装树与 Debian 包必须携带项目许可证文件的约束和验证场景。

## Impact

- 受影响代码与配置：`CMakeLists.txt` 的安装规则、`cmake/MobiusPackaging.cmake` 的许可证资源与注释。
- 受影响文档：`docs/packaging.md`、`docs/roadmap.md`。
- 产物变化：CMake 安装树和 `.deb` 新增 `share/doc/mobius/copyright`；CPack 许可证资源从 CMake 通用许可证改为项目根 `LICENSE`。
- 依赖、ABI、运行时和现有安装布局中的其他文件不变。
