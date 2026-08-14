cmake_minimum_required(VERSION 3.30.0)
project(mobius VERSION 0.1.0)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)

include(CTest)
enable_testing()

include_directories(${CMAKE_CURRENT_BINARY_DIR})
configure_file(src/config.h.in config.h)

file(GLOB_RECURSE biuc_src "src/biuc/*.cpp")
add_executable(compiler ${biuc_src})

target_link_libraries(compiler pcre2-8 ${llvm_libs})
set_target_properties(compiler PROPERTIES OUTPUT_NAME "biuc")

set(CPACK_PROJECT_NAME ${PROJECT_NAME})
set(CPACK_PROJECT_VERSION ${PROJECT_VERSION})
include(CPack)
