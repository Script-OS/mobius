// 运行时资源路径解析：区分构建树与安装布局（docs/packaging.md）。
#ifndef BIUC_RUNTIME_PATHS_HPP
#define BIUC_RUNTIME_PATHS_HPP

#include <filesystem>

namespace biuc
{
    // 构建树路径与本机安装配置。安装目录可以是相对 prefix 的路径；
    // 绝对路径按原样使用。
    struct RuntimePathConfig
    {
        std::filesystem::path buildTreeRoot;
        std::filesystem::path buildIncludeDir;
        std::filesystem::path buildLibraryDir;
        std::filesystem::path installPrefix;
        std::filesystem::path installBindir;
        std::filesystem::path installIncludeDir;
        std::filesystem::path installLibraryDir;
    };

    struct RuntimePaths
    {
        std::filesystem::path includeDir;
        std::filesystem::path libraryDir;
        bool buildTree = false;
    };

    // 编译时固定的构建/安装配置（由 CMake 注入）。
    RuntimePathConfig compiledRuntimePathConfig();

    // 按给定可执行文件路径解析运行时目录；存在可执行文件本身时先解析符号链接。
    // 可执行文件位于构建树内时使用构建树路径，否则按安装布局解析。
    // 缺少所需文件或无法推导安装前缀时抛出 std::runtime_error。
    RuntimePaths resolveRuntimePaths(const std::filesystem::path &executablePath,
                                     const RuntimePathConfig &config);

    // 解析当前进程可执行文件的运行时目录。
    RuntimePaths currentRuntimePaths();
}

#endif // BIUC_RUNTIME_PATHS_HPP
