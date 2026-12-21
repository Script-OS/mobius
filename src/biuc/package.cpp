#include "package.hpp"

#include <yaml-cpp/yaml.h>

#include "tokenizer.hpp"

namespace biuc::package
{
    namespace
    {
        // module 形态（module.md §2）：
        //   isDir      = true 目录形态（包根 / 纯目录 / 目录 + 同名 biu）；false 文件形态
        //   sourceFile = 实际实现文件：文件形态为该 *.biu；目录形态为目录内同名 biu（无则 nullopt）
        struct ModuleForm
        {
            bool isDir;
            std::optional<std::filesystem::path> sourceFile;
        };

        // module 形态判定（module.md §2 file-wins 严格级联）：
        // 自前缀 p1..pi（i = 0..n-1）逐级检查：
        //   - <base>/p1/.../pi.biu 是文件 → 若 i == n-1：文件形态（sourceFile = 该文件）；
        //                                  否则文件 module 无子 module → 解析失败（nullopt）；
        //   - <base>/p1/.../pi 是目录   → 目录形态，继续下一级；
        //   - 二者皆非                   → 解析失败（nullopt）。
        // 全路径均为目录 → 叶目录模块：目录内同名 biu 存在 → {isDir:true, sourceFile}；否则 {isDir:true, nullopt}。
        // 包根 module 的可选实现文件：<package 根>/<package.yaml name>.biu。
        // 包名与目录名不必相同；文件名取 package 名（不是目录名）。
        std::optional<std::filesystem::path> packageRootSource(const Package &pkg)
        {
            if (pkg.name.empty())
                return std::nullopt;
            std::filesystem::path impl = pkg.path / (pkg.name + ".biu");
            if (std::filesystem::is_regular_file(impl))
                return impl;
            return std::nullopt;
        }

        std::optional<ModuleForm> moduleForm(const std::filesystem::path &base, const std::vector<std::u8string> &parts)
        {
            if (parts.empty())
                return std::nullopt;
            std::filesystem::path prefix = base;
            for (size_t i = 0; i < parts.size(); i++)
            {
                prefix /= std::filesystem::path(parts[i]);
                std::filesystem::path file = prefix;
                file += u8".biu";
                if (std::filesystem::is_regular_file(file))
                {
                    if (i + 1 == parts.size())
                        return ModuleForm{false, file};
                    return std::nullopt; // 文件 module 无子 module（严格级联）
                }
                if (!std::filesystem::is_directory(prefix))
                    return std::nullopt;
            }
            // 全路径均为目录：叶目录模块，实际实现 = 目录内同名 biu
            std::filesystem::path impl = prefix;
            impl /= std::filesystem::path(parts.back() + u8".biu");
            if (std::filesystem::is_regular_file(impl))
                return ModuleForm{true, impl};
            return ModuleForm{true, std::nullopt};
        }
    }

    ModuleResolver::ModuleResolver(const std::filesystem::path &libraryPath)
        : libraryPath(libraryPath)
    {
    }

    // 解析 package.yaml 的 name 字段（module.md §4）：
    // 标准 YAML（libyaml-cpp）——根节点须为映射，name 须为标量且取值非空；
    // 文件缺失 / YAML 解析失败 / 类型不符 → nullopt。
    std::optional<std::string> ModuleResolver::readPackageName(const std::filesystem::path &dir)
    {
        try
        {
            YAML::Node root = YAML::LoadFile((dir / "package.yaml").string());
            if (!root || !root.IsMap())
                return std::nullopt;
            YAML::Node name = root["name"];
            if (!name || !name.IsScalar())
                return std::nullopt;
            std::string value = name.as<std::string>();
            if (value.empty())
                return std::nullopt;
            return value;
        }
        catch (const YAML::Exception &)
        {
            return std::nullopt;
        }
    }

    // 段校验：IdentifierRE 全匹配（非锚定，需校验跨度覆盖整段）
    bool ModuleResolver::isValidSegment(const std::u8string &segment)
    {
        if (segment.empty())
            return false;
        regexp::MatchResult result;
        if (!regexp::regexp_match(segment, result, constants::IdentifierRE))
            return false;
        if (result.empty() || result[0].first != 0 || result[0].second != segment.size())
            return false;
        return true;
    }

    std::optional<ModulePath> ModuleResolver::resolveFromLibs(const ModulePath &query) const
    {
        // parts[0] 视为 package 名（前置校验已保证其为合法 identifier）
        std::string pkgName(reinterpret_cast<const char *>(query.parts.front().data()), query.parts.front().size());
        // 收集依赖库根直接子目录并按文件名排序（确定性；重名 package 取排序首个，属定义错误）
        std::vector<std::filesystem::path> dirs;
        std::error_code ec;
        for (const auto &entry : std::filesystem::directory_iterator(libraryPath, ec))
        {
            if (entry.is_directory())
                dirs.push_back(entry.path());
        }
        if (ec)
            return std::nullopt; // 依赖库根不可读
        std::sort(dirs.begin(), dirs.end());
        for (const auto &dir : dirs)
        {
            auto name = readPackageName(dir);
            if (!name || *name != pkgName)
                continue;
            Package pkg{dir, *name};
            std::vector<std::u8string> rest(query.parts.begin() + 1, query.parts.end());
            if (rest.empty())
                return ModulePath{pkg, {}, packageRootSource(pkg), true}; // package 根 module（可带可选实现文件）
            auto form = moduleForm(dir, rest);
            if (!form)
                return std::nullopt; // package 命中但 module 不存在（含 file-wins 严格失败）
            return ModulePath{pkg, rest, form->sourceFile, form->isDir};
        }
        return std::nullopt; // 无 name 匹配的 package
    }

    std::optional<ModulePath> ModuleResolver::resolveModule(const ModulePath &current, Prefix prefix, const ModulePath &query)
    {
        // 前置校验：每段须为合法 identifier（非关键字），任一不满足 → nullopt
        for (const auto &part : query.parts)
        {
            if (!isValidSegment(part))
                return std::nullopt;
        }

        switch (prefix)
        {
        case Prefix::ROOT:
        {
            if (query.parts.empty())
            {
                // ROOT 单独出现 = 当前 package 根 module（需 package.yaml 存在；实现文件可选）
                if (std::filesystem::is_regular_file(current.package.path / "package.yaml"))
                    return ModulePath{current.package, {}, packageRootSource(current.package), true};
                return std::nullopt;
            }
            auto form = moduleForm(current.package.path, query.parts);
            if (!form)
                return std::nullopt;
            return ModulePath{current.package, query.parts, form->sourceFile, form->isDir};
        }

        case Prefix::LIBS:
        {
            if (query.parts.empty())
                return std::nullopt; // 依赖库根本身不是 module
            return resolveFromLibs(query);
        }

        case Prefix::UNKNOWN:
        {
            if (query.parts.empty())
                return std::nullopt;
            // 1) 先按 ROOT 尝试（相对当前 package 根）
            auto form = moduleForm(current.package.path, query.parts);
            if (form)
                return ModulePath{current.package, query.parts, form->sourceFile, form->isDir};
            // 2) 失败则按 LIBS 尝试（parts[0] 视为 package 名）
            return resolveFromLibs(query);
        }
        }
        return std::nullopt;
    }
}
