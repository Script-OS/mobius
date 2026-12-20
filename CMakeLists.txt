cmake_minimum_required(VERSION 3.30.0)
project(mobius VERSION 0.1.0)

include(GNUInstallDirs)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)

include(CTest)
enable_testing()

include_directories(${CMAKE_CURRENT_BINARY_DIR})
configure_file(src/config.h.in config.h)

file(GLOB_RECURSE biuc_src "src/biuc/*.cpp")
list(REMOVE_ITEM biuc_src "${CMAKE_CURRENT_SOURCE_DIR}/src/biuc/main.cpp")

find_package(yaml-cpp 0.7 REQUIRED)
find_package(argparse CONFIG REQUIRED)  # CLI 接口解析（docs/cli.md §1；argparse v3.1，header-only，C++17）

# --- LSP（biu ls language server）---
# 固定 2.0.0 release commit，内置 JSON/LSP 类型与标准 IO；不额外引入 nlohmann_json。
include(FetchContent)
set(LSP_BUILD_EXAMPLES OFF CACHE BOOL "Build the lsp-framework examples" FORCE)
set(LSP_BUILD_TESTS OFF CACHE BOOL "Build the lsp-framework tests" FORCE)
set(LSP_INSTALL OFF CACHE BOOL "Configure lsp-framework install rules" FORCE)
FetchContent_Declare(lsp_framework
  GIT_REPOSITORY https://github.com/leon-bckl/lsp-framework.git
  GIT_TAG 2f7224dfa99f0afe23220a80dd327d3cfe2944b4)
FetchContent_MakeAvailable(lsp_framework)

# --- GMP（builtin.Int 大整数底层；docs/runtime/bigint.md）---
# 载荷 limb 直接使用 GMP 的 mp_limb_t，后续算术经 mpn（low-level）实现。
# Debian/Ubuntu 的 gmp.h 位于 /usr/include/<arch>（多架构 include 目录），故显式给出提示路径。
find_path(GMP_INCLUDE_DIR gmp.h HINTS /usr/include/${CMAKE_LIBRARY_ARCHITECTURE})
find_library(GMP_LIBRARY NAMES gmp)
if(NOT GMP_INCLUDE_DIR OR NOT GMP_LIBRARY)
  message(FATAL_ERROR "未找到 libgmp（builtin.Int 依赖，docs/runtime/bigint.md）")
endif()

# --- MLIR（编译器中间语言，docs/compile.md §1）---
# 本机 MLIR 20.1.8 装于 /usr/lib/llvm-20；该安装的 MLIRConfig.cmake 依赖
# find_package(LLVM 20.1.8 EXACT REQUIRED CONFIG)，本机无 LLVM 20 cmake 配置，
# find_package(MLIR) 不可用 → 按 MLIR_ROOT 直接定位头文件与库。
# MLIR C++ API 头依赖 LLVM 头（llvm/Support 等，由 llvm-20-dev 提供，版本与 MLIR 同构建）。
# 注意：C++ API（mlir/ 头，mlir_gen_test 用）实现全部位于 libMLIR.so
# （FuncOp::create / LLVMPointerType::get / ModuleOp::create 等符号）；仅 mlir-c/ 的
# C API 符号拆分在静态库 libMLIRCAPIIR.a 中（mlirContextCreate 等，冒烟测试用），
# 故冒烟测试同时链接 MLIR_CAPI_LIBRARY（静态 C API）+ MLIR_LIBRARY（核心符号）+
# 系统 libLLVM；生成测试（C++ API）仅需 MLIR_LIBRARY + 系统 libLLVM。
set(MLIR_ROOT "/usr/lib/llvm-20" CACHE PATH "MLIR 安装根目录（含 include/mlir、lib/libMLIR.so）")
find_path(MLIR_INCLUDE_DIR mlir/IR/MLIRContext.h PATHS "${MLIR_ROOT}/include" NO_DEFAULT_PATH)
find_library(MLIR_LIBRARY MLIR PATHS "${MLIR_ROOT}/lib" NO_DEFAULT_PATH)
find_library(MLIR_CAPI_LIBRARY MLIRCAPIIR PATHS "${MLIR_ROOT}/lib" NO_DEFAULT_PATH)
find_library(MLIR_LLVM_SYSTEM_LIBRARY NAMES LLVM-20)  # libMLIRCAPIIR.a 引用 LLVM 符号，需直接链接（本机 /lib/x86_64-linux-gnu/libLLVM-20.so）
if(NOT MLIR_INCLUDE_DIR OR NOT MLIR_LIBRARY OR NOT MLIR_CAPI_LIBRARY OR NOT MLIR_LLVM_SYSTEM_LIBRARY)
  message(FATAL_ERROR "未找到 MLIR（MLIR_ROOT=${MLIR_ROOT}）；中间语言依赖 MLIR（docs/compile.md §1）")
