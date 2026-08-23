cmake_minimum_required(VERSION 3.30.0)
project(mobius VERSION 0.1.0)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)

include(CTest)
enable_testing()

include_directories(${CMAKE_CURRENT_BINARY_DIR})
configure_file(src/config.h.in config.h)

file(GLOB_RECURSE biuc_src "src/biuc/*.cpp")
list(REMOVE_ITEM biuc_src "${CMAKE_CURRENT_SOURCE_DIR}/src/biuc/main.cpp")

find_package(yaml-cpp 0.7 REQUIRED)

add_library(biuc_core STATIC ${biuc_src})
target_link_libraries(biuc_core PUBLIC pcre2-8 yaml-cpp)
target_include_directories(biuc_core PUBLIC ${CMAKE_CURRENT_BINARY_DIR})

add_executable(compiler src/biuc/main.cpp)
target_link_libraries(compiler PRIVATE biuc_core ${llvm_libs})
set_target_properties(compiler PROPERTIES OUTPUT_NAME "biuc")

# --- runtime ---
# 语言运行时动态库（纯 C 实现，导出 C ABI；GC 组件见 docs/runtime/gc.md，布局层见 docs/runtime/layout.md，
# 调用协议见 docs/runtime/call.md，类型系统见 docs/type_sys.md，builtin 内置模块见 docs/builtin.md）
add_library(biu_rt SHARED src/biu_rt/runtime.c src/biu_rt/gc/gc.c src/biu_rt/gc/mm.c src/biu_rt/gc/queue.c src/biu_rt/layout.c src/biu_rt/call.c src/biu_rt/type_sys.c src/biu_rt/builtin.c)
target_include_directories(biu_rt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt)
target_link_libraries(biu_rt PRIVATE mimalloc atomic)
set_target_properties(biu_rt PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})

# --- tests ---
find_package(Catch2 3 REQUIRED)
include(Catch)

file(GLOB_RECURSE biuc_test_src "test/*.cpp")
add_executable(unit_test ${biuc_test_src})
target_include_directories(unit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt)
target_link_libraries(unit_test PRIVATE biuc_core Catch2::Catch2WithMain biu_rt atomic)  # 16 字节 CAS 需 libatomic（queue.h std::atomic<QueueCountPtr>）
catch_discover_tests(unit_test)

set(CPACK_PROJECT_NAME ${PROJECT_NAME})
set(CPACK_PROJECT_VERSION ${PROJECT_VERSION})
include(CPack)
