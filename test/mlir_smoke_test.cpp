// MLIR 冒烟测试（独立于 unit_test，非 Catch2）
//
// 验证本机 MLIR 安装可被项目使用：头文件可用（mlir-c/IR.h）、libMLIR.so 可链接、
// 运行期可加载（mlirContextCreate 成功即证明 libMLIR.so 及其运行期依赖如
// libLLVM.so.20.1 在进程内可解析）。
//
// 背景（docs/compile.md §1）：
//   本机 MLIR 20.1.8 装于 /usr/lib/llvm-20。该安装的 MLIRConfig.cmake 依赖
//   find_package(LLVM 20.1.8 EXACT REQUIRED CONFIG)，而本机
//   /usr/lib/llvm-20/lib/cmake 下仅有 mlir/（无 llvm/ 目录），全机无 LLVM 20 的
//   cmake 配置 → find_package(MLIR REQUIRED CONFIG) 必然失败。故 CMakeLists.txt
//   按缓存变量 MLIR_ROOT 直接定位头文件与库（find_path / find_library），并链接
//   本用例。
//   本用例独立注册为 ctest 用例（mlir_smoke_test）：libMLIR.so 运行期依赖若无法
//   解析仅本用例失败，不影响 unit_test 的既有用例。

#include <mlir-c/IR.h>

int main()
{
    MlirContext ctx = mlirContextCreate();
    if (mlirContextIsNull(ctx))
    {
        return 1;
    }
    mlirContextDestroy(ctx);
    return 0;
}
