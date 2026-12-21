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
            fs::path impl;
            if (fs::is_regular_file(modulePath / "package.yaml"))
            {
                auto packageName = package::ModuleResolver::readPackageName(modulePath);
                if (!packageName)
                {
                    err = "package 名无效：" + (modulePath / "package.yaml").string();
                    return std::nullopt;
                }
                const std::u8string segment(packageName->begin(), packageName->end());
                if (!package::ModuleResolver::isValidSegment(segment))
                {
                    err = "package 名不合法：" + *packageName;
                    return std::nullopt;
                }
                impl = modulePath / (*packageName + ".biu");
            }
            else
            {
                impl = modulePath / (modulePath.filename().string() + ".biu");
            }
            if (fs::is_regular_file(impl))
                return BuildEntry{impl, true};
            err = "目录 module 缺少实现文件（" + impl.string() + "），不能作为编译入口";
            return std::nullopt;
        }
        err = "找不到入口模块：" + modulePath.string();
        return std::nullopt;
    }

    // 解析入口为 (包路径, ModulePath)（docs/cli.md §3）：目录自身含 package.yaml 时
    // 就是包根 module（parts 为空）；否则从入口所在目录逐级向上找最近的 package.yaml
    // 作为包根（找不到则以入口所在目录为包根），parts = 入口相对包根的分量。
    // 直接传入包根实现文件 <package name>.biu 时也规范化为包根 module（空 parts）。
    // 解析失败（非法段 / file-wins 严格失败）→ nullopt。
    std::optional<package::ModulePath> resolveEntryModulePath(
        const std::filesystem::path &entry, bool isDir,
        const std::shared_ptr<package::ModuleResolver> &resolver, std::string &err)
    {
        namespace fs = std::filesystem;
        (void)isDir; // 以实际路径类型为准（CLI 目录入口 / LSP 文件入口均统一处理）
        const bool entryIsDir = fs::is_directory(entry);
        const bool packageRootEntry =
            entryIsDir && fs::is_regular_file(entry / "package.yaml");
        fs::path packageRoot = entryIsDir ? entry : entry.parent_path();
        if (!packageRootEntry)
        {
            packageRoot = entry.parent_path();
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
        }
        std::vector<std::u8string> parts;
        if (!packageRootEntry)
        {
            fs::path rel = fs::relative(entry, packageRoot);
            if (!entryIsDir)
                rel.replace_extension();
            for (const auto &comp : rel)
                parts.push_back(comp.u8string());
        }
        auto name = package::ModuleResolver::readPackageName(packageRoot);
        // 直接传入包根实现文件路径时规范化为包根 module（空 parts），不要当成
        // <package>.<directory> 的子 module。
        if (!entryIsDir && name && !name->empty())
        {
            std::error_code ec;
            if (fs::equivalent(entry, packageRoot / (*name + ".biu"), ec))
                parts.clear();
        }
        package::ModulePath query{
            package::Package{packageRoot, name.value_or("")},
            parts,
            std::nullopt,
            entryIsDir,
        };
        (void)err; // 失败原因统一由 cmdBuild 输出「入口模块解析失败：<module>」
        return resolver->resolveModule(query, package::Prefix::ROOT, query);
    }
} // namespace biuc