endif()

add_library(biuc_core STATIC ${biuc_src})
# MLIR：compile() 现在真正执行 AST→MLIR 降级（generateIR，docs/compile.md §9）——
# biuc_core 需要 MLIR 头与实现（PUBLIC 传递到 compiler / unit_test）。
# ${CMAKE_CURRENT_SOURCE_DIR}/src：前端与运行时**共享纯常量头**（src/biu_rt/op_enum.h 的
# 运算符编号契约）——biuc_core 不链接 biu_rt，只包含这一份零依赖定义，避免两边各写一套
# 数字（docs/grammar/exp.md §9.4）。
target_include_directories(biuc_core PUBLIC ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src ${MLIR_INCLUDE_DIR})
target_include_directories(biuc_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt)
target_link_libraries(biuc_core PUBLIC pcre2-8 yaml-cpp argparse::argparse lsp ${MLIR_LIBRARY} ${MLIR_LLVM_SYSTEM_LIBRARY})  # argparse：CLI 接口解析（docs/cli.md §1），PUBLIC 供 unit_test 传递；lsp：biu ls

add_executable(compiler src/biuc/main.cpp)
target_link_libraries(compiler PRIVATE biuc_core)  # 编译器前端依赖 biuc_core；MLIR 接线见 mlir_smoke_test 与 docs/compile.md §1
set_target_properties(compiler PROPERTIES OUTPUT_NAME "biu")  # 程序名 biu（docs/cli.md §1）

# --- runtime ---
# 语言运行时动态库（纯 C 实现，导出 C ABI；GC 组件见 docs/runtime/gc.md，布局层见 docs/runtime/layout.md，
# 调用协议见 docs/runtime/call.md，类型系统见 docs/type_sys.md，builtin 内置模块见 docs/builtin.md，
# 保序 hash 表工具类见 docs/runtime/hash_map.md；murmur 为开源代码，原样编入不改动——
# 其 rotl32/rotl64 为 C99 语义的 inline（非 static），无优化编译下 GCC 不内联也不导出符号，
# 故对该文件单独加 -O2（仅编译选项，源码零改动）
add_library(biu_rt SHARED src/biu_rt/runtime.c src/biu_rt/gc/gc.c src/biu_rt/gc/mm.c src/biu_rt/gc/queue.c src/biu_rt/layout.c src/biu_rt/call.c src/biu_rt/type_sys.c src/biu_rt/builtin.c src/biu_rt/bigint.c src/biu_rt/str.c src/biu_rt/flt.c src/biu_rt/list.c src/biu_rt/dict.c src/biu_rt/set.c src/biu_rt/exception.c src/biu_rt/startup.c src/biu_rt/hash_map.c src/biu_rt/module_cache.c src/biu_rt/ops.c src/biu_rt/debug.c src/biu_rt/murmur/MurmurHash3.c)
set_source_files_properties(src/biu_rt/murmur/MurmurHash3.c PROPERTIES COMPILE_OPTIONS "-O2")
target_include_directories(biu_rt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt ${GMP_INCLUDE_DIR})
target_link_libraries(biu_rt PRIVATE mimalloc atomic ${GMP_LIBRARY})
set_target_properties(biu_rt PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})

