#ifndef BIUC_PACKAGE_HPP
#define BIUC_PACKAGE_HPP

#include <bits/stdc++.h>

// Mobius module/package 系统 API（文档见 docs/module.md §6）。
//
// 命名空间 biuc::package：
//   - Prefix        引用首段解析方式（ROOT / LIBS / UNKNOWN）
//   - Package       一个 package（根目录 + package.yaml 的 name）
//   - ModulePath    一个 module 的解析结果（所属 package + 名各段 + 实现形态 sourceFile/isDir）
//   - ModuleResolver 把代码中的 module 引用解析为 ModulePath（解析语义见 module.md §5）

namespace biuc::package
{
    enum class Prefix
    {
        UNKNOWN, // 普通 module 名引用：优先按 ROOT 解析，失败转 LIBS，全部失败 nullopt
        ROOT,    // 相对当前 package 根解析
        LIBS,    // 相对依赖库根解析
    };

    struct Package
    {
        std::filesystem::path path; // package 根目录（实际存储路径）
        std::string name;           // package 名（package.yaml 的 name 字段）
    };

    struct ModulePath
    {
        Package package;                  // 目标 module 所属 package
        std::vector<std::u8string> parts; // module 名各段（不含 package 名段；空 = 包根 module）
        std::optional<std::filesystem::path> sourceFile = std::nullopt; // 实际实现文件（*.biu）；包根可选 <package name>.biu；目录形态无同名 biu → nullopt
        bool isDir = false;               // true = 目录形态 module；false = 文件形态
    };

    class ModuleResolver
    {
    public:
        // libraryPath = 依赖库根（LIBS 分支在其直接子目录中按 package.yaml 的 name 查找）
        ModuleResolver(const std::filesystem::path &libraryPath);

        std::optional<ModulePath> resolveModule(const ModulePath &current, Prefix prefix, const ModulePath &query);

        // 解析 package.yaml 的 name 字段（module.md §4）：根须为映射、name 须为非空标量；
        // 文件缺失 / YAML 解析失败 / 类型不符 → nullopt。
        static std::optional<std::string> readPackageName(const std::filesystem::path &dir);

        // 段校验：IdentifierRE 全匹配（非锚定，需校验跨度覆盖整段）；package 名与
        // module 段共用此规则（package.yaml 的 name 本身不校验，消费层使用前须校验）。
        static bool isValidSegment(const std::u8string &segment);

    private:

        // LIBS 分支：parts[0] 视为 package 名，在 libraryPath 直接子目录中按 package.yaml 的 name 查找
        std::optional<ModulePath> resolveFromLibs(const ModulePath &query) const;

        std::filesystem::path libraryPath;
    };
}

#endif // BIUC_PACKAGE_HPP
