// 测试共享辅助：**并行安全**的临时目录命名（头文件实现，仅供 test/ 目录下的测试翻译单元包含）
//
// 为什么需要 PID：`catch_discover_tests` 把每个 Catch2 用例注册成**独立 ctest 用例**，
// 而 ctest 的 `--parallel`（test 目标默认带，见 CMakeLists.txt 的 CMAKE_CTEST_ARGUMENTS）
// 让不同用例**并发**运行——每个用例是**独立进程**。因此"进程内自增计数器"命名（如
// `biuc_cli_test_<n>`）在并行下会撞名：两个进程都从 `_1` 开始 → 两个用例共用同一目录，
// 一方的 `~TempDir` 的 `remove_all` 会删掉另一方正在写的文件。名字里带上进程号即可全程
// 唯一：`<前缀>-<pid>-<进程内序号>`。
//
// 本头的 `uniqueTempDir` 只做**路径计算**（不创建、不删除）：各夹具的 TempDir 自持
// create/remove 语义（构造 `create_directories`、析构 `remove_all`），换到 helper 后行为不变；
// `TempDir` 则是对该路径的 RAII 持有（构造创建、析构删除，异常安全），供没有自建夹具的
// 用例（如 import_test 里直接用临时目录做 CompileManager 缓存根的场景）使用。
//
// 头文件实现纪律同 test/grammar_test_util.hpp / test/catch2_u8string_maker.hpp：全部
// inline、不依赖 Catch2（本头甚至不需要 Catch2）。
#ifndef TEMP_DIR_UTIL_HPP
#define TEMP_DIR_UTIL_HPP

#include <filesystem>
#include <string>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace biuc
{
    // 当前进程号（名字唯一性的来源；并行 ctest 的每个用例是独立进程）
    inline long processId()
    {
#if defined(_WIN32)
        return static_cast<long>(::_getpid());
#else
        return static_cast<long>(::getpid());
#endif
    }

    // 进程 + 序号双重唯一的临时目录**路径**（不创建目录）。
    // 形状：<temp_directory_path>/<prefix>-<pid>-<n>
    inline std::filesystem::path uniqueTempDir(const char *prefix)
    {
        static unsigned long long seq = 0;
        ++seq;
        std::string name(prefix != nullptr ? prefix : "biuc_test");
        name += "-";
        name += std::to_string(processId());
        name += "-";
        name += std::to_string(seq);
        return std::filesystem::temp_directory_path() / name;
    }

    // 上面路径的 RAII 持有：构造时创建，析构时递归删除。
    // 异常安全——Catch2 的 REQUIRE/CHECK 失败会以异常中止用例，析构仍会执行，
    // 因此用例中途失败也不会留下 /tmp 垃圾（并行下名字带 pid，不清就会越积越多）。
    struct TempDir
    {
        std::filesystem::path path;

        explicit TempDir(const char *prefix) : path(uniqueTempDir(prefix))
        {
            std::filesystem::create_directories(path);
        }

        ~TempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }

        TempDir(const TempDir &) = delete;
        TempDir &operator=(const TempDir &) = delete;
    };
} // namespace biuc

#endif // TEMP_DIR_UTIL_HPP