# 编译器生成可执行文件时的运行时路径（docs/compile.md §7）：启动 C 的
# runtime.h / startup.h include 目录，以及 libbiu_rt.so 的链接/rpath 目录。
target_compile_definitions(biuc_core PRIVATE
  BIU_RT_INCLUDE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt"
  BIU_RT_LIBRARY_DIR="$<TARGET_FILE_DIR:biu_rt>"
  BIU_BUILD_TREE_ROOT="${CMAKE_CURRENT_BINARY_DIR}"
  BIU_INSTALL_PREFIX="${CMAKE_INSTALL_PREFIX}"
  BIU_INSTALL_BINDIR="${CMAKE_INSTALL_BINDIR}"
  BIU_INSTALL_INCLUDEDIR="${CMAKE_INSTALL_INCLUDEDIR}"
  BIU_INSTALL_LIBDIR="${CMAKE_INSTALL_LIBDIR}")
add_dependencies(compiler biu_rt)
target_link_libraries(compiler PRIVATE biu_rt)  # JIT 运行后端直接调用 libbiu_rt 的启动/运行时 API

# --- 安装（docs/packaging.md）---
# 安装用户运行 biu、生成原生程序以及分发项目许可证所需的内容：编译器、版本化
# runtime 库、启动头文件和许可证版权文件。测试目标、测试辅助文件和源码不进入安装树。
install(TARGETS compiler RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS biu_rt LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt/startup.h
  ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt/runtime.h
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/mobius)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
  DESTINATION ${CMAKE_INSTALL_DOCDIR}
  RENAME copyright)

# 安装后的 biu 需要找到同 prefix 的 libbiu_rt.so.0，以及不在 ldconfig 中的
# MLIR/LLVM 运行时目录（当前为 /usr/lib/llvm-20/lib）。不修改系统 ld.so 配置。
if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
  set_target_properties(compiler PROPERTIES INSTALL_RPATH "${CMAKE_INSTALL_LIBDIR}")
