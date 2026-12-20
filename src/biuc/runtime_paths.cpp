#include "runtime_paths.hpp"

#include <stdexcept>
#include <string>
#include <vector>

#if !defined(BIU_BUILD_TREE_ROOT) || !defined(BIU_RT_INCLUDE_DIR) || !defined(BIU_RT_LIBRARY_DIR) || \
    !defined(BIU_INSTALL_PREFIX) || !defined(BIU_INSTALL_BINDIR) || !defined(BIU_INSTALL_INCLUDEDIR) || \
    !defined(BIU_INSTALL_LIBDIR)
#error "CMake 未注入 Mobius runtime/安装路径配置"
#endif

namespace biuc
{
namespace
{
    std::filesystem::path canonicalPath(const std::filesystem::path &path, const char *what)
    {
        std::error_code ec;
        const std::filesystem::path resolved = std::filesystem::weakly_canonical(path, ec);
        if (ec)
            throw std::runtime_error(std::string("无法解析") + what + "路径 " + path.string() + "：" + ec.message());
        return resolved;
    }

    bool isPathInside(const std::filesystem::path &parent, const std::filesystem::path &child)
    {
        auto parentIt = parent.begin();
        auto childIt = child.begin();
        for (; parentIt != parent.end(); ++parentIt, ++childIt)
        {
            if (childIt == child.end() || *parentIt != *childIt)
                return false;
        }
        return true;
    }

    bool stripBindirSuffix(const std::filesystem::path &executableDir,
                           const std::filesystem::path &bindir,
                           std::filesystem::path &prefix)
    {
        if (bindir.empty() || bindir.is_absolute())
            return false;

        std::vector<std::filesystem::path> dirParts;
        for (const auto &part : executableDir.lexically_normal())
            if (!part.empty())
                dirParts.push_back(part);

        std::vector<std::filesystem::path> bindirParts;
        for (const auto &part : bindir.lexically_normal())
            if (!part.empty())
                bindirParts.push_back(part);

        if (bindirParts.empty() || dirParts.size() < bindirParts.size())
            return false;

        const size_t offset = dirParts.size() - bindirParts.size();
        for (size_t i = 0; i < bindirParts.size(); ++i)
            if (dirParts[offset + i] != bindirParts[i])
                return false;

        std::filesystem::path result;
        for (size_t i = 0; i < offset; ++i)
            result /= dirParts[i];
        if (result.empty())
            return false;
        prefix = std::move(result);
        return true;
    }

    void requireFile(const std::filesystem::path &file, bool buildTree)
    {
        if (std::filesystem::is_regular_file(file))
            return;

        const std::string scope = buildTree ? "构建树运行时资源缺失" : "安装后运行时资源缺失";
        throw std::runtime_error(scope + "：找不到 " + file.string() +
                                 "；请确认构建目录或安装前缀完整（安装后可用 cmake --install 重新安装）。");
    }

    void requireRuntimeFiles(const std::filesystem::path &includeDir,
                             const std::filesystem::path &libraryDir,
                             bool buildTree)
    {
        requireFile(includeDir / "startup.h", buildTree);
        requireFile(includeDir / "runtime.h", buildTree);
        requireFile(libraryDir / "libbiu_rt.so", buildTree);
    }
} // namespace

RuntimePathConfig compiledRuntimePathConfig()
{
    return RuntimePathConfig{
        std::filesystem::path(BIU_BUILD_TREE_ROOT),
        std::filesystem::path(BIU_RT_INCLUDE_DIR),
        std::filesystem::path(BIU_RT_LIBRARY_DIR),
        std::filesystem::path(BIU_INSTALL_PREFIX),
        std::filesystem::path(BIU_INSTALL_BINDIR),
        std::filesystem::path(BIU_INSTALL_INCLUDEDIR),
        std::filesystem::path(BIU_INSTALL_LIBDIR),
    };
}

RuntimePaths resolveRuntimePaths(const std::filesystem::path &executablePath,
                                 const RuntimePathConfig &config)
{
    const std::filesystem::path executable = canonicalPath(executablePath, "可执行文件");
    const std::filesystem::path buildRoot =
        config.buildTreeRoot.empty() ? std::filesystem::path{} : canonicalPath(config.buildTreeRoot, "构建树根目录");

    if (!buildRoot.empty() && isPathInside(buildRoot, executable))
    {
        requireRuntimeFiles(config.buildIncludeDir, config.buildLibraryDir, true);
        return RuntimePaths{config.buildIncludeDir, config.buildLibraryDir, true};
    }

    const std::filesystem::path executableDir = executable.parent_path();
    std::filesystem::path prefix;
    if (config.installBindir.is_absolute())
    {
        const std::filesystem::path expectedBindir = canonicalPath(config.installBindir, "安装 bindir");
        if (executableDir != expectedBindir)
            throw std::runtime_error("无法定位安装前缀：可执行文件 " + executable.string() +
                                     " 不在安装 bindir " + expectedBindir.string() + " 中");
        prefix = config.installPrefix;
        if (prefix.empty())
            prefix = expectedBindir.parent_path();
    }
    else if (!stripBindirSuffix(executableDir, config.installBindir, prefix))
    {
        throw std::runtime_error("无法定位安装前缀：可执行文件 " + executable.string() +
                                 " 不在安装 bindir " + config.installBindir.string() + " 中");
    }

    const std::filesystem::path includeBase =
        config.installIncludeDir.is_absolute() ? config.installIncludeDir : prefix / config.installIncludeDir;
    const std::filesystem::path libraryBase =
        config.installLibraryDir.is_absolute() ? config.installLibraryDir : prefix / config.installLibraryDir;
    const std::filesystem::path includeDir = includeBase / "mobius";

    requireRuntimeFiles(includeDir, libraryBase, false);
    return RuntimePaths{includeDir, libraryBase, false};
}

RuntimePaths currentRuntimePaths()
{
    std::error_code ec;
    const std::filesystem::path executable = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec)
        throw std::runtime_error("无法确定当前可执行文件路径：" + ec.message());
    return resolveRuntimePaths(executable, compiledRuntimePathConfig());
}
} // namespace biuc
