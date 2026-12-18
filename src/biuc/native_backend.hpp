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
        std::string debugMetadata; // CompileResult::debugMetadata（调试构建的 JSON；默认空）
    };

    // 将 modules 生成原生对象并链接为可执行文件 output。
    // debugInfo 开启时在降级管线中 materialize llvm.func 的调试作用域，使
    // .biu 源码行表进入对象/ELF；默认关闭，避免默认产物生成 compiled.mlir 行表。
    // 失败抛 std::runtime_error；成功时 output 为原子替换后的可执行文件。
    void linkNativeExecutable(const std::vector<NativeModule> &modules,
                              const std::u8string &entryFullName,
                              const std::filesystem::path &cacheDir,
                              const std::filesystem::path &output,
                              bool debugInfo = false);
}

#endif // BIUC_NATIVE_BACKEND_HPP
