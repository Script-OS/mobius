// 入口 module 路径解析实现（docs/cli.md §3）
#include "entry_resolution.hpp"

namespace biuc
{
    // 解析 build 入口 module（docs/cli.md §3）：返回实现文件路径；失败时
    // 填充 err 并返回 nullopt。
    std::optional<BuildEntry> resolveBuildEntry(const std::filesystem::path &modulePath, std::string &err)
    {
        namespace fs = std::filesystem;
        if (fs::is_regular_file(modulePath))
        {
            if (modulePath.extension() != ".biu")
            {
                err = "入口模块必须是 .biu 文件或带有实现的目录 module：" + modulePath.string();
                return std::nullopt;
            }
            return BuildEntry{modulePath, false};
        }
        if (fs::is_directory(modulePath))
        {
            auto impl = modulePath / (modulePath.filename().string() + ".biu");
            if (fs::is_regular_file(impl))
                return BuildEntry{impl, true};
            err = "目录 module 缺少实现文件（" + impl.string() + "），不能作为编译入口";
            return std::nullopt;
        }
        err = "找不到入口模块：" + modulePath.string();
        return std::nullopt;
    }

    // 解析入口为 (包路径, ModulePath)（docs/cli.md §3）：从入口所在目录逐级向上找
    // 最近的 package.yaml 所在目录为包根（找不到则以入口所在目录为包根）；
    // parts = 入口相对包根的分量（文件形态去掉 .biu 扩展名；目录形态保留目录名分量，
    // 且包根查找从入口的父目录起，避免「目录自身是包根 → parts 为空 → 包根 module
    // 无实现」边界）。解析失败（非法段 / file-wins 严格失败）→ nullopt。
    std::optional<package::ModulePath> resolveEntryModulePath(
        const std::filesystem::path &entry, bool isDir,
        const std::shared_ptr<package::ModuleResolver> &resolver, std::string &err)
    {
        namespace fs = std::filesystem;
        fs::path packageRoot = entry.parent_path();
        for (fs::path dir = entry.parent_path();; dir = dir.parent_path())
        {
            if (fs::is_regular_file(dir / "package.yaml"))
            {
                packageRoot = dir;
                break;
            }
            if (dir == dir.parent_path())
                break; // 已到文件系统根
        }
        fs::path rel = fs::relative(entry, packageRoot);
        if (!isDir)
            rel.replace_extension();
        std::vector<std::u8string> parts;
        for (const auto &comp : rel)
            parts.push_back(comp.u8string());
        auto name = package::ModuleResolver::readPackageName(packageRoot);
        package::ModulePath query{
            package::Package{packageRoot, name.value_or("")},
            parts,
            std::nullopt,
            isDir,
        };
        (void)err; // 失败原因统一由 cmdBuild 输出「入口模块解析失败：<module>」
        return resolver->resolveModule(query, package::Prefix::ROOT, query);
    }
} // namespace biuc
