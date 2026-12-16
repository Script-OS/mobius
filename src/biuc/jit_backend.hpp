// 生产 JIT 运行后端（docs/compile.md §7、docs/cli.md run）：将可达 module 的 MLIR
// 降级后逐个建立 MLIR ExecutionEngine，并由运行期启动入口执行入口 init。
#ifndef BIUC_JIT_BACKEND_HPP
#define BIUC_JIT_BACKEND_HPP

#include "native_backend.hpp"

#include <string>
#include <vector>

namespace biuc
{
    // modules 必须按依赖优先排序（CompileManager::collectReachableModules 的输出），
    // entryName 为入口 module 的规范全名，args 为不含程序名的启动参数。
    // 成功返回运行期启动 API 的退出码（入口 init 正常完成 0；运行期错误非 0）；
    // JIT 构建/符号解析失败抛 std::runtime_error。引擎与 module 在入口返回前保持存活。
    int runJitModules(const std::vector<NativeModule> &modules,
                      const std::u8string &entryName,
                      const std::vector<std::string> &args);
}

#endif // BIUC_JIT_BACKEND_HPP
