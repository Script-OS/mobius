// 入口 module 路径解析（docs/cli.md §3；CLI build/run 与 LSP 诊断共用）
//
// 解析顺序与错误文本是 CLI 的既有契约：先从路径确认 .biu 文件或带实现的目录 module，
// 再以入口所在目录向上最近的 package.yaml 为包根（找不到则用入口所在目录），将入口
// 转为 ModulePath 交给 ModuleResolver。

#ifndef BIUC_ENTRY_RESOLUTION_HPP
#define BIUC_ENTRY_RESOLUTION_HPP

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "package.hpp"

namespace biuc
{
    // build 入口解析结果：implPath = 实现文件（.biu）；isDir = 目录形态入口。
    struct BuildEntry
    {
        std::filesystem::path implPath;
        bool isDir = false;
    };

    // 解析 build 入口 module：返回实现文件路径；失败时填充 err 并返回 nullopt。
    std::optional<BuildEntry> resolveBuildEntry(const std::filesystem::path &modulePath, std::string &err);

    // 解析入口为 (包路径, ModulePath)：从入口所在目录逐级向上找最近的 package.yaml 所在
    // 目录为包根；parts = 入口相对包根的分量（文件形态去掉 .biu 扩展名）。解析失败时
    // 返回 nullopt。err 仅为接口兼容保留，具体失败原因由调用方统一报告。
    std::optional<package::ModulePath> resolveEntryModulePath(
        const std::filesystem::path &entry, bool isDir,
        const std::shared_ptr<package::ModuleResolver> &resolver, std::string &err);
} // namespace biuc

#endif // BIUC_ENTRY_RESOLUTION_HPP
