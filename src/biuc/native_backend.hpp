// 原生构建后端：MLIR → 原生对象 → 可执行文件（docs/compile.md §7/§8）。
#ifndef BIUC_NATIVE_BACKEND_HPP
#define BIUC_NATIVE_BACKEND_HPP

#include <filesystem>
#include <string>
#include <vector>

namespace biuc
{
    // 一个参与最终链接的 module（编译阶段保存的 MLIR 文本）。
    struct NativeModule
    {
        std::u8string fullName; // 规范 module 全名（含 package 首段）
        std::string mlir;       // CompileResult::mlir
    };

    // 将 modules 生成原生对象并链接为可执行文件 output。
    // 失败抛 std::runtime_error；成功时 output 为原子替换后的可执行文件。
    void linkNativeExecutable(const std::vector<NativeModule> &modules,
                              const std::u8string &entryFullName,
                              const std::filesystem::path &cacheDir,
                              const std::filesystem::path &output);
}

#endif // BIUC_NATIVE_BACKEND_HPP