else()
  set_target_properties(compiler PROPERTIES INSTALL_RPATH "\$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
set_target_properties(compiler PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)

# --- tests ---
# 测试默认并行：CMAKE_CTEST_ARGUMENTS（CMake ≥ 3.17）会附加到生成的 test / RUN_TESTS 目标，
# 故 `ninja test` / `cmake --build build --target test` 默认并行执行。
#   --parallel（省略数量）= ctest ≥ 3.29 语义：并发度取处理器数，不把核数写死；
#   --output-on-failure   = 并行下只在失败时打印该用例输出，日志不乱。
# 裸 `ctest`（含 ctest --test-dir build）只能靠 `-j` 或环境变量 CTEST_PARALLEL_LEVEL——
# CMake 没有构建文件级的默认并发度开关（说明见 docs/PROJECT_OVERVIEW.md §8）。
set(CMAKE_CTEST_ARGUMENTS --parallel --output-on-failure)

find_package(Catch2 3 REQUIRED)
include(Catch)

file(GLOB_RECURSE biuc_test_src "test/*.cpp")
# mlir_smoke_test 与 mlir_gen_test 为独立测试（非 Catch2，各自注册 ctest 用例，需 MLIR 链接），不并入 unit_test
list(REMOVE_ITEM biuc_test_src "${CMAKE_CURRENT_SOURCE_DIR}/test/mlir_smoke_test.cpp")
list(REMOVE_ITEM biuc_test_src "${CMAKE_CURRENT_SOURCE_DIR}/test/mlir_gen_test.cpp")
add_executable(unit_test ${biuc_test_src})
target_include_directories(unit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt ${GMP_INCLUDE_DIR})
# 示例程序目录（grammar_test/<类别>/*.biu）在测试运行时按源码树路径读取（docs/grammar/import.md §7）
target_compile_definitions(unit_test PRIVATE MOBIUS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}" BIU_COMPILER_PATH="$<TARGET_FILE:compiler>")
target_link_libraries(unit_test PRIVATE biuc_core lsp Catch2::Catch2WithMain biu_rt atomic ${GMP_LIBRARY})  # 16 字节 CAS 需 libatomic（queue.h std::atomic<QueueCountPtr>）；GMP：测试用 mpz_t 作 builtin.Int 算术 oracle；lsp：LSP 协议测试
add_dependencies(unit_test compiler)
catch_discover_tests(unit_test)  # 当前 986 个 Catch2 用例逐个注册为 ctest 用例

# --- MLIR 冒烟测试（docs/compile.md §1/§9）---
# 独立于 unit_test：libMLIR.so 运行期依赖若无法解析仅本用例失败，不影响既有用例。
add_executable(mlir_smoke_test test/mlir_smoke_test.cpp)
target_include_directories(mlir_smoke_test PRIVATE ${MLIR_INCLUDE_DIR})
target_link_libraries(mlir_smoke_test PRIVATE ${MLIR_CAPI_LIBRARY} ${MLIR_LIBRARY} ${MLIR_LLVM_SYSTEM_LIBRARY})
add_test(NAME mlir_smoke_test COMMAND mlir_smoke_test)

# --- MLIR 生成测试（docs/compile.md §3/§9）---
# 纯 $IR 规则集 AST → MLIR（mlir_gen.hpp，header-only，biuc_core 不链接 MLIR）：
# 本用例包含该头，使用 MLIR C++ API（实现全部位于 libMLIR.so，docs/compile.md §3/§9），
# 与 unit_test 独立。
add_executable(mlir_gen_test test/mlir_gen_test.cpp)
# ${CMAKE_CURRENT_SOURCE_DIR}/src：mlir_gen.hpp → mlir_exp.hpp 包含 src/biu_rt/op_enum.h
# （运算符编号契约，docs/grammar/exp.md §9.4）
target_include_directories(mlir_gen_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${MLIR_INCLUDE_DIR})
target_link_libraries(mlir_gen_test PRIVATE ${MLIR_LIBRARY} ${MLIR_LLVM_SYSTEM_LIBRARY})
add_test(NAME mlir_gen_test COMMAND mlir_gen_test)

# --- Python 调试 UI 与 LLDB 插件集成测试（docs/debugging.md 阶段 3）---
# UI 控制逻辑只需 Python 3；LLDB 插件命令测试还需要可用的 LLDB（优先 lldb-20）。
find_package(Python3 COMPONENTS Interpreter QUIET)
find_program(LLDB_EXECUTABLE NAMES lldb-20 lldb)
if(Python3_Interpreter_FOUND)
  add_test(NAME vscode_debug_ui_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/vscode_debug_ui_test.py
            ${CMAKE_CURRENT_SOURCE_DIR})
  set_tests_properties(vscode_debug_ui_test PROPERTIES TIMEOUT 60)
  if(LLDB_EXECUTABLE)
    add_test(NAME lldb_plugin_test
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/lldb_plugin_test.py
              $<TARGET_FILE:compiler> ${LLDB_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(lldb_plugin_test PROPERTIES TIMEOUT 240)
  else()
    message(STATUS "LLDB 未找到，跳过 lldb_plugin_test")
  endif()
else()
  message(STATUS "Python3 未找到，跳过 vscode_debug_ui_test 与 lldb_plugin_test")
endif()

set(CPACK_PROJECT_NAME ${PROJECT_NAME})
set(CPACK_PROJECT_VERSION ${PROJECT_VERSION})
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/MobiusPackaging.cmake)
include(CPack)
