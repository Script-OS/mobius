// 入口 module 路径解析（docs/cli.md §3；CLI build/run 与 LSP 诊断共用）
//
// 解析顺序与错误文本是 CLI 的既有契约：先从路径确认 .biu 文件或带实现的目录 module
//（含 package.yaml 的目录按 <dir>/<package name>.biu，普通目录按 <dir>/<dir>.biu），
// 再确定包根并转成 ModulePath 交给 ModuleResolver。直接传入包根实现文件时规范化为
// 包根 module。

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

    // 解析入口为 (包路径, ModulePath)：目录自身含 package.yaml 时即包根（parts 为空）；
    // 否则从入口所在目录逐级向上找最近的 package.yaml 为包根；parts = 入口相对包根的
    // 分量（文件形态去掉 .biu 扩展名）。直接传入包根实现文件 <package name>.biu 时规范化为
    // 包根 module（空 parts）。解析失败时返回 nullopt。err 仅为接口兼容保留。
    std::optional<package::ModulePath> resolveEntryModulePath(
        const std::filesystem::path &entry, bool isDir,
        const std::shared_ptr<package::ModuleResolver> &resolver, std::string &err);
} // namespace biuc

#endif // BIUC_ENTRY_RESOLUTION_HPP
