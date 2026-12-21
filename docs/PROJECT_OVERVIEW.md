# Mobius（biuc）项目全景概览

> 本文档基于对当前工作区源码与构建产物的只读调查生成，覆盖项目定位、技术栈、目录结构、整体架构、核心模块、实现状态与已知问题。

---

## 1. 项目概述

**Mobius**（v0.1.0）是一个面向 `.biu` 语言的编译器前端引导工程，当前实现的核心是可执行文件 **`biu`**。项目名中的 "bootstrap" 表明其定位：先用 C++ 写出第一版编译器（`cbiuc`，即 "C-based biu compiler"），后续在此基础上引导实现语言自身的编译器。

当前阶段覆盖**前端、MLIR 生成与原生构建后端**：一个缩进感知的词法分析器（Tokenizer）加上一套可组合的递归下降/运算符优先级语法规则框架（Parser），目标是把 `.biu` 源码解析成带规则键（RuleKey）与位置信息的 AST，并已内置一套"宏语句"文法（`macro block` / `macro stmt`，共三条宏语句规则）作为首批语法规则；宏引入操作经文件开头**编译器注释** `#biu:macro <qualified_name>` 触发（[compile.md](compile.md) §6.4）。**语义检查部分实现**（`biu build` 经 CompileManager 流程在解析成功后先执行 `CompileContext::semanticCheck(AST&)`——独立方法，驱动语义检查阶段并返回 **import 目标列表**（`builtin/import*` 四条规则登记目标，见 [compile.md](compile.md) §5/§6.1 与 [grammar/import.md](grammar/import.md) §3）：macro 语句语义检查——文件根 block 归属校验，直接 parent 为文件根 block 且祖父 rule 为 `builtin/moduleRoot`；不再登记——宏注册运行期经模块 macro 入口进行，见 [compile.md](compile.md) §5/§8）；**代码生成部分实现**——编译中间语言定为 **MLIR**（本机 20.1.8，`/usr/lib/llvm-20`），构建接线已完成（按 `MLIR_ROOT` 直接定位头文件与库，冒烟测试 `mlir_smoke_test` 与 `mlir_gen_test` 验证）；**AST→MLIR 降级的纯 `$IR` 部分已实现**——`$IR` 规则集定义（`$IR.module` / `$IR.func` / `$IR.macro_block` / `$IR.macro_block_add` / `$IR.macro_stmt`，见 [compile.md](compile.md) §3），SyntaxConvert 阶段已挂载（构造时先注册 `builtin/moduleRoot` 转换规则（最先注册、应用逆序最后执行，把根 rule 改为 `$IR/module`）、再注册 `builtin/commonBlock` 转换规则（把 moduleRoot 子0/子1 两个顶层 commonBlock 包装为两个 `$IR/func`），三条内置 macro 语句规则把自身转换为 `$IR/macro_*` 节点追加到 macro 入口 AST 并返回空数组，见 [compile.md](compile.md) §5/§6.2），纯 `$IR` AST → MLIR 生成函数 `generateIR(mlir::MLIRContext&, const AST&, moduleName)`（`src/biuc/mlir_gen.hpp`，header-only，**MLIR C++ API**：输入 `MLIRContext&`、返回 `mlir::OwningOpRef<mlir::ModuleOp>`，实现位于 `libMLIR.so`）已实现但**尚未接入 compile()**（**已接入 `compile()`**，生成的 MLIR 文本存入 `CompileResult::mlir`，见 [compile.md](compile.md) §1/§9）；**原生构建链路已实现**——`CompileManager::link` 收集依赖、将 MLIR 降为原生 PIC 对象，生成启动 `main`，用 `cc` 链接 `libbiu_rt.so`（rpath）并输出可执行文件（[compile.md](compile.md) §7/§8、[cli.md](cli.md) §3）；编译管线整体设计见 [compile.md](compile.md)（§1）。

当前 `main.cpp` 为 **CLI 入口**（argparse 解析，程序 `biu`，见 [cli.md](cli.md)）：子命令 `pkg init <name>`（初始化 package，创建 `package.yaml`）、`build <module> [-o <file>] [-g|--debug-info]`（按 CompileManager 流程执行：入口路径解析出包路径与目标 ModulePath → 当前工作目录下 `.biu_cache` 缓存目录 → `ModuleResolver` → `CompileManager` 的 `clean`/`emit`/`link`，见 [compile.md](compile.md) §8；`build` 生成可执行文件；`--lib` 动态库输出延期）、`run`（即时 JIT 执行）与 `fmt <path> [--check] [--stdout]`（格式化单文件/目录 `.biu`，见 [formatting.md](formatting.md)）；`ls` 启动 stdio language server（LSP，提供诊断、格式化、未保存文档覆盖与 full semantic tokens，见 [cli.md](cli.md) §9、[compile.md](compile.md) §12）。`demo.biu` 保留为示例源码。

配套的 VSCode 扩展位于 `tools/vscode`，提供 Mobius 语言支持（displayName `Mobius`、`.biu`、TextMate grammar/language configuration、`biu ls` 客户端、`mobius.compilerPath`、构建/运行/重启命令）、基于 CodeLLDB 的调试入口（自动加载随包 `biu_lldb.py` 与 `biu_codelldb_ui.py`、`mobius.lldb.pluginPath`、`Mobius: Debug Current File`、`Mobius: Debug File` / `Mobius: Debug Package` launch.json 模板与 `configurations` JSON 补全，模板启动前自动执行 `-g` 调试构建）以及 Run and Debug 侧栏中的原生 `Mobius` 语言调试视图（`Mobius: Show Language View`、`mobius.debug.showLanguageView`）；语言支持不依赖 CodeLLDB，调试功能需要 CodeLLDB。使用说明见 [tools/vscode/README.md](../tools/vscode/README.md)。

> 当前所有尚未处理 / 暂时留空的事项统一收录于 [roadmap.md](roadmap.md)（总表，随实现进度更新）。

---

## 2. 技术栈与构建系统

| 项目 | 内容 |
|---|---|
| 语言标准 | C++20（`-std=gnu++20`，`#include <bits/stdc++.h>` 风格） |
| 构建系统 | CMake ≥ 3.30 + Ninja |
| 编译器 | GCC 13（g++-13 / gcc-13，Debug 模式 `-g`） |
| 外部依赖 | PCRE2（8 位码宽，UTF-8 模式，链接 `pcre2-8`）；yaml-cpp（v0.7.0，系统安装，解析 `package.yaml`，链接 `yaml-cpp`）；mimalloc（GC 堆分配，链接 `mimalloc`）；GMP（libgmp 6.2.1，`builtin.Int` 大整数的 limb 类型与 `mpn` 算术，链接 `gmp`，见 [runtime/bigint.md](runtime/bigint.md)）；MLIR 20.1.8（`/usr/lib/llvm-20`，`libMLIR.so`（含 C++ API 实现，`mlir_gen_test` 用）+ C API 静态库 `libMLIRCAPIIR.a`（仅冒烟测试用）+ 系统 `libLLVM-20.so`；本机无 LLVM 20 cmake 配置，按 `MLIR_ROOT` 直接接线，见 [compile.md](compile.md) §1）；argparse（v3.1.0，装于 `/usr/local`，header-only C++17，`find_package(argparse)` 链接 `argparse::argparse`，CLI 参数解析，见 [cli.md](cli.md) §1）；lsp-framework（2.0.0，CMake FetchContent 固定 release commit `2f7224d`；C++20，MIT；自带 JSON 与 LSP 3.18 生成类型/标准 IO，LSP 元模型声明 CC BY 4.0；首次 CMake 配置需获取源码，见 [cli.md](cli.md) §9） |
| 测试框架 | Catch2（v3.14.0，装于 `/usr/local`，`find_package(Catch2)` 链接 `Catch2::Catch2WithMain`；Catch2 自身无构建期网络依赖（lsp-framework 首次 CMake 配置需 FetchContent 网络）；基础单元测试合并为单一目标 `unit_test`，由 `test/tokenizer_test.cpp`、`test/parser_test.cpp`（parser 引擎）、`test/macro_test.cpp`（宏文法集成）、`test/common_exp_test.cpp`（commonExp 一般表达式文法）、`test/package_test.cpp`（module/package 解析）、`test/queue_test.cpp`（无锁队列）、`test/gc_test.cpp`（GC）、`test/layout_test.cpp`（布局层）、`test/call_test.cpp`（调用协议）、`test/type_sys_test.cpp`（类型系统）、`test/builtin_test.cpp`（builtin 内置模块）、`test/int_test.cpp`（`builtin.Int` 大整数：表示 / 构造 / 全部数值运算符）、`test/string_test.cpp`（`builtin.Str` UTF-8 / 方法 / 运算符 / 迭代器）、`test/float_test.cpp`（`builtin.Float` binary64 / 算术 / 比较 / 双向转换）、`test/list_test.cpp`（`builtin.List` 泛型 / 容量 / 方法 / Index ref / 迭代器）、`test/dict_test.cpp`（`builtin.Dict` 键值容器 / Hashable / Index ref / 迭代器）、`test/set_test.cpp`（`builtin.Set` 唯一元素 / Hashable / 方法 / 集合运算符 / 迭代器）、`test/exception_test.cpp`（运行期异常状态 / Exception class / legacy 错误规范化）、`test/hash_map_test.cpp`（保序 hash 表）、`test/compile_test.cpp`（编译上下文骨架）、`test/format_test.cpp`（AST 注释保留与格式化器）、`test/jit_run_test.cpp`（生产 JIT 运行后端）、`test/startup_test.cpp`（运行期启动参数 API）、`test/lsp_support_test.cpp`（LSP 诊断位置/UTF-16 token 映射）、`test/lsp_server_test.cpp`（`biu ls` 协议集成）、`test/semantic_highlight_test.cpp`（compiler 语义/词法高亮 token 收集）、`test/cli_test.cpp`（CLI 接口）、`test/compile_manager_test.cpp`（CompileManager 编译管理）、`test/module_cache_test.cpp`（moduleCache 模块实例缓存）、`test/ops_test.cpp`（ops 通用操作：`biu_get`/`biu_get_fast`/`biu_set`/`biu_set_fast`/`biu_import`/`biu_compare`/`biu_bytes_new`/`biu_scope_define`/`biu_scope_reserve`）、`test/import_test.cpp`（import 语句：解析 / 语义 / `$IR` / MLIR / CompileManager / JIT 执行）、`test/exp_lowering_test.cpp`（commonExp 求值 lowering：帧原语 / MLIR 结构 / 编译期错误 / 词法作用域 / JIT 执行）、`test/scope_test.cpp`（编译期词法作用域解析）、`test/var_test.cpp`（变量定义与初始化语句 `let` / `const`）、`test/ref_test.cpp`（ref 表达式组件 `refExp`）、`test/assign_test.cpp`（赋值语句 `assignStmt`）、`test/block_category_test.cpp`（commonBlock 的 block-category 转换）、`test/control_test.cpp`（if / elif / else 条件控制语句）、`test/iter_test.cpp`（迭代协议 `builtin.Iterable` / `builtin.Iterator` 与三原语）、`test/loop_test.cpp`（循环 / 块区域控制语句 while / for / block / `~>` / break / continue）、`test/func_test.cpp`（函数定义与闭包定义槽五原语 §13）、`test/closure_test.cpp`（闭包捕获分析 `irClosurePlanOf` 纯 AST 单测）、`test/def_test.cpp`（函数定义语句 `def`：文法 / 语义 / `$IR` / MLIR 结构 / JIT 端到端与嵌套闭包）、`test/return_test.cpp`（返回语句 `returnStmt`：文法形状 / `category=0` 不分组 / `$IR` / 位置限制 / MLIR 结构）、`test/enum_test.cpp`（enum 定义语句 `enumStmt` 与 `enumBlock` 专用块：文法 / 块拒绝非枚举项 / 属性 / `$IR` / 分组 / 语义 / MLIR 结构 / JIT 对象形状与元类型关系 / const 拒写）、`test/interface_test.cpp`（interface 定义语句 `interfaceStmt` 与 `interfaceBlock` 专用块：文法 / 块拒绝非成员 / 成员形态 / 属性 / `$IR` / 分组 / 语义 / MLIR 结构 / JIT 对象形状与可读写性 tag / duck-typing / const 拒写）、`test/debug_inspection_test.cpp`（运行时调试检查 ABI：当前上下文/帧/closure/实例成员读取/通用值树/var_desc 格式化）五十个源文件组成；`test/mlir_smoke_test.cpp` 与 `test/mlir_gen_test.cpp` 为独立 MLIR 测试（非 Catch2，前者冒烟、后者 `$IR` AST→MLIR 生成），单独注册 ctest；另有 `test/lldb_plugin_test.py` 独立注册 `lldb_plugin_test`（需要 Python3 + LLDB）与 `test/vscode_debug_ui_test.py` 独立注册 `vscode_debug_ui_test`（仅需 Python3）） |
| VSCode 扩展 | TypeScript 5.9 + Node.js 24；位于 `tools/vscode`；esbuild 打包 `dist/extension.js`，`vscode-languageclient` 12 连接既有 `biu ls`；CodeLLDB `lldb` 调试配置 provider 自动加载由构建复制到 `resources/lldb/` 的 LLDB 插件与只读桥接脚本，提供 `Mobius: Debug File` / `Mobius: Debug Package` launch.json 模板（模板启动前自动执行 `-g` 调试构建）与 `launch.json` `configurations` JSON 补全（`jsonc-parser` 直接依赖，由 esbuild 打包；Add Configuration 按钮通过 `onCommand:debug.addConfiguration` 激活并直接显示两个 Mobius 模板条目），语言服务器按需启动（仅编辑 `launch.json` 不启动，打开 `.biu` 或显式重启时启动），并通过 Run and Debug 侧栏原生 TreeView 提供 `Mobius` 语言调试视图；`npm run build` / `npm test` / `npm run package`（`@vscode/vsce` 生成 VSIX）；不新增随包资源；语言支持只依赖 VSCode 与 `biu`，调试入口额外需要 CodeLLDB |
| VSCode 扩展测试 | `tools/vscode/test` 使用 Node 内置测试运行器（`npm test`，60 用例）：扩展 manifest/activation（含 `onCommand:debug.addConfiguration`、无 Mobius initial provider/`debuggers`）/breakpoint/language contribution、TextMate grammar/language configuration、编译器路径/可执行文件解析、`biu ls` 启动配置与客户端生命周期、命令保存失败、CodeLLDB 配置注入/插件路径/桥接脚本与字符串摘要设置注入/调试构建参数与输出隔离、launch 模板与构建入口分类/配置准备、Mobius 工作区检测缓存、`launch.json` JSONC 插入、调试视图状态映射、文档校验；不纳入 ctest |
| VSCode 调试 UI 测试 | `test/vscode_debug_ui_test.py`（纯 Python，10 用例，不导入 `lldb`/`codelldb`）：桥接数据/生命周期、`extension_message`、语言帧/作用域/外层帧、按需值树、stop 生命周期、运行/无目标/无帧/查询错误与服务版本状态；Python 可用时注册 CTest `vscode_debug_ui_test` |
| 目标产物 | 可执行文件 `biu`（CMake target 名 `compiler`）；运行时动态库 `libbiu_rt.so`（target `biu_rt`，纯 C 实现、导出 C ABI，含 GC / 布局层 / 调用协议 / 类型系统 / builtin 内置模块 / bigint 组件，见 [runtime.md](runtime/runtime.md)、[gc.md](runtime/gc.md)、[layout.md](runtime/layout.md)、[call.md](runtime/call.md)、[type_sys.md](type_sys.md) 与 [builtin.md](builtin.md)） |
| 版本宏 | 由 `src/config.h.in` 经 `configure_file` 生成 `build/config.h` |

`CMakeLists.txt` 要点：

```cmake
cmake_minimum_required(VERSION 3.30.0)
project(mobius VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 20)
file(GLOB_RECURSE biuc_src "src/biuc/*.cpp")
list(REMOVE_ITEM biuc_src "${CMAKE_CURRENT_SOURCE_DIR}/src/biuc/main.cpp")
find_package(yaml-cpp 0.7 REQUIRED)                        # package.yaml 解析（yaml-cpp 0.7.0，目标名 yaml-cpp）
find_package(argparse CONFIG REQUIRED)                     # CLI 接口解析（argparse v3.1，header-only，C++17，docs/cli.md §1）

# --- LSP（biu ls language server）---
# FetchContent 固定 2.0.0 release commit；自带 JSON/LSP 类型，不新增 nlohmann_json。
include(FetchContent)
set(LSP_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LSP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LSP_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(lsp_framework
  GIT_REPOSITORY https://github.com/leon-bckl/lsp-framework.git
  GIT_TAG 2f7224dfa99f0afe23220a80dd327d3cfe2944b4)
FetchContent_MakeAvailable(lsp_framework)
# --- GMP（builtin.Int 大整数底层，docs/runtime/bigint.md）---
find_path(GMP_INCLUDE_DIR gmp.h HINTS /usr/include/${CMAKE_LIBRARY_ARCHITECTURE})
find_library(GMP_LIBRARY NAMES gmp)                        # 缺失 → FATAL_ERROR
# --- MLIR（编译器中间语言，docs/compile.md §1）---
# 本机 MLIR 20.1.8 装于 /usr/lib/llvm-20；该安装无 LLVM 20 cmake 配置，find_package(MLIR) 不可用
# → 按 MLIR_ROOT 直接定位：头文件 + libMLIR.so（C++ API 实现全部在其中，生成测试用）
#   + C API 静态库 libMLIRCAPIIR.a（mlir-c/ 的 C API 符号，仅冒烟测试用）+ 系统 libLLVM-20.so
set(MLIR_ROOT "/usr/lib/llvm-20" CACHE PATH "MLIR 安装根目录（含 include/mlir、lib/libMLIR.so）")
find_path(MLIR_INCLUDE_DIR mlir/IR/MLIRContext.h PATHS "${MLIR_ROOT}/include" NO_DEFAULT_PATH)
find_library(MLIR_LIBRARY MLIR PATHS "${MLIR_ROOT}/lib" NO_DEFAULT_PATH)
find_library(MLIR_CAPI_LIBRARY MLIRCAPIIR PATHS "${MLIR_ROOT}/lib" NO_DEFAULT_PATH)
find_library(MLIR_LLVM_SYSTEM_LIBRARY NAMES LLVM-20)       # C API 静态库引用 LLVM 符号，需直接链接
add_library(biuc_core STATIC ${biuc_src})                       # 核心库：全部 src/biuc/*.cpp（不含 main.cpp）
target_link_libraries(biuc_core PUBLIC pcre2-8 yaml-cpp argparse::argparse lsp)  # PUBLIC：unit_test 经 biuc_core 传递获得 argparse/lsp 头
add_executable(compiler src/biuc/main.cpp)                      # CLI 入口（程序 biu，docs/cli.md）
target_link_libraries(compiler PRIVATE biuc_core)               # 编译器前端依赖 biuc_core；MLIR 接线见 mlir_smoke_test 与 docs/compile.md §1
set_target_properties(compiler PROPERTIES OUTPUT_NAME "biu")    # 程序名 biu（docs/cli.md §1）
# 运行时动态库 biu_rt（纯 C 实现，导出 C ABI；含 GC / 布局层 / 调用协议 / 类型系统 / builtin 内置模块组件，见 docs/runtime/runtime.md、gc.md、layout.md、call.md、docs/type_sys.md 与 docs/builtin.md）
add_library(biu_rt SHARED src/biu_rt/runtime.c src/biu_rt/startup.c src/biu_rt/gc/gc.c src/biu_rt/gc/mm.c src/biu_rt/gc/queue.c src/biu_rt/layout.c src/biu_rt/call.c src/biu_rt/type_sys.c src/biu_rt/builtin.c src/biu_rt/bigint.c src/biu_rt/str.c src/biu_rt/flt.c src/biu_rt/list.c)
target_include_directories(biu_rt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt ${GMP_INCLUDE_DIR})  # gc.h 依赖 runtime.h；layout.h 依赖 gc/gc.h；type_sys.h 依赖 layout.h；call.h 依赖 type_sys.h；bigint.h 依赖 gmp.h
target_link_libraries(biu_rt PRIVATE mimalloc atomic ${GMP_LIBRARY})                              # GC 堆分配 + 16 字节 CAS + 大整数 limb/算术
set_target_properties(biu_rt PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})
find_package(Catch2 3 REQUIRED)                             # Catch2 v3.14.0（/usr/local）
include(Catch)
# 基础单元测试合并为单一 target：GLOB 收集 test/*.cpp（tokenizer / parser 引擎 / 宏文法 / module·package / queue / gc / 布局 / 调用协议 / 类型系统 / builtin / hash 表 / 编译上下文骨架 / CompileManager / CLI）→ build/unit_test
file(GLOB_RECURSE biuc_test_src "test/*.cpp")   # 新增测试源文件无需改 CMakeLists（重新 configure 生效）
list(REMOVE_ITEM biuc_test_src "${CMAKE_CURRENT_SOURCE_DIR}/test/mlir_smoke_test.cpp")  # 独立冒烟测试，不并入 unit_test
list(REMOVE_ITEM biuc_test_src "${CMAKE_CURRENT_SOURCE_DIR}/test/mlir_gen_test.cpp")    # 独立 $IR→MLIR 生成测试，不并入 unit_test（需 MLIR include/链接）
add_executable(unit_test ${biuc_test_src})
target_include_directories(unit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/biu_rt ${GMP_INCLUDE_DIR})   # 测试包含 biu_rt 头（queue.h / gc.h / layout.h / call.h / type_sys.h / bigint.h）
target_compile_definitions(unit_test PRIVATE BIU_COMPILER_PATH="$<TARGET_FILE:compiler>") # LSP 协议测试启动已构建的 biu
add_dependencies(unit_test compiler)
target_link_libraries(unit_test PRIVATE biuc_core lsp Catch2::Catch2WithMain biu_rt atomic ${GMP_LIBRARY}) # lsp：LSP 协议测试；运行时动态库 + libatomic + GMP（测试用 mpz_t 作 builtin.Int oracle）
set(CMAKE_CTEST_ARGUMENTS --parallel --output-on-failure)   # 测试默认并行：附加到 test / RUN_TESTS 目标；--parallel 省略数量 = 处理器数（不写死核数）
catch_discover_tests(unit_test)                             # ctest 逐个注册 988 个用例
# MLIR 冒烟测试（独立于 unit_test，docs/compile.md §1/§9）：libMLIR.so 运行期依赖若无法解析仅本用例失败
add_executable(mlir_smoke_test test/mlir_smoke_test.cpp)
target_include_directories(mlir_smoke_test PRIVATE ${MLIR_INCLUDE_DIR})
target_link_libraries(mlir_smoke_test PRIVATE ${MLIR_CAPI_LIBRARY} ${MLIR_LIBRARY} ${MLIR_LLVM_SYSTEM_LIBRARY})
add_test(NAME mlir_smoke_test COMMAND mlir_smoke_test)
# MLIR 生成测试（独立于 unit_test，docs/compile.md §3/§9）：纯 $IR AST → MLIR（generateIR，mlir_gen.hpp）
# 使用 MLIR C++ API（DialectRegistry 注册 func/llvm 方言 → MLIRContext），实现全部位于 libMLIR.so
add_executable(mlir_gen_test test/mlir_gen_test.cpp)
target_include_directories(mlir_gen_test PRIVATE ${MLIR_INCLUDE_DIR})
target_link_libraries(mlir_gen_test PRIVATE ${MLIR_LIBRARY} ${MLIR_LLVM_SYSTEM_LIBRARY})
add_test(NAME mlir_gen_test COMMAND mlir_gen_test)
# std::u8string / char8_t 打印特化：test/catch2_u8string_maker.hpp（Catch2 StringMaker）
```

> 注：构建目录中的 `compile_commands.json` 与 `CMakeCache.txt` 记录的原始源码路径为 `/home/azurity/projects/toys/mobius-bootstrap/cbiuc-2026-2/`（本工作区为其拷贝）。

---

## 3. 目录结构

```
.
├── CMakeLists.txt            # CMake 构建脚本（项目 mobius v0.1.0，产物 biu）
├── demo.biu                  # 演示源码：macro block demo + macro stmt dbgStmt
├── docs/
│   ├── builtin.md            # builtin 内置模块规格（一般对象布局、builtin 中的对象、两个标准接口，见 §5）
│   └── …                     # 其余规格文档（type_sys / roadmap / runtime / grammar 等）
├── src/
│   ├── config.h.in           # 版本宏模板（生成 build/config.h）
│   ├── biu_rt/
│   │   ├── runtime.c       # 运行时动态库入口翻译单元（libbiu_rt.so，纯 C 实现、导出 C ABI，见 runtime.md）
│   │   ├── runtime.h       # 运行时公共类型：gc_head / 六类型结构 / biu_field / runtime_ctx 前置声明 / BIU_FN / biu_runtime_create_module 声明
│   │   ├── startup.c       # 可执行文件启动 API：biu_runtime_run_module（GC/runtime/builtin/入口 init/异常退出码与回收）
│   │   ├── startup.h       # 启动 API 声明（供生成的可执行启动文件 include）
│   │   ├── debug.h          # 调试检查只读 ABI（当前上下文/帧/closure/成员/通用值树/var_desc 读取与格式化，docs/runtime/debug.md）
│   │   ├── debug.c          # 调试检查实现（调试帧栈、debug 槽保存 callee、实时定义点 closure、成员读取、通用值树、var_desc 格式化）
│   │   ├── layout.h        # 布局层 API：虚拟栈帧（BIU_FRAME_* 槽位常量）/ closure 作用域链（BIU_CLOSURE_PARENT_FIELD / BIU_CLOSURE_VAR_BASE）/ var_desc 占位（见 layout.md）
│   │   ├── layout.c        # 布局层实现：biu_frame_create / biu_frame_link / biu_frame_unlink / biu_closure_create(_with_parent) / biu_var_create
│   │   ├── call.h          # 调用协议 API：struct runtime_ctx 完整定义 / biu_call（见 call.md；类型检查声明已迁入 type_sys.h）
│   │   ├── call.c          # 调用协议实现：biu_call（位置/命名填充、默认值工厂、类型检查经 biu_obj_is_type、error 哨兵）
│   │   ├── op_enum.h                 # 运算符编号契约（biu_op_pos / biu_op_index，零依赖、前端共用）
│   │   ├── builtin_var_enum.h        # builtin 23 个导出变量的下标契约（biu_builtin_var_index / _name，零依赖、前端共用）
│   ├── type_sys.h      # 类型系统布局常量与 API：BIU_FUNC_* / BIU_PARAM_* / BIU_MEMBER_INDEX_* / BIU_CLASS_* / BIU_TYPE_SPEC_* / BIU_TYPE_VAR_* / BIU_ENUM_* / BIU_SYMBOL_* / BIU_INTERFACE_* / BIU_TYPE_EXP_*（8 个 extendType 互异）、BIU_OP_*（运算符索引表与 op_impl_list 步长/偏移）、runtime_ctx.builtins（biu_ptr = builtin module 对象锚点，init 填充）、biu_new / biu_type_spec / biu_fill_type_var / biu_resolve_param_constraint / biu_vtable_create / biu_obj_is_type(ctx,..) / biu_type_is_type(ctx,..) / biu_call_op_at（运算符重载分派，按索引）+ biu_call_op（按符号量）+ biu_op_impl_add（`@op` 的运算符实现登记）+ biu_func_obj_derive / biu_super（`__init__` 原型派生与 `super` 调用）（见 docs/type_sys.md）
│   │   ├── type_sys.c      # 类型系统实现：extendType 分派识别、类型判定（biu_type_is_type(ctx,..) / biu_obj_is_type(ctx,..)，锚点经 ctx->builtins（builtin module 对象，按名解析））、类型特化、占位符消去、参数约束惰性消解、类实例化、vTable 生成、运算符索引表与 __op_table 校验、运算符重载分派 biu_call_op_at（按索引；biu_call_op 为符号量包装）
│   │   ├── builtin.c       # builtin 内置模块：两个标准模块入口（biu_module$init$builtin 构造 module 对象 + builtin 内容对象并填充 closure（27 个模块变量，None…Set，Bool/Operator 为枚举对象各带符号表；Int 为普通 class，`__op_table` 装 14 个原生运算符 + Convert→Float；Str 为 UTF-8 字符串 class；Float 为 binary64 class；List / Dict / Set 为泛型容器 class）/ biu_module$macro$builtin 无操作），见 docs/builtin.md
│   │   ├── bigint.h        # builtin.Int：$impl 载荷结构（int32_t size 带符号 limb 数 + 内联 mp_limb_t 数组，mpz_t 布局）、C API 契约（biu_int_class / is / impl_of / new / from_u64 / from_i64 / from_decimal / 比较 / 取负 / 加减乘除余 / 位运算 / 移位 / hash32 / install_prefill / install_ops），见 docs/runtime/bigint.md
│   │   ├── bigint.c        # builtin.Int 实现：载荷校验、规范化构造、biu_new 零值预填充、mpn 算术 / 位运算 / 移位 / 32 位 Hash、__op_table 装配
│   │   ├── str.h           # builtin.Str / 迭代器布局常量与 C API（class / 方法 / Add/Compare/Hash / iter 原语）
│   │   ├── str.c        # builtin.Str 实现：UTF-8 校验、class / prefill、char/order/dup/length/size、Add/Compare/Hash、只读迭代器
│   │   ├── flt.h           # builtin.Float 布局常量与 C API（binary64 / 算术 / Compare / 双向 Convert）
│   │   ├── flt.c           # builtin.Float 实现：class / prefill、IEEE 算术、Compare、Int↔Float 转换、Int Convert 接入
│   │   ├── list.h          # builtin.List 布局常量与 C API（泛型存储 / 方法 / Index ref / 迭代器）
│   │   ├── list.c          # builtin.List 实现：泛型 class / prefill、容量、方法、Index ref、迭代器
│   │   ├── utf8.h          # 严格 UTF-8 解码 / 编码辅助（runtime 与前端字面量共用）
│   │   ├── gc/             # GC 组件（对象结构、三色标记、pin/unpin、mm 封装、无锁队列，见 gc.md）
│   │       ├── gc.h        # GCState / GCType / 标记编码 / createGC* / GCCollect / GCLoop 等 API
│   │       ├── gc.c        # GC 实现：createGCState、三阶段（prepare/mark/sweep）、releaseGCItem
│   │       ├── mm.h        # mm_heap（used/hook/impl）与分配/释放 API
│   │       ├── mm.c        # mm 封装：默认堆 / GC 堆、used 记账、钩子触发
│   │       ├── queue.h     # 无锁 Michael–Scott 队列（QueueCountPtr / Queue / QueueNode）
│   │       └── queue.c     # LockFreeEnQueue / LockFreeDeQueue / 简单版 EnQueue/DeQueue
│   └── biuc/
│       ├── cli.cpp            # CLI 实现（argparse 解析 + pkg/build/run/ls/fmt 子命令分派，见 docs/cli.md）
│       ├── entry_resolution.cpp # 共享入口解析实现（resolveBuildEntry / resolveEntryModulePath；CLI/LSP 共用）
│       ├── entry_resolution.hpp # 入口解析内部接口（build 入口文件/目录形态 + package 相对 ModulePath）
│       ├── lsp_server.cpp     # biu ls 服务实现（lsp-framework stdio 端点、生命周期、文档同步、诊断、格式化、full semantic tokens 能力/请求/版本缓存编码、临时编译目录）
│       ├── lsp_server.hpp     # language server 入口（runLanguageServer）
│       ├── lsp_support.cpp    # LSP 辅助实现（编译器错误解析、路径规范化、UTF-16 Range 与 token span 长度映射）
│       ├── lsp_support.hpp    # LSP 诊断位置/编译器错误解析接口
│       ├── format.cpp         # 格式化器实现（原始 AST 注释保留 + token 流规范渲染 + 结构/空行/注释处理，见 docs/formatting.md）
│       ├── jit_backend.cpp     # 生产 JIT 运行后端（依赖优先逐 module MLIR ExecutionEngine、运行时库符号、跨 module init 注册、执行入口）
│       ├── jit_backend.hpp     # 生产 JIT 运行后端接口（runJitModules）
│       ├── format.hpp         # 格式化器 API（formatSource，见 docs/formatting.md）
│       ├── cli.hpp            # CLI 接口（runArgs / run）
│       ├── compile.hpp        # 编译上下文（词法读取器 + 语法解释环境（ctor 装配 commonExp 一般表达式文法——initCommonExp 14 层 opTable + Var/Int/Str/Self 原子，见 docs/grammar/exp.md）+ transform 规则表 + 公开内容登记 + import 目标收集（imports 成员）与 import 编译期状态（importState：resolver / currentModule / entries / rootScope / results）+ 编译器注释解析 parseCompilerComments（返回 ModulePath 列表）+ semanticCheck / runTransforms 管线，见 docs/compile.md §2/§5/§6.4）
│       ├── compile_manager.hpp # CompileManager 编译管理（结果缓存 / 编译队列 / 单 worker / emit 返回可等待对象（co_await / wait）/ 环检测 / link 原生链接 / collectReachableModules 依赖优先快照 / 可选 highlightTokens 收集，见 docs/compile.md §6/§8/§12）
│       ├── compile_manager.cpp # CompileManager 实现（cpp20 协程 compile：上下文（含 importState.resolver/currentModule）→ 编译器注释解析（返回 macro-import 目标 ModulePath 列表）→ 目标 emit + co_await 等待 → parse → semanticCheck（返回 import 目标列表）→ import 目标 emit + co_await → resolveImportBindings（目标 publics 校验）→ transform → generateIR（MLIR 文本存入 CompileResult::mlir；可选 highlight token sink）+ publics / highlightTokens 随结果缓存；collectReachableModules 依赖优先去重；link 复用快照并调用原生后端）
│       ├── native_backend.cpp # 原生构建后端：MLIR 解析/LLVM 转换/TargetMachine 对象生成、生成启动 C、cc 编译与链接、rpath 与原子输出
│       ├── native_backend.hpp # 原生构建后端接口（NativeModule / linkNativeExecutable）
│       ├── constants.cpp     # token 正则常量定义（PCRE2 UTF-8 模式串）
│       ├── macro.hpp         # 内置宏文法（macro block / macro block_add / macro stmt + 宏表达式文法；import 为保留关键字）
│       ├── exp.hpp            # 一般表达式文法 commonExp（header-only inline：CommonExpId 枚举 / initCommonExp 装配 14 层 opTable + Var/Int/Str 操作数原子 + 关键字原子 Self（表示当前类型的 TypeVar）与 self（读取当前函数对象接收者槽）+ not/is/and/xor/or/await 六个保留关键字；initExpStmtTransforms 注册 builtin/expression-stmt → $IR/exp 转换规则 + normalizeCommonExpVarLike 规整 VarLike 节点；compile.hpp 与测试夹具共用（test/grammar_test_util.hpp makeStandardBlock），见 docs/grammar/exp.md §9）
│       ├── import.hpp        # import 语句（header-only inline：initImportsStmt 装配四条语句规则 importMod/importModAlias/importVar/importVarAlias + 关键字 import/from/as；三阶段回调——语义检查（放置检查 + ROOT/LIBS 头解析 + builtin 特例 + 逐前缀 resolver 解析 + 依赖目标登记）/ 变量名注册（根 scope 绑定名 + publics）/ SyntaxConvert（→ $IR/import）；ImportState / ImportEntry / ResolvedImport / importStmtInfo / importBuiltinPublics / resolveImportBindings，见 docs/grammar/import.md）
│       ├── main.cpp          # CLI 入口（argparse，程序 biu；仅保留 biuc::cli::run 薄包装，见 docs/cli.md）
│       ├── ref.hpp           # ref 表达式组件（header-only inline：makeRefExp 装配 refExp = Keyword("ref") + Symbol("(") + commonExp + (Symbol(",") + commonExp)? + Symbol(")") + 槽位回退分支 commonExp，并登记保留关键字 ref；normalizeRefExp 把无 rule 的组合子节点规整为 builtin/expression-stmt + subId = CommonExpId::Ref（subNodes = [getter, setter?]）；组件不是语句、不注册 StmtRule，见 docs/grammar/ref.md）
│       ├── var.hpp           # 变量定义与初始化语句 let / const（header-only inline：initVarsStmt 装配两条语句规则 builtin/letStmt、builtin/constStmt（macro stmt 表示法）+ 关键字 let/const；三阶段回调——语义检查 / 当前控制流级词法作用域查重（无状态扫描父 block 先前兄弟）+ 模块根 scope（importState.rootScope）双向查重 / SyntaxConvert（→ $IR/var_def + 载荷 $IR/var_name / var_type / var_init）；初始化槽 = refExp / commonExp（ref.hpp）；VarKind / VarStmtInfo / varStmtInfo / varGroupExpression，见 docs/grammar/var.md）
│       ├── scope.hpp         # 编译期词法作用域（header-only inline：VarPlace / VarBinding / LexicalScope——帧（**控制流级块作用域栈**，内→外）→ closure 链（内→外，depth）→ builtin 导出变量 → 未定义；pushBlockScope/popBlockScope、needsClosure 判据；VarBinding 另存 semantic-token category/只读/defaultLibrary 旁路元数据；纯数据 + 纯函数、零 MLIR 依赖，见 docs/grammar/exp.md §9.8、docs/grammar/var.md §4、docs/compile.md §12）
│       ├── highlight_tokens.hpp # 语义高亮 token 模型（kind / modifier 位 / source span / collector / lexical scan / normalize，供 compiler 与 LSP 共用；见 docs/compile.md §12）
│       ├── highlight_tokens.cpp # 词法类别扫描与 token 排序/合并/去重实现
│       ├── control.hpp       # 条件控制语句 if / elif / else（header-only inline：三条 category 2 的 StmtRule（subBlock = commonBlock 自递归）+ makeCondExp（条件表达式 = commonExp 去掉 Range：`:` 归语句块）+ controlStmtInfo 结构提取 + $IR 形状访问器（irIfBranches / irIfCondOf / irIfBodyOf）+ irMakeIfFromGroup（分组 block → $IR/if，含「只能是分支语句、else 收尾」校验）+ initControlStmt 装配，见 docs/grammar/if.md）
│       ├── loop.hpp          # 循环 / 块区域控制语句 while / for / block / `~>` / break / continue（header-only inline：六条 StmtRule——whileStmt / forStmt / blockStmt 为 category 3 且 subBlock = commonBlock 自递归，labelStmt 为 category 3 + next/tailable = false，breakStmt / continueStmt 为 category 0；LoopKind / LoopStmtInfo / loopInfoOf / loopMakeNameNode·loopMakeExprNode·loopMakeBodyNode + $IR 形状访问器（irLoopKindOf / irLoopPartOf / irLoopCondOf / irLoopIterableOf / irLoopVarNameOf / irLoopLabelNameOf / irLoopBodyOf / irLoopNameOf）+ irMakeLoopFromGroup（分组 block → $IR/loop，把 [label?, loop] 展平）+ initLoopStmt 装配，见 docs/grammar/loop.md）
│       ├── def.hpp           # 函数定义语句 def（header-only inline：三条辅助结构 argItem（约束必写，值参数与类型特化参数共用）/ typeArgList / argList + 语句规则 builtin/defStmt（Keyword("def") + Identifier + typeArgList? + argList + "->" + condExp，subBlock = commonBlock 自递归 → 缩进体即函数体），属性 category 1 / head / next / tail / tailable 全 true → 每条 def 自成一组；DefItem / DefStmtInfo / defItemsOf / $IR/def 家族（def_name / def_spec / def_param / def_param_type / def_param_default / def_ret / def_body）+ irMakeDefFromGroup（分组 block 展平为 $IR/def）+ 三阶段回调（语义检查含名字唯一性、名字登记为 const、SyntaxConvert）+ initDefStmt 装配，见 docs/grammar/def.md）
│       ├── closure.hpp       # 闭包捕获分析（header-only inline：IrClosurePlan{captured, ownsClosure, slotOf, isCaptured} + irClosurePlanOf(函数体, 参数名, 外层名, bodyIsOuterScope)——按块作用域栈遍历 $IR，$IR/def 的体与参数默认值是嵌套函数边界、参数约束属外层；closure 槽号按声明出现顺序分配；bodyIsOuterScope 把模块作用域声明记为「更外层」（模块 closure 是链根，不重复捕获），见 docs/grammar/def.md §5/§9）
│       ├── return.hpp        # 返回语句 return（header-only inline：语句规则 builtin/returnStmt = Keyword("return") + (refExp | commonExp)(0,1)，category = 0（不参与分组）、无可选子块；ReturnStmtInfo / returnStmtInfo / $IR/return（0 或 1 个子节点，裸 return 不伪造空节点）+ 语义检查（祖先链必须含 builtin/defStmt）+ SyntaxConvert + initReturnStmt 装配，见 docs/grammar/return.md）
│       ├── enum.hpp          # enum 定义语句与 enum 专用 block（header-only inline：三条内置块/语句条目 enumBlock / enumItem / enumStmt = Keyword("enum") + Identifier() + 缩进子块 = enumBlock；enumBlock 只装配 enumItem、**不配置** expression 规则 → 块内非枚举项一律 block parse failed.；属性 {category=1, head, next, tail, tailable} → 每条 enum 自成一组；EnumStmtInfo / enumInfoOf / $IR/enum + enum_name + N × enum_item + irMakeEnumFromGroup + 语义检查（结构 / 枚举项唯一 / 名字唯一）+ VarRegister（const）+ SyntaxConvert + initEnumStmt 装配（返回 enumBlock 供注册进 ctx.blocks），见 docs/grammar/enum.md）
│       ├── interface.hpp     # interface 定义语句与 interface 专用 block（header-only inline：三条内置块/语句条目 interfaceBlock / iVar = (Keyword("let") | Keyword("const")) + Identifier() + Symbol(":") + commonExp / iFunc = Keyword("def") + Identifier() + argList + Symbol("->") + commonExp（参数表与 defStmt 共用 def.hpp 的 defArgItemNode / defListPayload / defMakeList，接口侧传 allowDefault = false；**无类型特化参数、参数不接受默认值、无尾逗号、无函数体**）/ interfaceStmt = Keyword("interface") + Identifier() + 缩进子块 = interfaceBlock；interfaceBlock 只装配 iVar / iFunc、**不配置** expression 规则 → 块内非成员一律 block parse failed.；属性 {category=1, head, next, tail, tailable} → 每条 interface 自成一组；InterfaceStmtInfo / InterfaceMember / interfaceInfoOf / interfaceMemberOf / $IR/interface + interface_name + N × interface_member（subId 0 = iVar / 1 = iFunc，iVar 载荷 = member_name + member_tag + member_type，iFunc 载荷 = member_name + $IR/def_param（subId 恒 1）+ member_ret）+ irMakeInterfaceFromGroup + 语义检查（结构 / 成员名唯一 / 名字唯一；参数默认值不在此检查 —— 文法层已拒绝）+ VarRegister（const）+ SyntaxConvert + initInterfaceStmt 装配（返回 interfaceBlock 供注册进 ctx.blocks），见 docs/grammar/interface.md）
│       ├── decorator.hpp     # 装饰器语句与 $IR/decorated（header-only inline，docs/grammar/decorator.md）：macro stmt decoratorStmt None Symbol("@") + commonExp，属性 {category=1, head, next, tail=false, tailable=false} → 与它装饰的定义（def / enum / interface）同属一个 category 1 分组、可叠加多层、且不允许作为分组末条；DecoratorStmtInfo / decoratorStmtInfo / irIsDecoratedNode / irIsDecoratorNode / irDecoratorsOf / irDecoratedDefinitionOf / irDecoratorExpressionOf / irMakeDecoratedFromGroup + 语义检查（结构）+ SyntaxConvert（$IR/decorator）
│       ├── mlir_gen.hpp      # 纯 $IR AST → MLIR 生成（header-only inline，MLIR C++ API：generateIR(mlir::MLIRContext&, const AST&, moduleName, emitDebugInfo, ambientVars) 返回 mlir::OwningOpRef<mlir::ModuleOp>；建编译期作用域表（ambientVars + 模块作用域预扫描 irBindModuleScope：$IR/import 绑定名与 $IR/var_def 变量名按源码顺序混合，见 docs/grammar/exp.md §9.8），**表驱动**——$IR 规则 → 生成回调表 irGenTable（RuleKey → IrGenHandler(IrGenState&, const AST&)）+ 通用分派 irDispatch，新增规则只需表加一行；$IR/func 的函数体两端生成**栈帧生命周期**（biu_frame_current + biu_frame_enter（容量 = BIU_FRAME_VAR_BASE + 表达式槽位峰值）+ biu_frame_leave）、$IR/exp 生成栈式求值序列（见 docs/grammar/exp.md §9）；$IR/module → builtin.module、$IR/func → func.func（BIU_FN 签名 (ptr,ptr,ptr)->ptr、sym_name = biu_module$init$/macro$ + **规范模块全名**（含 package 首段）逐段 mangle（段内字符全属 [A-Za-z0-9_$] 原样保留点号、否则整段 base64（b64$ 前缀、'+'→'_'、'/'→'$'））、body 含 3 个 !llvm.ptr 块参数 + 递归降级后的语句 + func.return %callee；共 52 项（$IR/func、$IR/import、$IR/import_pkg、$IR/import_seg、$IR/import_bind、$IR/var_def、$IR/var_name、$IR/var_type、$IR/var_init、$IR/assign、$IR/if + 三个载荷、$IR/loop + 五个载荷、$IR/break、$IR/continue、$IR/exp、$IR/pass、$IR/def + 七个载荷（def_name / def_spec / def_param / def_param_type / def_param_default / def_ret / def_body）、$IR/enum + 两个载荷（enum_name / enum_item）、$IR/interface + 六个载荷（interface_name / interface_member / interface_member_name / interface_member_tag / interface_member_type / interface_member_ret；方法参数复用 $IR/def_param）、三条 $IR/macro_* no-op、$IR/class + 三个载荷（class_name / class_spec / class_mixin））；**语句级控制流生成显式 CFG**（cf.br / cf.cond_br，含每函数独立的循环栈 IrLoopContext 用于 break / continue 的目标解析，函数收尾剪不可达块 + llvm.unreachable 兜底），$IR/import 生成 package 段 + 逐段 biu_import + biu_scope_define 并先写 llvm.func 外部声明；$IR/var_def 按承载 block 的 subId 二分：模块级（subId 0）→ biu_scope_var_def 写模块 closure（不占帧槽、init 返回后仍存活），嵌套 block → biu_var_def 写栈帧；**已由 CompileManager::compile 调用**（biuc_core PUBLIC 链接 libMLIR.so），见 docs/compile.md §3/§9 与 docs/grammar/import.md §5）
│       ├── mlir_util.hpp     # MLIR 生成共用辅助（header-only inline：IrGenState（生成目标 + 函数入口值 + 本帧 + 编译期作用域表 scope + frameVarBase）/ irMangleModuleName（符号名逐段 mangle）/ irStringPtr（module 级全局字符串常量）/ irEnsureDecl + irDeclareRuntimeFns（runtime C 函数声明，含 ops.h §7/§8、变量按位置直取原语与求值入口）/ irBytesLiteral / irCall / irAstChildren / irTokenText，见 docs/compile.md §1/§9）
│       ├── debug_metadata.hpp # 调试检查 metadata 收集（header-only：函数/作用域/帧槽位/debug 槽位 → 版本化 JSON，见 docs/compile.md §11.7）
│       ├── assign.hpp        # 赋值语句（header-only inline：initAssignStmt 装配语句规则 builtin/assignStmt（macro stmt 表示法 commonExp + Symbol("=") + commonExp）+ 语义检查 / SyntaxConvert（→ $IR/assign，两个表达式子节点直接挂载）；不设变量名注册、不新增关键字；AssignStmtInfo / assignStmtInfo / assignSeqOf，见 docs/grammar/assign.md）
│       ├── mlir_exp.hpp      # commonExp 求值 lowering（header-only inline：irExpPeak 峰值推导 + irLowerExp 栈式降级（中间结果 push 进本帧临时槽、消费后 pop）+ irExpTable（CommonExpId → handler，40 项，含 refExp 组件节点 Ref / Float 原子 / ListLiteral / DictLiteral / SetLiteral）+ irLowerExpStatement；irLowerExp 的 keepRef 模式（ref(...) 单参数形式的内层表达式）+ Var 读的默认解 ref（biu_ref_resolve）+ 赋值目标的分类与求值（irAssignClassify / irStripParens / irLowerAssignTarget）与 irAssignPeak + irResolveClosure（读路径与赋值写路径共用）；帧即求值栈，见 docs/grammar/exp.md §9、docs/grammar/ref.md §4 与 docs/runtime/layout.md §2.5）
│       ├── package.cpp       # module/package 解析实现（ModuleResolver，见 module.md §6）
│       ├── package.hpp       # module/package 系统 API（Prefix / Package / ModulePath / ModuleResolver）
│       ├── parser.hpp        # AST、BlockRule/StmtRule/Expression、节点组合子声明
│       ├── parser.cpp        # BlockRule::parse 与 Expression::parse 实现
│       ├── tokenizer.hpp     # LineStream / Tokenizer / TokenStream 全实现（头文件内联）
│       ├── block_category.hpp # commonBlock 的 block-category 转换（header-only inline：stmtAttrOf 按 RuleKey 查语句的分组属性 StmtAttr（category / head / next / tail / tailable，默认值与语义见 parser.hpp）；applyBlockCategory 把**连续同号分组语句**打包成子 block（合并优先、分组 block 以 subId = 分组编号标记→幂等、无分组时恒等、改写后 linkParentsRec 重链子树）；validateGroupBlock 校验组内 head / next / tail / tailable 约束；makeBlockCategoryCallback 供 compile.hpp 的 builtin/commonBlock 规则复用（同一个 RuleKey 只能有一条 TransformRule），见 docs/compile.md §5.3）
│       ├── transform.hpp     # transform 规则表类型（TransformStage / TransformRule / IR_RULE_SET / BUILTIN_RULE_SET，compile.hpp 与 macro.hpp 共用，见 docs/compile.md §5）
│       └── utils/
│           └── regexp.hpp    # PCRE2 薄封装（RegExp、regexp_match、runeCount）
├── grammar_test/             # 语句示例程序目录约定（每条新增语句 → 示例 + 对应测试，见 grammar_test/README.md）
│   ├── exp/                 # 表达式语句示例（package.yaml + 14 个 .biu：demo_int / demo_nested / demo_group / demo_compare / demo_var_member / demo_builtin_default / demo_stmts / demo_self / demo_func_type / demo_func_call / demo_type_spec / demo_is / demo_logic / demo_bigint，见 docs/grammar/exp.md §9）
│   ├── control/             # 控制流语句示例（package.yaml（control_demo）+ demo_if.biu（docs/grammar/if.md §7）
│   │                        #   + demo_while.biu / demo_block.biu（docs/grammar/loop.md §7）；后续 match 同目录）
│   └── import/              # import 语句示例（package.yaml + 9 个 .biu + libs/grammarlib/ + libs/other_lib/，见 docs/grammar/import.md §7）
├── tools/
│   ├── lldb/
│   │   ├── README.md        # LLDB 插件与 CodeLLDB 语言视图桥接说明（biu 命令、结构化 Python 服务、DAP /py 桥接；docs/debugging.md、docs/debugging-codelldb.md）
│   │   ├── biu_lldb.py      # LLDB Python 插件：biu frames / biu vars / biu print / biu members + 结构化调试服务与通用值树
│   │   └── biu_codelldb_ui.py    # 只读桥接：extension_message、服务适配与 stop 状态（不注册 biu ui，不包含 webview）
│   └── vscode/
│       ├── README.md        # VSCode 扩展安装/开发/命令/LSP 能力与限制/手工验证清单
│       ├── package.json     # Mobius 扩展清单（displayName/language/commands/设置/scripts）
│       ├── package-lock.json
│       ├── language-configuration.json
│       ├── syntaxes/mobius.tmLanguage.json
│       ├── resources/lldb/  # 构建生成：随包 LLDB 插件与只读桥接脚本（源 tools/lldb/，不提交）
│       ├── src/             # extension / client / commands / debugProvider / debugBuild / debugView / launchTemplates / build / vscode adapters + core 纯逻辑（launchTemplates / debugEntry / workspaceAvailability / launchJson）
│       ├── test/            # Node 测试（manifest、grammar、路径/可执行文件、LSP 生命周期、命令保存、CodeLLDB 配置、launch 模板/入口/JSONC、工作区检测、桥接注入、调试视图映射、调试输出）
│       ├── scripts/build.mjs
│       ├── tsconfig.json
│       ├── .gitignore
│       └── .vscodeignore
├── test/
│   ├── tokenizer_test.cpp       # 单元测试源（21 用例，oracle: docs/grammar/tokenizer.md）
│   ├── parser_test.cpp          # 单元测试源（parser 引擎 27 用例，oracle: docs/grammar/parser.md，自包含迷你文法）
│   ├── macro_test.cpp           # 单元测试源（宏文法与顶层装配集成 19 用例，oracle: docs/grammar/macro.md + parser.md；装配/解析辅助见 test/grammar_test_util.hpp）
│   ├── common_exp_test.cpp     # 单元测试源（commonExp 一般表达式文法 14 用例（CommonExp.* 组，自 macro_test.cpp 拆分），oracle: docs/grammar/exp.md）
│   ├── package_test.cpp         # 单元测试源（module/package 解析 21 用例，oracle: docs/module.md §2/§4/§5/§6）
│   ├── queue_test.cpp           # 单元测试源（无锁队列 7 用例，oracle: docs/runtime/gc.md §8，单线程契约）
│   ├── gc_test.cpp              # 单元测试源（三色标记-清扫 GC 10 用例，oracle: docs/runtime/gc.md §3/§3.4，含 tuple 槽位 biu_field 标记顺序回归）
│   ├── layout_test.cpp          # 单元测试源（布局层 6 用例，oracle: docs/runtime/layout.md：帧创建清零/链接复位/closure（父链）/var_desc/帧链 GC/module 宏）
│   ├── scope_test.cpp           # 单元测试源（编译期词法作用域 13 用例，oracle: docs/grammar/exp.md §9.8：帧优先/closure 链层次/builtin 兜底与下标/遮蔽/未定义/needsClosure/同层不重名/高亮绑定元数据）
│   ├── call_test.cpp            # 单元测试源（调用协议 26 用例，oracle: docs/runtime/call.md + docs/type_sys.md：填充/默认值/类型检查接线/类型特化拒绝/Self 约束解析（self / Self 上下文两槽）/GC 固定/帧链接）
│   ├── type_sys_test.cpp        # 单元测试源（类型系统 43 用例，oracle: docs/type_sys.md：布局常量/类型特化/占位符消去/vTable/类实例化/类型判定/参数约束惰性消解/运算符索引表/`Self` 解析/`__op_table` 校验/运算符重载分派 `biu_call_op`/ctx->builtins 为 NULL 保守降级）
│   ├── builtin_test.cpp         # 单元测试源（builtin 内置模块 9 用例，oracle: docs/builtin.md：两个标准入口符号链接 / init 构造 module 对象与全部 builtin 内容对象（含 GC 两周期存活）/ closure 20 变量（None…op）/ 元类型对象细节（含 Operator 枚举 22 符号表、含仅重载用的 Hash，与 builtin.Int 成员索引）/ 类型系统集成（init 自动填充 ctx->builtins 锚点）/ 宏入口无操作）
│   ├── int_test.cpp             # 单元测试源（builtin.Int 大整数（表示 / 构造 / 全部数值运算符 / 运算符函数描述名）26 用例，oracle: docs/runtime/bigint.md：class 形态 / $impl 载荷布局 / from_u64·from_i64 / 规范化 / 载荷校验 / biu_new 零值预填充 / 成员访问 / GC 存活）
│   ├── hash_map_test.cpp        # 单元测试源（保序 hash 表 27 用例，oracle: docs/runtime/hash_map.md：哈希分桶/扩容/顺序保持/链表重链接/删除/查找/遍历/固定键对象）
│   ├── compile_test.cpp         # 单元测试源（编译上下文 28 用例，含 `Compile.ExpressionStmtToIrExp`（expression-stmt → $IR/exp，仅语句层），oracle: docs/compile.md §2/§3/§4/§5/§6.4 与 docs/grammar/exp.md §9：规则集常量/公开名判定/五阶段/上下文装配/顶层解析/transform 表扩展与内置 macro 规则注册/管线分派（节点驱动三阶段 + SyntaxConvert 注册逆序整树后序递归、token 保留、按 rule 匹配才回调）/公开内容登记/semanticCheck 拆分（独立方法：parent 链、文件根 block 归属（祖父 rule 须为 builtin/moduleRoot，不再登记，无包名校验）、返回 import 列表机制）/编译器注释（parseCompilerComments(current, resolver)：返回 ModulePath 列表、ROOT/LIBS 头（ROOT 裸头=包根、LIBS 解析与静默跳过）、macro 指令解析与 reset、#! 忽略、多指令、普通 # 行结束段、无注释、非法名/关键字段合法/未知指令/多余内容抛「编译器注释格式错误」）/$IR 规则集转换端到端（macro block + macro stmt + pass → 根 $IR/module、两个 $IR/func（subId 0/1 = init/macro 入口）、init 入口仅剩 pass、macro 入口含按源码顺序的 $IR/macro_* 节点））
│   ├── format_test.cpp          # 单元测试源（原始 AST 注释保留与格式化器 16 用例，oracle: docs/formatting.md、docs/grammar/parser.md §3.3、docs/grammar/tokenizer.md §6）
│   ├── lsp_support_test.cpp     # 单元测试源（LSP 编译器错误解析/UTF-16 位置与 token span 映射 3 用例，oracle: docs/cli.md §9）
│   ├── lsp_server_test.cpp      # 单元测试源（biu ls 协议集成 12 用例：生命周期/退出码/能力/诊断/未保存依赖/格式化/URI 空格/full semantic tokens 与版本刷新/不支持 range·delta）
│   ├── semantic_highlight_test.cpp # 单元测试源（compiler 高亮 token 7 用例：词法类别与 Unicode 长度/变量参数函数/类型成员 import/builtin 类别/调用上下文 method·property/CompileManager opt-in）
│   ├── cli_test.cpp             # 单元测试源（CLI 接口 54 用例，oracle: docs/cli.md：pkg init 任意名创建 package.yaml/已存在不覆盖/缺 name/run 文件与目录入口/argparse -- + remaining 参数捕获/--help/--check 透传/argv[0] 形状/临时目录不落 .biu_cache/编译与运行期错误/build 启动 main(argc,argv) 与带参运行/fmt（单文件/目录递归、隐藏目录与 .biu_cache 跳过、--check/--stdout、模式互斥、部分失败继续、权限/原子写）/build 文件与目录 module 可执行产物与运行/package 目录默认命名（package 名与目录名不同、非法/缺失 package 名、缺实现）/包内构建（package.yaml + foo.biu，.biu_cache 生成）/非法入口名/入口缺失与缺实现/-o 精确输出/解析错误/macro-import（#biu:macro）构建成功与注释格式错误与可解析/macro-import 成环 rc 1/import 依赖链接运行/未捕获异常退出码/输出路径非法/--lib 延期/缺子命令/未知子命令）
│   ├── jit_run_test.cpp        # 单元测试源（生产 JIT 运行后端 8 用例，oracle: docs/compile.md §7.2、docs/cli.md §8：单 module/用户 import/多层 import/import init 执行/builtin import/运行期错误/缺失 module 符号/重复 import 的 moduleCache 复用）
│   ├── startup_test.cpp         # 单元测试源（运行期启动参数 API 2 用例，oracle: docs/runtime/runtime.md、docs/runtime/call.md：参数精确进入 runtime_ctx、旧 API 空参数）
│   ├── debug_inspection_test.cpp # 单元测试源（运行期调试检查 ABI 9 用例，oracle: docs/runtime/debug.md：当前上下文/帧栈/closure、module closure 实时解析、预分配模块 closure、实例成员读取/成员值指针、通用值树（容器/字符串/迭代器/函数/closure/class/type_spec/泛型显示）/var_desc 格式化与 GC 无分配）
│   ├── compile_manager_test.cpp # 单元测试源（CompileManager 19 用例，oracle: docs/compile.md §6/§8：emit 成功/缓存命中/解析错误传播/缺源文件/link 校验（未编译/clean 后）/环检测 a↔b/自 macro-import/目标编译失败传播/macro-import 可解析与不可解析跳过/ROOT 头端到端（#biu:macro ROOT.b）/emit 拆分（返回可等待对象，错误在 .wait() 抛出）/可达 module 快照依赖优先与去重/高亮 token 默认关闭与 opt-in）
│   ├── module_cache_test.cpp    # 单元测试源（模块实例缓存 13 用例，oracle: docs/runtime/call.md §3.1：分层寻径 put/get/同名重 put 更新/容器与未命中/降级/GC 根表 pin 保活/pin 纪律）
│   ├── string_test.cpp          # 单元测试源（builtin.Str：UTF-8 / 方法 / Add/Compare/Hash / 迭代器 / 错误 / GC，9 用例）
│   ├── float_test.cpp           # 单元测试源（builtin.Float：class / 算术 / Compare / 双向 Convert / 错误 / GC，8 用例）
│   ├── list_test.cpp            # 单元测试源（builtin.List：泛型 / 存储 / 方法 / 容量 / Index ref / 迭代器 / find / 错误 / GC / Elem 默认，13 用例）
│   ├── ops_test.cpp             # 单元测试源（runtime 通用操作 38 用例，oracle: src/biu_rt/ops.h 头注释 + docs/type_sys.md §5.2.1/§5.2.2/§5.3/§9/§16.1 + docs/runtime/call.md §3.1：get/get_fast/set/set_fast/import（含根 builtin canonical 锚点/缓存索引/错误路径）/hash map 不开放/type_spec 目标两条读路径/class `__op_table` 核心槽/**比较协议求值 `biu_compare`**（六符真值表 / 分派形态 / 反射 / op 与操作数校验 / 非 Int 结果 / 无实现 / builtin 未注册 / error 清零点与 GC 存活）/**§7 scope 定义与字符串字面量**（`biu_bytes_new` 内容复制与入参校验、`biu_scope_define` 追加/const tag/重复定义拒绝/非法入参/读归一化/写拒绝 const/GC 存活、`biu_scope_reserve` 预分配/扩容保留/容量足够 no-op/优先填空槽/空槽读取报错/GC 存活））
│   ├── import_test.cpp          # 单元测试源（import 语句 36 用例，oracle: docs/grammar/import.md + grammar_test/import/ 示例：解析四形式/多变量/多段名/解析负例/语义正例（builtin 特例·ROOT·LIBS·publics）/语义负例（裸头·模块不存在·缺 resolver·变量不存在·非公开名·名字冲突）/transform（$IR/import 结构 + $IR/pass）/MLIR 结构（biu_import·biu_get·biu_scope_define·biu_bytes_new 计数 + verify()）/CompileManager 全流程/MLIR ExecutionEngine JIT 真实执行，并对 builtin import 绑定断言 fixture.builtinMod）
│   ├── mlir_smoke_test.cpp      # 独立 MLIR 冒烟测试（非 Catch2，单独注册 ctest；mlirContextCreate/Destroy，oracle: docs/compile.md §1/§9）
│   ├── exp_lowering_test.cpp    # 单元测试源（commonExp 求值 lowering 42 用例 + `[DebugInfo]` 6 用例，oracle: docs/grammar/exp.md §9 + docs/runtime/layout.md §2.5 + grammar_test/exp/ 示例：帧原语（current/enter/leave 帧链与嵌套、非法入参）、求值栈（push/read/pop、越界、GC×2 存活与弹出后回收）、运算符符号按枚举位置直取（23 个位置逐一对照短名、越界 / builtin 未注册置错）、求值支撑原语（tuple new/set/越界、Self 占位符、无实现函数描述对象、`biu_invoke` 两条分派分支、Bool 真值表与严格真值化、`and`/`or` 短路（CFG 形状 + 右操作数不执行的 JIT 行为）、`biu_int_from_decimal`（零 / 单 limb / 2^64 / 30 位 / 非法入参））、MLIR 结构（模块 init `biu_scope_reserve` 预分配槽位数与调用顺序、宏入口不生成、帧容量 = VAR_BASE + 槽位峰值、push/read/pop 槽位序列、运算符位置常量与「无运算符名字符串」、biu_compare vs biu_call_op_at、多语句复用槽位、verify()）、编译期错误（2 个留空节点 + 多下标 / 具名类型实参）、大整数字面量（i64 快路径 vs 十进制慢路径）、JIT 真实执行（字面量 / Var+Member / mock `__op_table[Add]` / `cap(...)` 捕获夹验证 Self、FuncType、class 实例化、调用、泛型特化、`is`、短路、大整数 limbs）、**循环 / 块区域降级**（`[ExpLowering][loop]`：CFG 形状 / 不可达块剪除 / 示例 `control/demo_while` `demo_block` / while 计数 / break / continue / 命名 break 跨两层 / `~> L block:` / for 走 mock 迭代器 / 迭代变量作用域与模块 closure 隔离 / 非 Bool 条件与非迭代对象的运行期错误）、**调试信息**（`[DebugInfo]`：位置补齐后 `$IR` 树无 `{0,0}`、逐指令 `FileLineColLoc` 行列值、函数 `FusedLoc + DISubprogramAttr`（两入口、line ≥ 1）、MLIR 文本的 `loc(...)` / `llvm.di_*`、`translateModuleToLLVMIR` 后 LLVM IR 的真实行号 `!DILocation`、开关关闭后全为 `UnknownLoc`））
│   ├── mlir_gen_test.cpp        # 独立 $IR→MLIR 生成测试（非 Catch2，单独注册 ctest；MLIR C++ API：手构 $IR/module AST → generateIR → 断言 builtin.module / 2 个 func.func / sym_name / function_type / 3 个块参数 + func.return / $IR/import 与 $IR/pass 的调用计数与全局常量数 / verify() 与错误路径，oracle: docs/compile.md §3/§9、docs/grammar/import.md §5）
│   ├── lldb_plugin_test.py      # LLDB Python 插件集成测试（独立 ctest lldb_plugin_test，驱动 lldb-20 验证 biu frames/vars/print/members、结构化 Python 服务、通用值树与错误路径；需要 Python3 + LLDB）
│   ├── vscode_debug_ui_test.py  # Mobius VSCode 调试桥接纯 Python 测试（独立 ctest vscode_debug_ui_test；假 debugger runtime，不依赖 LLDB/CodeLLDB）
│   └── catch2_u8string_maker.hpp  # Catch2 StringMaker 特化：std::u8string / char8_t 字面量打印（header-only）
│                                # 另有 temp_dir_util.hpp（并行安全的临时目录命名：<前缀>-<pid>-<序号>）——ctest 并行=
│                                # 每个用例独立进程，进程内计数器会撞名，故夹具统一经 biuc::uniqueTempDir 取名
│                                # （以上五十个 C++ 源文件统一编译为 build/unit_test，共 988 用例；mlir_smoke_test.cpp 与 mlir_gen_test.cpp 独立注册，test/lldb_plugin_test.py 与 test/vscode_debug_ui_test.py 由独立 ctest 驱动，ctest 合计 992 用例）
└── build/                    # Debug+Ninja 构建产物（biu 二进制、config.h、CTest 日志）
```

---

## 4. 整体架构与数据流

编译前端管线（当前全部为"源码 → 数据结构"的解析阶段）：

```
.biu 源文件
   │  LineStream（逐行读取，转为 u8string）
   ▼
Tokenizer   —— 缩进感知词法分析
   │          生成 token：EndOfFile / Indent / Dedent / EOL / Symbol / Word / Str / Int
   │          处理注释（#…）、REPL 模式、缩进单位推断、错误格式 file:row:col
   ▼
TokenStream —— token 缓冲与分类
   │          缓存 + 任意位置重置（回溯）；Word 子类型判定：
   │          subtype 0 = Identifier，subtype 1 = Keyword（std::set 词表）
   ▼
Parser 规则 —— 组合子语法框架
   │          BlockRule（语句块，缩进多层/单行）
   │          StmtRule（单条语句：规则键 + 根节点 + 可选子块）
   │          Expression（按优先级表 opTable 的表达式解析）
   │          节点组合子：TokenNode / SeqNode / SelectNode / RepeatNode
   ▼
AST（RuleKey = {模块名, 规则名} + subId + 位置 + 子节点，debug() 树状打印）
```

核心设计思想：

- **规则键寻址**：每个 AST 节点携带 `RuleKey{module, rule}` 与 `subId`，语法结构由"规则 + 序号"标识，为后续语义处理保留扩展点。
- **回溯式解析**：`TokenStream` 记录当前位置（`getPos()`/`reset()`），所有组合子失败时复位 token 流，天然支持选择与尝试。
- **`std::any` 分派**：语法规则以 `std::any` 保存任意组合子节点，`parseNode()` 按 `typeid` 分派到对应解析函数，组合子可任意嵌套。
- **块规则逆序尝试**：`BlockRule::parse` 按 `subRules` 逆序遍历，即**后注册的语句规则优先匹配**（可覆盖先注册的同形规则）。

---

## 5. 核心模块详解

### 5.1 `src/biuc/utils/regexp.hpp` — PCRE2 封装

- `RegExp`：RAII 包装 `pcre2_code`（`pcre2_compile` 编译，支持拷贝/移动语义），编译失败抛出 `std::invalid_argument`。
- `regexp_match(value, result, regexp)`：在 `u8string_view` 前缀上执行匹配，返回所有捕获组的 `{起始, 结束}` 字节区间。
- `runeCount(str)`：粗略的"字符计数"——统计非 UTF-8 连续字节（`0x80` 高位）之外的单字节数量。**注意：这是字节级近似**，对多字节 UTF-8 字符只按首字节判定，不是真正的码点计数。

### 5.2 `src/biuc/constants.cpp` — token 正则常量

| 常量 | 模式含义 |
|---|---|
| `EmptyLineRE` | 空行 `^\s*$` |
| `IndentRE` | 行首空白 `^(\s*)` |
| `CommentRE` | 注释 `^#.*$`（`#` 到行尾） |
| `StrRE` | 字符串字面量：单引号/双引号，支持 `\\`、`\xHH`、`\uHHHH`、`\UHHHHHHHH` 等转义 |
| `SymbolRE` | 运算符与标点：`->`、`<` `<=`、`>` `>=`、`==` `!=`、`()[]{} ,.+-*/%~&|^:@=` 等 |
| `WordRE` | ⚠️ 定义保留但已不参与规则表（Word 现由 `IdentifierRE` 匹配）；原语义：`_?` 开头的标识符/数字（含浮点、科学计数法、`_` 数字分隔符），带负向前瞻 |
| `ConstantDecIntRE` | 十进制整数字面量（含 `_` 分隔符） |
| `IdentifierRE` | 标识符：`_*\p{L}[\p{L}\d_]*`（Unicode 字母开头；规则表中 Word token 的匹配规则，亦用于子类型 0 判定） |

### 5.3 `src/biuc/tokenizer.hpp` — 词法分析

- **`LineStream`**：对 `std::istream` 的逐行读取包装，转成 `u8string`，暴露 `getline`/`bad`。
- **`Tokenizer`**：
  - 内部规则表按序匹配 `Str → Symbol → IdentifierRE → ConstantDecIntRE`；数字形态（`123`、`1_000`）直接命中 `ConstantDecIntRE` 产出 `Int`。
  - **缩进处理**：自动识别首个非空行的空白为缩进单位 `blankUnit`（按 rune 计数，语言特性）；`blankLen - 1 == indent` 时产出 `Indent`，`blankLen == indent` 时同级继续解析，`blankLen < indent` 时产出 `Dedent`（用 `dedentCached` 缓存连续回退），`blankLen > indent + 1` 的多级跳变报 "more than one indent in once."；缩进非单位整数倍时报 "wrong indent."。
  - **行结构**：每行首个 token 前产出 `Indent`（或在缩进减少时产出 `Dedent`），行尾由 `EOL` 标记；文件结束产出 `EndOfFile`。
  - **REPL 模式**：空行触发 `replEOF`，并自动补发 `Dedent`/`EndOfFile`。
  - 错误统一格式 `filename:row:col: reason`（`error()` 构造 `std::runtime_error`）。
- **`TokenStream`**：在 `Tokenizer` 之上提供
  - 全量缓存 + `reset(pos)` 任意回溯（Parser 回溯的基础）；
  - **子类型系统**：`addSubTypes(fn)` 注册 Word 判定谓词；`initStandardTokenStream` 注册两个子类型——`IdentifierTokenId = 0`（`IdentifierRE` 全匹配）、`KeywordTokenId = 1`（关键词词表成员）；Word token 若不匹配任何子类型则抛 "illegal token."（防御性路径：Word 由 `IdentifierRE` 产出，子类型 0 恒可命中，实际不可达）。
  - `debug()`：`<类型,子类型@行:列> \`数据\`` 格式。

### 5.4 `src/biuc/parser.hpp` + `parser.cpp` — 语法框架

解析框架（AST、节点组合子、`StmtRule` / `BlockRule` / `Expression`）的完整说明见 [parser.md](grammar/parser.md)。要点：

- **节点组合子**（`parseNode` 按 `std::any` 的 `typeid` 分派，全部失败复位 token 流）：`TokenNode`（精确 token）、`SeqNode`（序列）、`SelectNode`（选择）、`RepeatNode`（min/max 循环）、`Expression::Ptr`（嵌入表达式规则）。
- **`StmtRule`**：语句规则 = 规则键 + 根节点（组合子树）+ 可选子块；有子块要求 `:` + `EOL` 后递归解析。
- **`BlockRule`**：语法块 = 由**指定的 `StmtRule` 集合**组成；多行/单行两种形态，子规则逆序匹配（后注册者优先，设计决策）。
- **`Expression`**：可定义的表达式规则（优先级表 `opTable` + 词表 `wordMap`/`wordTypes`，Pratt 风格折叠；单遍匹配、无回退，设计决策）；`wordMap` 键 = `{token 类型, 子类型, 词形}`（`wordKey`，空词形通配、给出词形则精确匹配且精确优先）——关键字共用同一 subtype，关键字原子（如 `Self`）只能按词形登记。
- **设计原则**：同一文件可配置多条 `Expression` 规则（各自独立词表 / 优先级，语句按需引用）；不同场景可用不同的 `BlockRule`（主要限制允许的 stmt 规则）。

### 5.5 `src/biuc/macro.hpp` — 内置宏文法

宏表达式（`MacroExpId` 枚举）与运算符优先级表：

| 优先级 | 形式 | 语义 |
|---|---|---|
| 0 | 原子：`identifier` / `"str"` / `123` | Identifier / Str / Int 字面量 |
| 0 | `( <exp> )` | 子表达式 SubExp（VarLike） |
| 1 | `<exp>(<str>?)` | Def：带可选字符串参数（PostUnary） |
| 1 | `<exp>(<int>, (<int> \| "inf"))` | Repeat：重复 min..max 次，max 可为 `inf`（PostUnary） |
| 1 | `<exp>.<name>` | Member：成员访问（PostUnary） |
| 2 | `<exp> + <exp>` | Seq：序列连接（Binary） |
| 3 | `<exp> \| <exp>` | Select：选择分支（Binary） |

宏语句规则（注册进通用语句块 `commonBlock`；除 macro_exp 外均为 stmt 规则）：

- `macro block <name>` —— 声明一个命名的 block 规则（名称标识符）；
- `macro block <qualifiedName> + <qualifiedName>` —— 向指定 block 规则增加一条已声明的 stmt 规则（继承/扩展，限定名可含 `.`）；
- `macro stmt <name> <None|qualified_name> <macro_exp>` —— 声明一个命名的 stmt 规则（无 `:`、无子块，如 `demo.biu` 中 `macro stmt dbgStmt None Keyword("debugger")`）。

三条 macro 语句规则各注册一条 `TransformRule`（`initMacrosStmt`）：语义检查回调校验文件根 block 归属；**SyntaxConvert 回调已挂载**——把语句转换为对应 `$IR/macro_*` 节点（rule 改为 `{IR_RULE_SET, 同名}`、保留原 token 树），按源码顺序插入 moduleRoot 子1（macro 入口 block），并返回空数组（init 阶段无操作；`$IR/macro_*` 运行期注册语义属 AST→MLIR 降级后续轮次，见 [compile.md](compile.md) §3/§5）。

宏引入（macro-import）不再是一条语句，改为文件开头**编译器注释** `#biu:macro <qualified_name>`（[compile.md](compile.md) §6.4）：注释段 = 文件开头「空行 / `#!` 行 / `#biu:` 行」（空行与 `#!` 行为兼容内容、忽略；其它 `#` 注释行 / 普通代码行结束段）；`qualified_name` 为有效模块名（每段全段 `IdentifierRE`——关键字不构成限制；**可带 `ROOT`/`LIBS` 头**：首段 `ROOT` → `Prefix::ROOT`（裸 `ROOT` = 当前 package 根 module）、首段 `LIBS` → `Prefix::LIBS`，否则 `UNKNOWN`，见 [module.md](module.md) §1/§5），格式错误抛「编译器注释格式错误」（rc 1）、解析失败静默跳过（rc 0）；解析由 `CompileContext::parseCompilerComments(current, resolver)` 完成（就地解析各指令模块名，返回**目标 ModulePath 列表**）并**将 tokenizer 重置到文件开始**。依赖编译流程已实现（`compile` 协程在注释解析后、parse 前将所有目标全部 `emit` → `co_await` 挂起等待完成 → 依次执行各目标 module 的 macro 入口，环检测 / 错误传播见 [compile.md](compile.md) §6.2/§6.4）；**宏规则注入未实现**（当前为无操作 stub）。

完整文法见 [macro.md](grammar/macro.md)；解析机制基于 §5.4 所述的语法框架（见 [parser.md](grammar/parser.md)）。

一般表达式文法 `commonExp`（`src/biuc/exp.hpp`）属另一条表达式规则（非宏文法，`expression-stmt` 语句引用）：compile.hpp 构造上下文时经 `initCommonExp` 装配——14 层运算符优先级表（层 0 SubExp/FuncType、层 1 Member/FuncCall/Index/TypeSpec、层 2 Neg/LogicNot/BitNot、层 3–11 与层 13 二元、层 12 await）+ Var/Int/Float/Str 操作数原子与关键字原子 `Self`（表示「当前类型」；方法体内按函数对象 Self 上下文解析，无上下文位置保留无名 `TypeVar`）及 `self`（读取当前函数对象接收者槽）+ `not`/`is`/`and`/`xor`/`or`/`await` 六个词形运算符保留关键字；`builtin.Operator` 枚举（23 个可重载运算符名，末尾 `Hash` / `Convert` 仅重载用、无语法形式、不入优先级表）与比较协议 Compare（重载返回 builtin.Int 的符号，统一实现六比较符）规格见 [exp.md](grammar/exp.md)；**运算符重载的 runtime 分派链路已实现**（`biu_call_op`，见 [type_sys.md](type_sys.md) §5.2.2），求值语义其余部分留空（`__op_table` 生成 / await 异步协议 / builtin.Int·Str·Range 定义，见 [roadmap.md](roadmap.md)）。

### 5.6 `src/biuc/main.cpp` — CLI 入口（程序 `biu`）

`main.cpp` 仅保留薄入口：`int main(int argc, char *argv[]) { return biuc::cli::run(argc, argv); }`。CLI 完整实现见 [cli.md](cli.md)（`src/biuc/cli.hpp` / `cli.cpp`，argparse 解析）：子命令 `pkg init <name>`（创建 `package.yaml`，名字原样写入；非法名由消费层 resolve 期拒绝）与 `build <module> [-o <file>] [-g|--debug-info]`（按 CompileManager 流程：`resolveBuildEntry` + `resolveEntryModulePath` 解析入口（包路径 + ModulePath）→ 当前目录 `.biu_cache` → `ModuleResolver` → `CompileManager::clean`/`emit`/`link`；`emit` 内协程 `compile` 完成词法 + 语法解析 + 语义检查（semanticCheck，返回 import 目标列表，由 import 规则登记）+ 完整 transform + MLIR 生成；`link` 收集依赖、生成原生对象与启动 `main`、用 `cc` 链接 `libbiu_rt.so` 并输出可执行文件，默认输出名按入口取 stem / package 目录 package 名 / 其他目录目录名，见 [compile.md](compile.md) §7/§8）；`fmt <path> [--check] [--stdout]` 格式化单文件/目录 `.biu`（见 [formatting.md](formatting.md)）；`run <module> [-- <other-args>]` 复用 build 入口解析并即时 JIT 执行（运行期 argv 为 `[module 原文, -- 后参数]`）；build 产物的原生 `main` 也把 OS `argc/argv` 写入运行期上下文（见 [cli.md](cli.md) §3/§8、[compile.md](compile.md) §7）；`ls` 启动 stdio LSP，提供 full text sync、诊断、格式化、未保存文档覆盖与 full semantic tokens（见 [cli.md](cli.md) §9、[compile.md](compile.md) §8/§12）。`demo.biu` 保留为示例源码（`test/macro_test.cpp` 内嵌同文本作宏文法测试基准）：

`demo.biu` 内容：

```
macro block demo
macro stmt dbgStmt None Keyword("debugger")
```

### 5.7 `src/biuc/package.hpp` + `package.cpp` — module/package 解析

module/package 系统的完整定义与解析语义见 [module.md](module.md)（§1 名定义、§2 module 实现、§3 package、§4 package.yaml、§5 解析语义、§6 API）。要点：

- **`Package`**：package 根目录 + `package.yaml` 的 `name`；规范 module 名 = `name + "." + parts.join(".")`。
- **`ModulePath`**：解析结果 = 所属 package + module 名各段（**不含** package 名段；空 = 包根 module）+ 实现形态——`sourceFile`（实际实现文件 `*.biu`；包根可选 `<package name>.biu`，包根/目录无实现时为 `nullopt`）与 `isDir`（是否目录形态 module）。
- **`ModuleResolver::resolveModule(current, prefix, query)`** 三分支：
  - `ROOT`：相对当前 package 根；空 parts = 包根 module（需 `package.yaml`）；否则形态判定；
  - `LIBS`：parts[0] 为 package 名，在依赖库根**直接子目录**中按 yaml `name` 索引（与目录名无关），余段形态判定，余段空 = 包根；
  - `UNKNOWN`：普通 module 名引用，ROOT 优先 → LIBS 兜底 → 全部失败 `nullopt`（空 parts → `nullopt`）。
- module 形态判定（file-wins 严格级联）：自前缀逐级检查——`<base>/p1/.../pi.biu` 为文件则 module 为文件形态（`isDir=false`，`sourceFile` = 该文件，且**文件 module 无子 module**，更长路径 → 失败）；否则 `<base>/p1/.../pi` 为目录则继续；全路径均为目录 → 目录形态（`isDir=true`，`sourceFile` = 目录内同名 biu，无则 `nullopt`）。**同名文件/目录并存时仅文件格式合法**，目录格式子树整体不可解析（严格）。
- 段校验：仅 `IdentifierRE` 全匹配——**无关键字列表**（关键字不构成限制，`macro`/`pass`/`import` 与普通标识符同样可作为包名 / 模块名段；tokenizer 侧关键字词表保留不动，module.md §1/§6）。
- `package.yaml` 为标准 YAML，由 **libyaml-cpp** 解析：仅读取 `name` 字段（其余忽略）；文件缺失 / YAML 错误 / `name` 非标量或空 → 不可索引；`name` 须为合法 identifier。

### 5.8 `src/biu_rt/` — 语言运行时（含 GC 组件）

运行时动态库 `biu_rt`（产物 `libbiu_rt.so`）为编译后的 `.biu` 程序提供运行时支持的载体，完整定义见 [runtime.md](runtime/runtime.md)；**GC 组件**（对象底层结构、三色标记算法、pin/unpin 协议、mm 封装与无锁队列）详见 [gc.md](runtime/gc.md)。要点：

- **纯 C 实现**：运行时以 C 编写（`-std=gnu17`，`runtime.h` 的 `asm` 导出符号标签为 GNU 扩展），导出 **C ABI**（无 C++ 名称修饰），便于与编译产物 / 外部工具链直接链接。
- **GC 组件已实现**（`src/biu_rt/gc/`）：基于 mimalloc 的六类 GC 对象（native / bytes / tuple / ref / object / iface）创建与标记-清扫回收、三色标记（双缓冲周期计数器 `currentWhite`）、pin/unpin 构造协议（新对象首周期灰队列保护 + 显式 unpin）、mm 分配封装（used 记账 + 钩子触发收集）、无锁 Michael–Scott 队列（16 字节 CAS）；终结器采用新三参 `BIU_FN`，GC 以 `(context, obj, emptyTuple)` 调用（ctx 为 `GCCollect` 传入的 `context` 透传；args 为非 NULL 空元组）。
- **布局层已实现**（`src/biu_rt/layout.h` / `layout.c`）：虚拟栈帧 / closure 对象 / var_desc 对象的布局约定——帧为固定大小 `biu_tuple`，`value[0..2]` 为 next 帧链 / closure / args 临时槽（常量 `BIU_FRAME_NEXT` / `BIU_FRAME_CLOSURE` / `BIU_FRAME_ARGS` / `BIU_FRAME_VAR_BASE`），`value[3]` 起为变量存储；提供 `biu_frame_create` / `biu_frame_link` / `biu_frame_unlink` / `biu_closure_create` / `biu_var_create`；函数对象 body[] 槽位布局约定（见 [layout.md](runtime/layout.md) §5.1；函数描述对象 / 参数描述对象已迁入类型系统，见 [type_sys.md](type_sys.md) §2 / §4）；module 对象布局与编译入口宏约定（`BIU_MODULE_*`，定义于 `layout.h`，见 [layout.md](runtime/layout.md) §6）。
- **调用协议已实现**（`src/biu_rt/call.h` / `call.c`）：新三参 `BIU_FN(runtime_ctx*, biu_ptr, biu_ptr)` 标准函数接口（同时为 finalizer 类型）、`struct runtime_ctx`（state / callerFrame / **builtins**（biu_ptr = builtin module 对象）/ error；编译器上下文不存于 runtime_ctx——宏入口经 `args` 的 `biu_native` 传入，见 [layout.md](runtime/layout.md) §6.2）、`biu_call` 辅助函数（位置/命名参数填充、默认值工厂、类型检查经 `biu_obj_is_type` 按类型系统规则执行、args 自装配开始经帧 `value[2]` 挂载、全程可达）；**步骤 2 按 extendType 分派**：`BIU_FUNC_EXTEND_TYPE`（spec_desc 非空 → 报错「泛型函数描述对象未特化」）/ **`BIU_TYPE_SPEC_EXTEND_TYPE`（类型特化的函数描述对象已支持**——经 `biu_resolve_param_constraint_envs` 按函数自身 / 外层类特化环境惰性消解参数约束）/ 其余 → 「callee 不是标准函数对象」（协议详见 [call.md](runtime/call.md)；函数对象布局见 [layout.md](runtime/layout.md) §5.1，函数描述对象 / 参数描述对象见 [type_sys.md](type_sys.md) §2 / §4）。
- **类型系统已实现**（`src/biu_rt/type_sys.h` / `type_sys.c`）：类型对象布局常量（函数描述对象 / 参数描述对象 / class / type_spec / type_var / enum / symbol / interface / type_exp 的槽位与 **8 个互异 extendType**）、`biu_type_is_type(ctx, ..)` / `biu_obj_is_type(ctx, ..)`（自 call.h 迁入并带 ctx，判定规则见 [type_sys.md](type_sys.md) §16.1；NULL = builtin.None 严格、无约束用 Any）、`biu_type_spec`（类型特化，分层）、`biu_fill_type_var`（占位符消去）、`biu_resolve_param_constraint_envs`（两层环境参数约束惰性消解，含 `Self` 解析；旧单环境 `biu_resolve_param_constraint` / `biu_resolve_param_constraint_self` 保留）、`biu_new`（类实例化：基类预填充 + `__init__` 调用）、`biu_vtable_create`（类型替代 vTable 生成）、**运算符重载数据模型与分派**（`biu_op_index_table`：可重载运算符 → 连续索引 0..16（含 `Hash` / `Convert`），六个比较符号无槽位 → `-1`；class `__op_table`（`body[6]`，17 槽）+ `op_impl_list` 三元组 `(左操作数类型, 右操作数类型, 实现函数对象)`；校验入口 `biu_op_table_check` 与访问器 `biu_op_impl_list`；**分派与求值 `biu_call_op`**：左表优先 → `op_impl_list` 逆序匹配（承载侧约束须为 `Self`）→ 无匹配则反射右表 → 以类方法调用执行实现（Self 上下文 = 承载实现的类本身、不改写 self / Self 上下文槽；操作数作位置实参——二元 2、一元 1），见 [type_sys.md](type_sys.md) §5.2.1 / §5.2.2；`Convert` 由 `biu_call_convert` 按目标类型精确分派（§5.2.3）；`__op_table` 的生成由代码生成阶段经 `biu_op_impl_add` 完成（`@op(Operator.<名>)` 声明，[class.md](grammar/class.md) §6.3）、`Compare` 结果 → 六比较符推导依赖 `builtin.Int` 的原生 `Compare` 实现（已由 builtin init 装配，见 [runtime/bigint.md](runtime/bigint.md) §2.1））、**不带名字的 `type_var` = 当前类型 `Self`**（`biu_is_self_type` / `biu_self_type_of`，在 `biu_fill_type_var` / `biu_fill_member_index` / `biu_call` 装配路径解析，见 [type_sys.md](type_sys.md) §8.1 / §8.2）；builtin 锚点经 `ctx->builtins`（biu_ptr = builtin module 对象，**init 入口填充**；NULL = 未注册 → 类型检查保守降级；按名解析见 [builtin.md](builtin.md) §4；种类识别经 extendType 分派，不依赖注册表；规格详见 [type_sys.md](type_sys.md)）。
- **builtin 内置模块已实现**（`src/biu_rt/builtin.c`）：builtin 是 mobius 语言的内置模块（所有其他模块都会引入；实际实现是 runtime 的一部分，非 `.biu` 源码编译）；提供两个标准模块入口——init 入口 `biu_module$init$builtin`（构造 module 对象：`body[0]` = 「builtin」名称 bytes、**全部 builtin 内容对象**（Any / Class / Func / TypeSpec / TypeVar / Enum / Symbol / Interface / TypeExp / Module 元类型实体 + Bool/Operator 枚举 + False/True 符号 + `builtin.Int` / `builtin.Str` / `builtin.Float` / `builtin.List` / `builtin.Dict` / `builtin.Set` class（Bool 的 False/True 同时为 closure 变量；Operator 的 23 个成员符号（含仅重载用的 `Hash` / `Convert`）仅存于枚举符号表、不进 closure），None 为 C NULL，见 [builtin.md](builtin.md) §3）、`body[1]` = closure 变量环境（**27 个 var_desc 模块变量**，None…Set，按 [builtin.md](builtin.md) §3 变量表）、`type` = **builtin.Module**）与宏入口 `biu_module$macro$builtin`（无操作，builtin 由 runtime 实现、无编译期宏机制需要）；init 入口同时填充 `ctx->builtins` = module 对象（锚点默认 NULL；根 builtin import 复用该 canonical 锚点，不创建/重新初始化第二个 builtin，见 [builtin.md](builtin.md) §4/§5.1）；一般对象布局（`biu_object`：`type` 指向具体类型、`extendType == 0`、`body` 按顺序存储成员）与 builtin 中的对象细节见 [builtin.md](builtin.md)，入口标准见 [layout.md](runtime/layout.md) §6.2/§6.3。
- **大整数组件已实现（表示 + 构造 + 全部数值运算符）**（`src/biu_rt/bigint.h` / `bigint.c`，规格见 [bigint.md](runtime/bigint.md)）：`builtin.Int` 是普通 class（唯一成员 `$impl`），`$impl` 为 `biu_bytes`，载荷 = `int32_t size`（带符号 limb 数，同 `mpz_t._mp_size`）+ 内联 `mp_limb_t` 数组（小端，符号 + 幅值）；提供构造（`biu_int_new` / `from_u64` / `from_i64` / `from_decimal`）、`biu_int_install_prefill`（`Int()` = 0）与全部数值原语（比较 / 取负 / 加减乘除余 / 位运算 / 移位 / `hash32`）；`biu_int_install_ops` 在 builtin init 中装配 14 个原生运算符（算术 6 + 位运算 6 + `Compare` + `Hash`）。**已接入 libgmp**（`libbiu_rt.so` 的 `NEEDED` 含 `libgmp.so.10`），使用 `mpn` 低层接口；**仍留空**：十进制**输出** / `to_i64`、`Index` / `LogicNot` 重载、`hash_map` 以 Int 为键。
- **对外 API**：`createGCState` / `releaseGCState`、`createGC*` 系列、`pinGCItem` / `unpinGCItem` / `object_set_field_unpin`、`GCCollect` / `GCLoop`、`biu_frame_*` / `biu_closure_create` / `biu_var_create`、`biu_call`、`biu_new` / `biu_type_spec` / `biu_vtable_create` / `biu_obj_is_type` / `biu_type_is_type`、`biu_module$init$builtin` / `biu_module$macro$builtin` 等。
- **边界**：与编译器前端（`biuc_core` / `biu`）相互独立，编译前端不依赖它；将来由代码生成产物链接。
- **构建**：CMake 目标 `biu_rt`（`SHARED`，`VERSION` / `SOVERSION` 版本化），源列表含 `runtime.c` / `startup.c`、`gc/` 三文件（`gc.c` / `mm.c` / `queue.c`）及布局层 / 调用协议 / 类型系统 / builtin 模块（`layout.c` / `call.c` / `type_sys.c` / `builtin.c`），链接 `mimalloc` 与 `atomic`，产物 `build/libbiu_rt.so`（含 `.so.0` / `.so.0.1.0` 符号链接）。

---

## 6. 当前实现状态

- ✅ Tokenizer：缩进/去缩进、注释、字符串/符号/词/数字正则、REPL 模式、位置报错——实现完整（头文件内联）。
- ✅ Parser 框架：AST、组合子、块/语句规则、按优先级表表达式解析——实现完整。
- ✅ 宏文法：`macro block` / `macro block A + B` / `macro stmt` 三条语句规则已注册（相关关键字 `macro`/`block`/`import`，`import` 为保留关键字），可在 `demo.biu` 上走通 token 打印与 AST 解析流程；宏引入操作不再是语句，改为文件开头编译器注释 `#biu:macro <qualified_name>` 触发（[compile.md](compile.md) §6.4）。
- ✅ **运算符编号契约（`src/biu_rt/op_enum.h`）**：`builtin.Operator` 的符号表位置（`biu_op_pos`：`BIU_OP_POS_INDEX`…`BIU_OP_POS_HASH`，上界 `BIU_OP_POS_COUNT` = 23）与 `class __op_table` 的索引槽位（`biu_op_index`：`BIU_OP_IDX_INDEX`…`BIU_OP_IDX_CONVERT`，上界 `BIU_OP_COUNT` = 17）只在**一个零依赖头**里定义（不 include 任何东西、无函数 / 宏 / extern 数据），运行时（C）与前端代码生成（C++，`mlir_exp.hpp` 经 `biuc_core` 的 `${src}` include 目录包含 `biu_rt/op_enum.h`）共用同一份；`static_assert` 把 23 / 17 冻结成契约，顺序表改错会先编译失败。`biu_op_symbol_at(ctx, biu_op_pos)` / `biu_call_op_at(ctx, biu_op_index, …)` / `biu_op_index_of_enum_pos(biu_op_pos)` 的形参即枚举，`builtin.c` 名表用 `BIU_OP_POS_COUNT` 定长 + `BIU_OP_POS_*` 设计指示器，`type_sys.h` 的 `#define BIU_OP_COUNT` 改为 `biu_op_index` 的枚举成员；`irExpTable` 39 行的 `enumPos` / `opIndex` 与全部测试断言都不再有裸数字（非运算符节点用哨兵 `BIU_OP_POS_COUNT` / `BIU_OP_COUNT`）。
- ✅ **调试信息（源码位置 / DWARF 行表）**：位置是一级产物——`CodePosition` 确定性初值（`row=0,col=0`）+ `parseTopLevel` 让包装节点继承文件根位置 + `runTransforms` 末尾 `fillMissingPositions` 三层补齐，最终 `$IR` 树无 `{0,0}` 节点；`IrGenState::loc` 随表达式节点收窄，所有语义调用经 `irCall(IrGenState&, …)` 带 `FileLineColLoc`，`and`/`or` 的短路分支块同位置；每个 `func.func` 的 Location 为 `FusedLoc([FileLineColLoc], LLVM::DISubprogramAttr)`（MLIR 行表的前提），`DICompileUnitAttr` / `DIFileAttr` 每 module 一份、`DIEmissionKind::LineTablesOnly`；`translateModuleToLLVMIR` 因此产出 `!llvm.dbg.cu` / `!DIFile` / `!DISubprogram` / 真实行列的 `!DILocation`（`docs/compile.md` §11）。`generateIR(..., emitDebugInfo=false)` 可关。`biu build -g/--debug-info` 会保留源码 Location/DI 文本，原生后端在 `-g` 时 materialize `llvm.func` 的 `DISubprogram`，最终 ELF 带入口及依赖 `.biu` 的 `.debug_line`；默认构建不运行该步骤、不生成行表（详见 [debugging.md](debugging.md) 与 [compile.md](compile.md) §11）。留空：变量 DIE / `DILexicalBlock` 作用域树。
- ✅ **调试检查（阶段 2/3，LLDB 变量查看与结构化服务）**：`biu build -g` 在 ELF 内嵌入 `biu_debug_metadata`（函数/源码作用域/帧槽位/debug 槽）；运行时提供只读 `biu_debug_*` ABI、调试帧栈、实例成员读取与 `None`/大整数/转义字符串格式化；`tools/lldb/biu_lldb.py` 注册 `biu frames` / `biu vars` / `biu print` / `biu members`，支持选中外层 Mobius 帧、闭包链与用户 class 实例字段。阶段 3 增加结构化 Python 调试服务（`DEBUGGER_SERVICE_VERSION`、`debug_frames` / `debug_scopes` / `debug_variables` / `debug_children`）及成员值指针 ABI，现有命令复用该服务；值树扩展增加通用只读值树 ABI（List/Dict/Set/Str/迭代器/函数/closure/class/type_spec）与泛型实参显示。CodeLLDB 1.12.1 + VSCode 评估见 [debugging-codelldb.md](debugging-codelldb.md)。测试：`test/debug_inspection_test.cpp`（`DebugInspection.*` 9 用例，含 module closure 实时解析、预分配模块 closure、实例成员读取与成员值指针、通用值树与类型特化显示）、`test/lldb_plugin_test.py`（独立 ctest `lldb_plugin_test`，含结构化服务与通用值树）、`CompileManager.DebugInspectionMetadata`、`Cli.BuildDebugInspectionMetadata`。文档：[compile.md](compile.md) §11.7、[runtime/debug.md](runtime/debug.md)、[debugging.md](debugging.md)、[debugging-codelldb.md](debugging-codelldb.md)、[tools/lldb/README.md](../tools/lldb/README.md)。
- ✅ 一般表达式文法 `commonExp`：`expression-stmt` 语句已装配可用（compile.hpp ctor 经 `initCommonExp` 配置，`src/biuc/exp.hpp`）——14 层运算符优先级表（SubExp/FuncType、Member/FuncCall/Index/TypeSpec、Neg/LogicNot/BitNot、Mul…Range）+ Var/Int/Float/Str 操作数原子与关键字原子 `Self`（表示「当前类型」；方法体内按函数对象 Self 上下文解析，无上下文位置保留无名 `TypeVar`；原子词表键含词形，故关键字可与 `not` 等同 subtype 关键字区分）及 `self`（读取当前函数对象接收者槽），并注册 `not`/`is`/`and`/`xor`/`or`/`await` 六个词形运算符与 `Self`/`self` 共八个保留关键字（关键字词表全前端共享，见 [macro.md](grammar/macro.md)）；`foo` / `123` / 字符串字面量现可解析为表达式语句（原 `BlockParseFailed` 断言相应翻转）；运算符重载**数据模型与分派链路**已在 runtime 实现（运算符索引表 + class `__op_table` + `biu_call_op`，见 [type_sys.md](type_sys.md) §5.2.1 / §5.2.2），**重载声明语法与 `__op_table` 生成已实现**（内置装饰器 `@op(Operator.<名>)` → `biu_op_impl_add`，见 [class.md](grammar/class.md) §6.3）；`builtin.Operator` 枚举 23 值（其中 17 项映射到连续索引 0..16；末尾 `Hash` / `Convert` 仅重载用、无语法形式、不入优先级表；Convert 按目标类型分派）、比较协议 Compare（六比较符统一重载）与已知解析限制见 [exp.md](grammar/exp.md)。**表达式求值 lowering 已实现 38/40 个节点**（第 36 个是 refExp 组件节点 `Ref`，第 37 个是 Float 字面量，第 38/39/40 个是 ListLiteral / DictLiteral / SetLiteral，[ref.md](grammar/ref.md)）（[exp.md](grammar/exp.md) §9）：表达式语句 → `$IR/exp` → **栈式** runtime 调用——中间结果 push 进当前函数栈帧的临时槽、消费后 pop（栈帧即求值栈，[layout.md](runtime/layout.md) §2.5；SSA 值不是 GC 根，落进帧才受保护），帧容量按语句槽位峰值编译期规划；覆盖 Var / Int / Float / Str / ListLiteral / DictLiteral / SetLiteral / SubExp / Member / Index（单下标）/ Self / FuncType / FuncCall / TypeSpec / 三个一元 / 10 个二元 / 六个比较符 / Is / And / Xor / Or——运算符按**编译期常量索引**分派（`biu_call_op_at`），只有六个比较符需要符号量（`biu_op_symbol_at`，无名字遍历）后交 `biu_compare`，调用与类型构造经 `biu_invoke` / `biu_type_spec` / `biu_func_type_new` / `biu_self_type_var` / `biu_self_type_value`，实参元组用 `biu_tuple_new`/`set` 在帧槽里装配，`is`/`xor` 经 `biu_bool_*` 产出 `builtin.Bool` 符号量、`and`/`or` 生成 **显式 CFG 短路**（`biu_bool_test` / `biu_bool_normalize`），超出 i64 的字面量走 `biu_int_from_decimal`（`ops.h` §9）；留空节点（`Await` / `Range`）在编译期报「表达式求值尚未实现」。`$IR/func` 的函数体同时获得**帧生命周期**（`biu_frame_current` / `biu_frame_enter` / `biu_frame_leave`，首次由代码生成执行 layout.md §2.1 的协议）。
- ✅ 单元测试框架：五十个测试源文件统一编译为单一目标 `unit_test`（build/unit_test），由 `catch_discover_tests(unit_test)` 逐个注册为 ctest 用例（合计 988 个，全部通过；另有独立 MLIR 冒烟测试、`$IR`→MLIR 生成测试、`lldb_plugin_test` 与 `vscode_debug_ui_test`，ctest 合计 992）。
- ✅ 单元测试（tokenizer）：`test/tokenizer_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 21 个用例，ctest 全绿。覆盖：文档 4 行示例完整 token 流、多字符符号、字符串与转义、整数负向前瞻、浮点字面量正反例 / 边界 / token 名称、注释（行尾/整行）、缩进矩阵（同级/Indent/Dedent 缓存/wrong indent/多级跳变/文件结束补发 Dedent）、REPL（EOF/缩进回退）、空文件、末行无换行、I/O 错误、TokenStream（子类型/illegal token/缓存回溯/debug 格式）。
- ✅ 单元测试（parser 引擎）：`test/parser_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 28 个用例，ctest 全绿。覆盖：组合子各 Node 的 parse 直接用例（TokenNode 类型/子类型/specValue/通配值、SeqNode 顺序与中途失败复位、SelectNode 分支优先与全失败复位、RepeatNode min/max/npos/min=0 零次匹配）、表达式引擎（优先级/左结合/前后缀/子表达式/失败复位）、块（多行/单行/逆序匹配/`block parse failed.`/`unexplained dedent.`/空子块）、语句（行尾 EOL、`:`+EOL 消费不入 AST）。全部用自包含迷你文法驱动，不依赖宏文法（oracle: parser.md §4-§7/§9/§10.1）。
- ✅ 单元测试（宏文法与顶层装配）：`test/macro_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 19 个用例，ctest 全绿。覆盖：demo.biu 全 token 流与全 AST 精确匹配（oracle: macro.md §3.1）、宏语句三规则形态与匹配序（macro_block / macro_block_add / macro_stmt，均无 `:`、无子块；`import` 为保留关键字——ImportIsKeyword 用例，macro-import 语句语法已移除，见 macro.md §2.8）、宏表达式全部 MacroExpId 形态/优先级链/非法形式、关键字/标识符子类型区分（oracle: macro.md + parser.md + tokenizer.md §3.1）、表达式语句可用性（`foo`/`123`/字符串 → `builtin/expression-stmt`，commonExp 节点 subId = CommonExpId；失败句收窄，见 Macro_Block.ExpressionStmt / BlockParseFailed）。
- ✅ 单元测试（commonExp 一般表达式文法）：`test/common_exp_test.cpp`（Catch2 v3；用例自 macro_test.cpp 拆分迁出，TEST_CASE 名与 tag `[CommonExp]` 逐字未变）经 `catch_discover_tests` 注册 15 个用例，ctest 全绿。覆盖：**一般表达式 commonExp**（`CommonExp.*` 组，oracle: exp.md——原子/优先级 oracle/后缀 Member·FuncCall·Index·TypeSpec/FuncType/前缀/await·Range 位点/`{` 身份消歧（FuncType vs TypeSpec）、ListLiteral / DictLiteral 合法 / 非法 / 嵌套 / 尾逗号 / 与 Index·FuncType 消歧 /已知限制失败锁定，含 BlockParseFailed 翻转：`foo`/`123` 现成功解析为表达式语句）。
- ✅ 单元测试（module/package 解析）：`test/package_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 22 个用例，ctest 全绿。覆盖：段校验（数字开头/连字符/空段 → 各 prefix 均 nullopt；**关键字段为合法标识符**——关键字名 package/module 可正常解析、不存在的关键字名 → nullopt（模块缺失，非关键字拒绝））、ROOT 分支（包根/文件 module/嵌套文件/纯目录/目录内同名 biu 为实际实现/同名文件目录并存 file-wins 严格级联/不存在）、LIBS 分支（按 yaml name 索引而非目录名/包根 module 可选 `<package name>.biu` 实现/无 yaml 目录不算 package/未找到/空 parts → nullopt）、UNKNOWN 分支（ROOT 优先、失败转 LIBS 兜底、两者皆失败、空 parts）、package.yaml 解析变体（前导空格/引号/行内注释/未知字段/缺 name/关键字名/非标量 name/畸形 YAML）、公开静态 `readPackageName`（合法 yaml → name / 缺 yaml / 缺 name / name 非标量 → nullopt）（oracle: module.md §2/§4/§5/§6）。
- ✅ 单元测试（无锁队列）：`test/queue_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 7 个用例，ctest 全绿。覆盖：空队列返回 NULL、FIFO 出入队、LockFree 出入队、混合访问（EnQueue/DeQueue/LockFree* 交替）、哨兵复位与队列复用（drain 后 head==tail 且可继续使用）、releaseQueue 契约、顺序压力（1000 项 FIFO 全对）。仅单线程用例（oracle: gc.md §8；队列节点分配走 q->heap，mimalloc 堆仅限创建线程，跨线程共享即未定义行为，见 gc.md §1/§9）。
- ✅ 单元测试（GC）：`test/gc_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 10 个用例，ctest 全绿。覆盖：状态生命周期（currentWhite 0→1→0 翻转、stage 复位）、对象创建与字段（六类型、pin 语义、初始灰、字段清零）、两周期回收（垃圾 finalizer 计数为 1，args 非 NULL 空元组保证）、首轮保护与多周期精确回收（c2/c3/c4 各代恰回收一次）、可达性链存活（root→tuple→native/bytes）、标记经各类型传播（object 体/iface vTable·data/ref getter·setter）、pin-unpin 协议、堆占用记账（heap->used 基线 >0 → 增长 → 回收归位）、extendType 统一遍历、tuple 槽位 biu_field 标记顺序回归（tagged 指针 / tagged-NULL / 全 F 哨兵三组，对应「哨兵[原始值]→掩码→NULL[掩码后]→gc_gray」顺序）（oracle: gc.md §3/§3.4）。
- ✅ 单元测试（布局层）：`test/layout_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 6 个用例，ctest 全绿。覆盖：帧创建与槽位清零（size<3 → NULL）、帧链接与复位（value[0] 挂/断）、closure 创建（全元素 NULL）、var_desc 创建、帧链 GC 存活（底部帧 pin 固定，链上帧两周期存活；unlink 后回收，heap->used 记账断言）、module 布局宏与入口符号宏（oracle: docs/runtime/layout.md）。
- ✅ 单元测试（调用协议）：`test/call_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 26 个用例，ctest 全绿。覆盖：**`Self` 约束解析**（实例方法 self 槽 = 实例 / 类方法 Self 上下文槽 = 所属 class；未命名 `type_var` 约束按当前类型解析：同 class 通过 / 异 class 失败 / 两槽皆空维持原失败路径 / 显式 Self 上下文优先）、函数对象布局导航（type→6 槽函数描述对象→native/参数描述，oracle: docs/type_sys.md §2/§4）、位置/命名参数填充、越界与未知名/覆盖报错、默认值工厂（args 为非 NULL 空元组）、装配期帧挂载（工厂内观测 value[2] 持有 final、未 pin 工厂产物经受后续工厂 GC 存活）、缺少必需参数、类型检查无约束（类型槽 = Any → 任意值通过）与接线（类型槽 = 类约束 → 经 biu_obj_is_type 真实判定：匹配通过 / 不匹配装配失败）、**类型特化调用支持**（泛型函数描述对象 `G{T}` → `biu_type_spec` 特化 → `biu_call` 经 extendType 分派识别特化描述对象、参数约束经惰性消解后判定：匹配通过 / 不匹配装配失败；泛型未特化直接调用报错；非 FUNC/TYPE_SPEC 描述对象 → 「callee 不是标准函数对象」）、args 经帧 value[2] 全程可达（BIU_FN 内 GCCollect）、帧链接（入口挂链/出口复位）、NULL callee/args 防御（oracle: docs/runtime/call.md）。
- ✅ 单元测试（类定义 / `@op` / `super`）：`test/class_test.cpp`（`[class]`，17 用例：文法与 `$IR`、生成端 `biu_op_impl_add` 恰一次 / 类成员落点 / `@op` 全部拒绝路径；**`Class.InitPrototype`**：`__init__` 只生成一份函数体（类成员原型），预填充改为 `biu_func_obj_derive` 派生）+ `test/class_runtime_test.cpp`（`[class-runtime]`，33 用例：`biu_class_new` / `biu_member_def` 形状与错误、`const` 只读、类方法 Self 上下文、mixin 与嵌套类型、类定义早于后置模块绑定的实例化访问（`ClassRuntime.JitLateModuleBinding`）；`ClassRuntime.FuncObjDerive`（共享描述对象 / 不改原型）、`ClassRuntime.Super`（C 层全部错误路径 + `Self` 约束按当前实例解析）、`ClassRuntime.JitStrIteration`（`Str.char` + `for` 逐字符迭代）；**以 `grammar_test/op/demo_op.biu` 为 oracle 的 `ClassRuntime.JitOpDemo`**：`+` / 一元 `-` / `<` / `<=` 经 `__op_table` 分派；**以 `grammar_test/class/demo_super.biu` 为 oracle 的 `ClassRuntime.JitSuperDemo`**：`super(Base, p)` 分派到 `Base.__init__` 且 `seen == payload`）。
- ✅ 单元测试（类型系统）：`test/type_sys_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 43 个用例，ctest 全绿。覆盖：**运算符实现登记 `biu_op_impl_add`**（`OpImplAdd.Register`：二元三元组 / 懒建表长度 17 / `biu_op_table_check` 通过 / 追加保序 / 一元右槽 None；`OpImplAdd.Rejects`：非 class / 索引越界 / 非函数 / arity 不符 / 无 `Self` 约束且**失败不写入**）、**前端运算符名表 ↔ 运行时 `biu_op_index_table` 交叉校验**（`OpDecorator.NameTable`：名字 / arity / 六比较符不占槽位）**运算符索引表**（17 项顺序 / `enumPos` / `arity` / 短名·全名·符号查询 / 六个比较符号 → `-1` / `Hash` 索引 15·arity 1·`CallOpHash` 一元分派 / `Convert` 索引 16·arity 1）、**`Self` 语义**（`biu_is_self_type` / `biu_self_type_of` / 三条填充路径解析）、**`__op_table` 校验**（NULL 表合法；长度、三元组步长、`Self` 必居其一、一元右操作数为 None、实现槽须为函数对象等规则）与 `biu_op_impl_list` 访问器、**运算符重载分派 `biu_call_op`**（`CallOpMatch`：左表命中 / `op_impl_list` 逆序优先 / 承载侧约束须为 `Self` / 左表无匹配反射右表 / 一元 1 实参 / `Index` arity 2 / 实现参数表字面 `Self` 经 `biu_call` 步骤 3.1 从条目自身 Self 上下文槽端到端消解 / 别名 `Any` 约束与左表优先；`CallOpErrors`：六个比较符号与非法符号 / 一元-二元实参个数与 `left == NULL` 防御 / 两侧均无匹配 / 约束不满足 / `op_impl_list` 结构非法与实现槽非法 / 不分派副本、不改写共享条目的 self 槽 / 错误标志重置后再分派成功 / GC 两周期后仍可分派 / 函数描述对象形态条目经包装函数对象调用）、布局常量与对象槽位（函数描述/参数描述/class/type_spec/type_var/enum/symbol/interface/type_exp 的 **8 个互异 extendType**）、`biu_type_spec`（分层、实参约束校验与错误、尾部缺省填充、函数对象特化）、`biu_fill_type_var`（占位符消去与错误路径）、`biu_resolve_param_constraint`（**参数约束惰性消解**：type_var → env 最内层实参 / 复合递归 / 无占位原样 / NULL 约束与 env==NULL 原样）、`biu_vtable_create`（字段映射与缺失报错）、`biu_new`（mock 基类/当前类预填充顺序 + `__init__` 透传、特化实例化、裸泛型类拒绝）、`biu_type_is_type(ctx, ..)`（恒等/NULL=None 严格/Any/5b 元类型/基类链/枚举符号量/函数描述逆变协变/接口 duck-type/type_exp 两侧规则）、`biu_obj_is_type(ctx, ..)`（实例/符号量/duck-type/union·intersection）、**Convert 注册 / 表校验 / `biu_call_convert` 目标类型分派与 GC**（`OpImplAddConvert` / `OpTableCheckConvert` / `CallConvert*`）、**ctx->builtins 为 NULL（未注册）时的保守降级**（oracle: docs/type_sys.md）。
- ✅ 单元测试（builtin 内置模块）：`test/builtin_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 10 个用例，ctest 全绿。覆盖：两个标准入口（`biu_module$init$builtin` / `biu_module$macro$builtin`）符号编译链接、init 入口构造 module 对象与全部 builtin 内容对象（返回 callee、`body[0]` = 「builtin」bytes、`body[1]` = 27 个 var_desc 模块变量 closure（None…Set）、`type` = builtin.Module、GC 两周期后整图存活）、closure 27 变量逐一存在（None 值 = NULL、class/enum/symbol 种类与完整类型名）、元类型对象细节（Class 自指、成员索引表逐名（含 builtin.Int 的 `$impl`）、Bool 符号表 [False, True]、enum backref、**Operator 符号表 23 项按序**（Index…Compare、Hash、Convert，全名 `builtin.Operator.<名>`、symbol backref、成员不进 closure））、类型系统集成（init 自动填充 `ctx->builtins` 锚点后 Any/5b 元类型/枚举符号判定正确、零锚点保守降级）、宏入口无操作（返回同一指针、字段不变）（oracle: docs/builtin.md §3/§5）。
- ✅ 单元测试（builtin.Int 大整数）：`test/int_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 26 个用例，ctest 全绿（以 `mpz_t` 作算术 oracle）。覆盖：class 形态与 `__op_table` 结构、`$impl` 载荷布局（零值 / 单 limb / `UINT64_MAX` / 多 limb）、构造（`from_u64` / `from_i64` / `from_decimal`）、比较 / 取负 / 加减乘除余 / 位运算 / 移位 / Hash、运算符分派（`biu_call_op_at` / `biu_call_op`）、比较协议（`biu_compare`）、14 个函数描述名、错误路径、两轮 GC 后运算符与哈希稳定（oracle: docs/runtime/bigint.md）。
- ✅ 单元测试（保序 hash 表）：`test/hash_map_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 28 个用例，ctest 全绿。覆盖：vTable 缓存表的哈希分桶 / 扩容迁移 / 键值对保序（插入序迭代） / 删除后链表重链接 / 查找 / 遍历 / 固定键对象（GC 固定语义）等（oracle: docs/runtime/hash_map.md）。
- ✅ 单元测试（编译上下文）：`test/compile_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 28 个用例，ctest 全绿。覆盖：规则集常量（`$IR` / `builtin`）、公开名判定（`isPublicName`：非下划线开头）、transform 五阶段顺序、编译上下文词法读取器（token 序列）、内存源码构造 `CompileContext(filename, source_text)`（错误位置/语义检查/编译器注释）、语法解释环境顶层解析（`parseTopLevel` 返回 `{builtin, moduleRoot}` 包装根：子0 文件根 block / 子1 增补 commonBlock）、transform 规则表可扩展（每阶段可选回调）与内置规则注册形态（构造时注册 10 条：`builtin/moduleRoot` 转换规则（最先注册 → SyntaxConvert 应用逆序最后执行）+ `builtin/commonBlock` 转换规则（把 moduleRoot 子0/子1 包装为 `$IR/func`）+ 三条内置 macro 规则（各含语义检查 + SyntaxConvert 回调，SyntaxConvert 把语句转换为 `$IR/macro_*` 追加到 macro 入口 block 并返回空数组）+ `builtin/pass`（→ `$IR/pass`）+ 四条 import 规则（各含语义检查 + 变量名注册 + SyntaxConvert → `$IR/import`））、transform 管线分派（节点驱动按源码顺序分派注册规则 / SyntaxConvert 按注册逆序逐条规则整树后序递归转换——AST 子节点先转换、结果 splice 进父节点、token 原样保留、仅按 rule 匹配节点调用回调、根须恰 1 个节点否则抛 wrong rule.，含替换/增殖与错误路径）、**$IR 规则集转换端到端**（`Compile.IRRuleSetModuleTransform`：`macro block demo` + `macro stmt …` + `pass` → runTransforms 后根为 `$IR/module`、恰 2 个 `$IR/func`（subId 0/1 = init/macro 入口）、init 入口 block 仅剩 pass 语句（宏语句已移除）、macro 入口 block 含 2 个 `$IR/macro_*` 节点且顺序与源码一致（macro_block 先、macro_stmt 后，token 树原样保留））、公开内容登记、**semanticCheck 拆分**（独立方法 `ctx.semanticCheck(*ast)`：parent 链、macro 语句文件根 block 归属检查（祖父 rule 须为 `builtin/moduleRoot`）；不再登记——宏注册运行期经模块 macro 入口进行；无包名校验——任意标识符段均接受；返回 **import 目标列表**——自定义规则回调向 `ctx.imports` push 后由 semanticCheck 返回，runTransforms 不再含语义检查阶段）、编译器注释（`parseCompilerComments(current, resolver)`：`#biu:macro` 指令解析返回 **ModulePath 列表**（断言 package/parts/sourceFile/isDir）、**ROOT 头**（裸 `ROOT` = 包根 module、`ROOT.a` = 兄弟 module）、**LIBS 头**（`LIBS.lib.vec` 解析、裸 `LIBS` 静默跳过）、**关键字段合法**（`#biu:macro pass` 不抛错、解析失败静默跳过返回空）、解析后 tokenizer 重置到文件开始可继续 `parseTopLevel`、`#!` 行忽略、多指令、普通 `#` 注释行结束段、无注释返回空、非法名/未知指令/多余内容抛「编译器注释格式错误」）（oracle: docs/compile.md §2/§3/§4/§5/§6.4）。
- ✅ 单元测试（注释保留与格式化）：`test/format_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 16 个用例，ctest 全绿。覆盖：原始 AST 注释保留（默认关闭、全部形式、文件头 `#biu:`/`#!`、块头注释、失败不返回部分结果、AST 形状不变）、格式化器（4 空格缩进、token 空白、注释、空行策略、不自动插入、语法错误抛错、只做语法解析、语法错误语义文件可格式化、`grammar_test/` 全量往返/幂等/token 序列不变）。
- ✅ 单元测试（CLI 接口）：`test/cli_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 54 个用例，ctest 全绿。覆盖：`pkg init`（任意名接受——非标识符名 `bad-name` / 关键字 `pass` / `import` 均创建 `package.yaml` 内容 `name: <name>`；已存在不覆盖 / 缺 name）、`run`（文件/目录入口、argparse `--` + `remaining()` 捕获、`--help`/`--check` 透传、argv[0]=module 原文形状、编译/运行期错误、不落 `.biu_cache`、不生成产物）、`fmt`（单文件/目录递归、隐藏目录与 `.biu_cache` 跳过、`--check`/`--stdout`、模式互斥、部分失败继续、原子写回与权限保持）；`build`（`.biu` 文件 / 带实现的目录 module 解析并生成可执行产物；产物实际运行退出 0；**包内构建**（`package.yaml` + `foo.biu` → rc 0 且创建 `.biu_cache` 目录）；**非法入口名** `my-file.biu` / 目录缺实现文件 / 不存在 / 非 .biu 文件 / 语法错误 → 退出码 1；`-o` 精确输出；macro-import（经 `#biu:macro` 编译器注释）构建成功 rc 0 / 注释格式错误 rc 1 / 可解析依赖 rc 0 / 成环（a↔b 注释互引）rc 1；import 依赖链接运行；package 目录默认名取 package 名，非法/缺失 package 名与缺实现失败；未捕获异常退出非零；输出等于入口源/输出目录/父目录缺失/`--lib` 延期 → 失败）、无子命令 / 未知子命令（退出码 1；另覆盖 build 生成启动源 `main(argc, argv)`/`with_args` 与带/不带参数运行、`makeRunArgv` 的 `[module 原文] + args` 形状、`ls` 非法参数），以及 `Cli.BuildDebugInfo*` 对 `-g`/`--debug-info` 行表、默认无行表、依赖 module 行表、构建参数位置与调试运行等价、后置模块绑定在 build/run 下的一致性、后置 builtin import 及未初始化读取错误的覆盖（oracle: docs/cli.md）。
- ✅ 单元测试（LSP）：`test/lsp_support_test.cpp` 经 `catch_discover_tests` 注册 3 个用例，覆盖编译器 `file:row:col: message` 错误解析、UTF-16 列折算（ASCII/非 ASCII/越界）、整文档范围与 token span 长度；`test/lsp_server_test.cpp` 注册 12 个用例，覆盖 `biu ls` 能力声明、初始化前请求拒绝、正常/未 shutdown 退出码、未保存文档诊断与清除、未保存 `import` 依赖、依赖错误回退、格式化与失败后恢复、URI 空格与工作区/临时目录隔离，以及 full semantic tokens 的图例/不声明 range·delta、全类别与修饰符、UTF-16 长度、未保存刷新、编译失败空结果（oracle: docs/cli.md §9、docs/compile.md §8/§12）。
- ✅ 语义高亮 token 收集：compiler 以默认关闭的可选 sink 从 `LexicalScope` 与代码生成路径收集变量/参数/函数/方法/类/枚举/接口/成员/import/builtin 的语义标识符，并从 TokenStream 收集 keyword/comment/string/number/operator；`CompileManager` 开启时把规范化后的 token 列表存入 `CompileResult::highlightTokens`。`biu ls` 在诊断编译中启用收集并按文档版本缓存，通过 `textDocument/semanticTokens/full` 返回 UTF-16 相对编码；图例与分类规则见 docs/cli.md §9，compiler 实现见 docs/compile.md §12（`test/semantic_highlight_test.cpp`、`test/compile_manager_test.cpp` 覆盖）。
- ✅ 单元测试（生产 JIT 运行）：`test/jit_run_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 8 个用例，ctest 全绿。覆盖单 module、用户 import、多层 import、imported module init、builtin import、未捕获异常、缺失 module 符号与重复 import 的 moduleCache 复用；`test/startup_test.cpp` 覆盖带参数启动 API 与旧的空参数 API。
- ✅ 单元测试（CompileManager）：`test/compile_manager_test.cpp`（Catch2 v3）经 `catch_discover_tests` 注册 19 个用例，ctest 全绿。覆盖：内存源码覆盖入口 `SourceOverlayEntry` 与依赖 `SourceOverlayDependency`（入口/依赖优先覆盖且不改磁盘）、`emit` 成功（协程 compile 完成、结果入缓存）、二次 emit 缓存命中（不重复编译）、解析错误传播（`@` → 错误含源文件路径）、缺源文件（「模块没有源文件」）、`link` 校验（未编译 / clean 后 → 「模块尚未编译」）、emit 拆分（`emit` 返回可等待对象、不阻塞，错误在 `.wait()` 抛出）、环检测（a↔b 相互 `#biu:macro` 引用 → 「import 循环依赖」）、自引用（自身成环）、目标编译失败向导入方传播原错误文本、macro-import 可解析（`#biu:macro` 目标编译完成后本模块继续）、**ROOT 头端到端**（`#biu:macro ROOT.b` + b.biu → 等待完成无异常）、macro-import 不可解析静默跳过、highlight token 收集默认关闭与显式 opt-in（MLIR 文本不变）、调试信息开关默认关闭与开启时 MLIR Location/DI 文本保留（oracle: docs/compile.md §6/§8/§12）。
- ✅ CLI 接口：程序 `biu`（argparse v3.1 解析，`src/biuc/cli.hpp` / `cli.cpp`，入口 `main.cpp` 薄包装）：`pkg init <name>` 创建 `package.yaml`（名字原样写入，不做校验；非法名由消费层 resolve 期 `ModuleResolver` 段校验拒绝）；`build <module> [-o <file>] [-g|--debug-info]` 按 CompileManager 流程执行（`-g` 保留行级调试信息）——入口路径解析出包路径与目标 ModulePath（`resolveBuildEntry` + `resolveEntryModulePath`，失败 → 「biu: 入口模块解析失败：<module>」rc 1）→ 当前目录 `.biu_cache` → `ModuleResolver(libraryPath)`（**单参，无关键字列表**）→ `CompileManager` 的 `clean`（清理缓存）/ `emit`（启动编译并同步等待；协程 `compile` 内完成词法 + 语法解析 + 语义检查（semanticCheck，返回 import 列表）+ 完整 transform + MLIR 文本生成，import 语句与 macro-import 触发依赖编译与环检测）/ `link`（收集依赖、MLIR→原生对象、生成启动 `main`、`cc` 动态链接 `libbiu_rt.so` 并写 rpath）——`emit`/`link` 抛出的 `runtime_error` 以 `biu: <what>` 输出；`-o` 精确输出，默认当前目录下文件 stem / 非 package 目录目录名 / package 目录 package 名；`--lib` 动态库输出延期；`fmt <path> [--check] [--stdout]` 提供单文件/目录格式化（见 [cli.md](cli.md) §7、[formatting.md](formatting.md)）；`run <module> [-- <other-args>]` 提供即时 JIT 执行（见 [cli.md](cli.md) §8、[compile.md](compile.md) §7.2），build 产物与 run 均将含 `argv[0]` 的参数数组写入 `runtime_ctx`；`ls` 启动 stdio language server（LSP 生命周期、诊断、格式化、未保存覆盖与 full semantic tokens，见 [cli.md](cli.md) §9、[compile.md](compile.md) §12）；退出码 0 / 1，见 [cli.md](cli.md) §4。
- ✅ **VSCode 扩展（语言支持，`add-vscode-language-support`）**：`tools/vscode` 扩展的 displayName 为 `Mobius`、language id 为 `mobius`、关联 `.biu`；本地 TextMate grammar（注释、字符串、数字、关键字、内建类型/常量、装饰器、用户类型、运算符）与 language configuration（`#` 注释、括号配对/自动闭合、冒号块缩进与折叠）；通过 `vscode-languageclient` 启动既有 `biu ls`（全文同步、诊断、格式化、full semantic tokens；不提供补全/悬停/跳转/代码操作；首版单根）；`mobius.compilerPath`（默认 `biu`）控制语言服务器、构建和运行，设置变更仅在当前有 Mobius 文档打开时自动重启，另有 `Mobius: Restart Language Server`；语言服务器按需启动由 `enable-vscode-add-configuration-templates` 引入；`Mobius: Build Current File`（stdout/stderr 进入 `Mobius` 输出通道）与 `Mobius: Run Current File`（`Mobius Run` 集成终端）；语言支持不声明 CodeLLDB 依赖；调试入口由下一条 `add-vscode-debug-session` 提供，语言调试视图由 `move-vscode-debug-ui-to-sidebar` 提供（替换 `add-vscode-debug-ui` 的 webview）。验证：`tools/vscode/test` 的 Node 测试（当前合计 60 用例）覆盖语言贡献、路径/可执行文件、LSP 启动/生命周期和保存失败；`npm run build`/`npm run package`；VSIX 包含入口/grammar/language configuration（调试入口的资源与验证见下一条）；在 VSCode 1.143.1 + `build/biu` 下验证语言模式与语法高亮、未保存诊断、格式化（provider 与 `Format Document`）、semantic tokens、构建/运行、无活动文件/构建失败/缺失编译器错误、编译器路径修改触发重启/报错以及修正后经重启恢复，并在不含 CodeLLDB 的扩展目录下运行。服务器能力见 [cli.md](cli.md) §9，扩展文档见 [tools/vscode/README.md](../tools/vscode/README.md)。
- ✅ **VSCode 扩展（调试入口，`add-vscode-debug-session`）**：扩展 manifest 为 `mobius` 语言贡献 `breakpoints` 语言类型，启动调试前即可在 `.biu` 编辑器行号槽/`F9` 设置源码断点；在现有 `tools/vscode` 扩展中为 CodeLLDB `lldb` 类型注册配置 provider；`sourceLanguages` 包含 `mobius` 时自动向 `initCommands` 追加随包 `resources/lldb/biu_lldb.py` 与 `resources/lldb/biu_codelldb_ui.py` 的 `command script import`（幂等）并追加 `settings set target.max-string-summary-length 100000`，默认 `expressions: python`，保留用户 `initCommands`/`postRunCommands`/显式 `expressions`，非 Mobius 配置不变；`mobius.debug.showLanguageView` 由侧栏视图管理器读取。构建脚本从 `tools/lldb/` 复制 LLDB 插件与只读桥接脚本并纳入 VSIX，`mobius.lldb.pluginPath` 可覆盖插件路径（相对路径按工作区/文件目录解析，缺失或不可读时报错并用 LLDB 语法引用）。`Mobius: Debug Current File` 保存当前 `.biu`、检查 CodeLLDB/插件/编译器、执行 `biu build <file> -g -o <storage>/debug/<hash>/<stem>`，在普通构建输出之外重新构建并启动 `lldb` launch；编译失败、插件/CodeLLDB 缺失、非 `.biu` 或保存失败时不启动会话。测试：Node 测试覆盖配置识别/注入幂等/命令与表达式保留、插件路径与缺失文件、桥接脚本与字符串摘要设置注入、CodeLLDB 安装探测、调试构建参数/输出隔离、文档校验（当前合计 60 用例）；VSIX 包含 `resources/lldb/` 下的插件与只读桥接脚本；VSCode 1.143.1 + CodeLLDB 1.12.1 验证 `onDebugResolve:lldb` 激活、断点 `demo.biu:8`、`biu frames`/`biu vars`、Python `DEBUGGER_SERVICE_VERSION=1`/`debug_frames()`、普通构建未被覆盖、手动配置保留自定义 `initCommands` 与 `expressions: native`、带空格覆盖插件、非 Mobius 配置不注入、编译失败/插件路径无效/缺少 CodeLLDB 不启动会话。语言调试视图由 `move-vscode-debug-ui-to-sidebar` 提供。文档：[tools/vscode/README.md](../tools/vscode/README.md)。
- ✅ **VSCode 扩展（Run and Debug 侧栏语言调试视图，`move-vscode-debug-ui-to-sidebar`）**：该 change 将 `add-vscode-debug-ui` 的编辑器 webview 迁移为 Run and Debug 侧栏中的原生 TreeView `Mobius`；`biu_codelldb_ui.py` 只保留只读桥接（`extension_message`、服务适配、stop 状态），不再注册 `biu ui`、不再分发 HTML/JS，也不再读取静态资源。视图实现位于 `tools/vscode/src/core/debugView.ts`（纯状态/树映射）与 `tools/vscode/src/debugView.ts`（TreeView/会话管理），新增 `tools/vscode/test/debugView.test.ts`。扩展在 `views.debug` 中贡献 `mobius.debug.languageView`，提供 `Mobius: Show Language View`、`Mobius: Refresh Language View` 和视图标题刷新按钮；会话识别同时检查 `sourceLanguages` 与 provider 注入的桥接脚本 import（VSCode/CodeLLDB 可能不保留 `sourceLanguages`）。provider 注入插件、桥接脚本和 `settings set target.max-string-summary-length 100000`，`mobius.debug.showLanguageView`（默认开启）由侧栏视图管理器读取并控制会话启动时是否自动显示/聚焦；关闭后视图仍可用，Show 命令可显示/聚焦。视图通过 CodeLLDB DAP `evaluate` 的显式 `/py` 调用桥接，使用 `DebugAdapterTracker` 观察 stop/continue，不轮询、不依赖 `_pythonMessage`；显示语言帧（隐藏运行期 C 帧）、源码位置与选中标记、`Locals`/`Closure`、外层帧选择和按需值树（List/Dict/Set/Str、迭代器、函数/closure、class 对象/实例、`type_spec`），同一 stop 保留展开、新 stop 清空旧引用/展开；运行中、无 Mobius 帧/无目标/查询错误/服务版本不匹配显示明确状态并可通过刷新恢复。视图只读，不执行 Mobius 表达式求值、不写变量、不注入原生 Variables/Scopes/Watch，不是自定义 DAP；`biu_lldb.py` 纯 LLDB 行为不变。测试：`test/vscode_debug_ui_test.py`（10 个纯 Python 用例，不导入 `lldb`/`codelldb`）覆盖桥接数据/生命周期与 `extension_message`（refresh、帧选择、展开/折叠、版本/错误、按 debugger 隔离）；CTest `vscode_debug_ui_test`；Node 测试（当前合计 60 用例）覆盖 manifest 视图/命令、桥接脚本与摘要设置注入、无 `biu ui` 注入、`/py` 表达式构造/响应解析、树节点映射等；VSIX 包含 `resources/lldb/` 下的插件与桥接脚本，不含 HTML/JS。VSCode 1.143.1 + CodeLLDB 1.12.1 验证自动打开/聚焦、嵌套语言帧/外层帧、Locals/Closure、按需值树、运行状态、新 stop 清除、无 Mobius 帧/查询错误/版本不匹配及刷新恢复、隐藏后命令重开、关闭自动打开、非 Mobius 会话不显示视图、`biu ui` 未知子命令、保留显式 `expressions: native` 的手动 launch 配置仍通过 `/py` 工作，以及原生 Variables/Scopes/Watch 与调用栈保持既有显示。文档：[tools/vscode/README.md](../tools/vscode/README.md)、[tools/lldb/README.md](../tools/lldb/README.md)。
- ✅ **VSCode 扩展（调试 launch 模板，`add-vscode-launch-templates`）**：增加 `Mobius: Debug File` / `Mobius: Debug Package` 两套 `launch.json` 模板；初始配置 provider 与 `onDebugInitialConfigurations` 已由 `enable-vscode-add-configuration-templates` 移除（见下方条目），模板通过 Add Configuration 按钮和 JSON 补全添加（不修改 CodeLLDB snippets/dynamic provider，不新增 `debuggers` 贡献或可见命令）。`launch.json` 的 `configurations` 数组内与 Add Configuration 按钮提供的补全都直接显示 `Mobius: Debug File` / `Mobius: Debug Package` 两个条目，选择后由内部命令直接插入对应合法 JSONC 配置并保留已有配置/注释，取消不编辑；聚合 `Mobius` 条目和 File/Package 选择器已由 `flatten-vscode-launch-template-suggestions` 移除（见下方条目）。模板中的 `program` 在变量替换前表示 `.biu` 文件或目录 module；provider 的 `resolveDebugConfigurationWithSubstitutedVariables` 先校验入口（Package 需 `<dir>/<dir>.biu`），保存已打开的入口文档并执行 `biu build <entry> -g -o <storage>/debug/<hash>/…`，成功后替换 `program`，失败或编译器缺失时报错中止；已有可执行文件的手动 Mobius 配置不重建。实现包括 `tools/vscode/src/core/launchTemplates.ts`、`debugEntry.ts`、`workspaceAvailability.ts`、`launchJson.ts`、`tools/vscode/src/debugBuild.ts`、`launchTemplates.ts`，测试 `test/launchTemplates.test.ts` / `debugEntry.test.ts` / `workspaceAvailability.test.ts` / `launchJson.test.ts`。Node 测试当前合计 60 用例；VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证 File/Package 构建启动与断点、入口自动保存、JSON 补全插入/取消/注释保留、构建失败/编译器缺失/无效 Package 入口中止、手动可执行文件不重建、非 Mobius 配置与原有命令/原生面板/侧栏视图回归；初始选择移除后的 Add Configuration/按需语言服务器回归见下一条；详见 [debugging-codelldb.md](debugging-codelldb.md) §2.6–§2.7 与 [tools/vscode/README.md](../tools/vscode/README.md)。

- ✅ **VSCode 扩展（Add Configuration 与按需语言服务器，`enable-vscode-add-configuration-templates`）**：移除注册在 CodeLLDB `lldb` 上的 Mobius initial 配置 provider（`provideDebugConfigurations`）及 `onDebugInitialConfigurations` 激活事件，新建 `launch.json` 选择 CodeLLDB 时只生成 CodeLLDB 自己的启动配置，不再显示 Mobius 选择器或追加 Mobius 配置；新增 `onCommand:debug.addConfiguration` 激活事件，冷启动仅打开 `launch.json` 时 Add Configuration 的 suggestions 出现现有 `Mobius` 补全入口（后续由 `flatten-vscode-launch-template-suggestions` 改为直接平铺两个条目并移除 File/Package 选择器，见下方条目），复用现有 JSONC 插入，不新增调试类型、CodeLLDB snippets、`onLanguage:jsonc` 或 `workspaceContains` 激活。语言服务器改为按需启动：激活时仅在已有 `.biu` 文档时连接 `biu ls`，否则等待首个 `.biu` 打开；仅编辑 `launch.json` 或触发 Add Configuration 不启动，`Mobius: Restart Language Server` 可在没有 `.biu` 时显式启动/重启，`mobius.compilerPath`/工作区目录变化仅在当前有 Mobius 文档时自动重启。实现位于 `tools/vscode/src/debugProvider.ts`、`tools/vscode/src/extension.ts`、`tools/vscode/package.json`；Node 测试当前合计 60 用例，覆盖 manifest 中 `onCommand:debug.addConfiguration` 存在、`onDebugInitialConfigurations` 不存在、无 `debuggers` 与宽泛 JSON/workspace 激活，`npm run typecheck`/`npm test`/`npm run build`/`npm run package` 通过；VSIX manifest 含 `onCommand:debug.addConfiguration`、不含 `onDebugInitialConfigurations` 且无 `debuggers` 贡献。VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证初始配置无 Mobius 选择且仅生成一个 CodeLLDB 启动配置、冷启动 Add Configuration 的 `Mobius`/CodeLLDB suggestions 与 File/Package 插入、LSP 按需启动（Add Configuration 不启动、打开 `.biu` 与显式重启启动）、File/Package 模板自动构建启动与断点、普通 JSON 补全及非 Mobius 工作区行为；最终 VSIX 安装到独立扩展目录复验初始配置、冷启动 Add Configuration、按需语言服务器与模板流程。文件行数表同步更新（`debugProvider.ts` 119、`extension.ts` 80）。文档：[debugging-codelldb.md](debugging-codelldb.md) §2.6–§2.7、[tools/vscode/README.md](../tools/vscode/README.md)。
- ✅ **VSCode 扩展（launch 模板补全平铺，`flatten-vscode-launch-template-suggestions`）**：将 `launch.json` 补全中的单个 `Mobius` 聚合条目替换为 `Mobius: Debug File` 与 `Mobius: Debug Package` 两个可直接插入的条目；Add Configuration 按钮与普通 `launch.json` 补全共用 completion provider，suggestions 都直接显示这两个条目，选择后由内部插入命令直接写入对应合法 JSONC 配置，不再显示 File/Package 选择器；移除 `pickMobiusLaunchTemplate` 与 quick pick，内部插入命令新增模板 kind 参数并通过纯辅助函数校验/解析模板，保留文档/位置校验；不新增调试类型、CodeLLDB snippet 或用户可见命令，激活事件与按需语言服务器行为不变。实现位于 `tools/vscode/src/launchTemplates.ts`、`tools/vscode/src/core/launchTemplates.ts`，测试 `tools/vscode/test/launchTemplates.test.ts` 覆盖模板 kind 解析与未知 kind；Node 测试当前合计 60 用例；`npm run typecheck`/`npm test`/`npm run build`/`npm run package` 通过。VSCode 1.143.1 + CodeLLDB 1.12.1 手工验证 Add Configuration 冷启动与普通 Ctrl+Space 都直接出现两个条目、Add Configuration 选择 File/Package 后直接插入且无 File/Package 选择器、CodeLLDB 自带 suggestions 仍在、非 Mobius 工作区不出现 Mobius；最终 VSIX 已安装到独立扩展目录复验冷启动 Add Configuration 与 File 模板启动。文件行数表同步更新（`core/launchTemplates.ts` 56、`launchTemplates.ts` 237、`launchTemplates.test.ts` 68）。文档：[debugging-codelldb.md](debugging-codelldb.md) §2.6–§2.7、[tools/vscode/README.md](../tools/vscode/README.md)。
- ✅ MLIR 冒烟测试：`test/mlir_smoke_test.cpp`（独立 main，非 Catch2）经 `add_test` 注册单个 ctest 用例，构建链接 MLIR 头文件 + C API 静态库 `libMLIRCAPIIR.a` + `libMLIR.so` + 系统 `libLLVM-20.so`，运行通过——`mlirContextCreate` / `mlirContextDestroy` 可用，libMLIR.so 运行期依赖可解析（oracle: docs/compile.md §1/§9）。
- ✅ MLIR 生成测试：`test/mlir_gen_test.cpp`（独立 main，非 Catch2）经 `add_test` 注册单个 ctest 用例，构建链接 MLIR 头文件 + `libMLIR.so` + 系统 `libLLVM-20.so`（**MLIR C++ API**：`DialectRegistry` 注册 func/llvm 方言 → `MLIRContext`，实现全部位于 `libMLIR.so`），运行通过——手构 `$IR/module` AST（2 个 `$IR/func` + block 子节点）→ `generateIR(ctx, root, u8"test.mod")` 返回 `OwningOpRef<ModuleOp>`（**表驱动**：`irGenTable` 规则表（14 项）+ `irDispatch` 通用分派；builtin.module，body 恰 2 个 func.func，sym_name = `biu_module$init$test.mod` / `biu_module$macro$test.mod`（含 package 段的用例断言 `biu_module$init$pkg.a.b`；package 名含 `-` 等非标识符字符时该段整段 base64，如 `my-lib` → `b64$bXktbGli`），function_type = `(ptr,ptr,ptr)->ptr`；`getOps<mlir::func::FuncOp>` + `getSymName`/`getFunctionType` + `isa<LLVMPointerType>` 断言；函数体 3 个 `!llvm.ptr` 块参数 + 末尾 `func.return`；`$IR/import` / `$IR/pass` 用例断言 `biu_import` / `biu_scope_define` / `biu_scope_var_def` / `biu_get` / `biu_bytes_new` 调用数、module 级全局常量数与 `ModuleOp::verify()`）；错误路径（根非 `$IR/module` / 未知 `$IR` 子节点 / 子节点非 AST / subId 越界）抛异常（oracle: docs/compile.md §3/§9、docs/grammar/import.md §5）。
- ✅ 单元测试（import 语句）：`test/import_test.cpp`（Catch2 v3，标签 `[import]`）经 `catch_discover_tests` 注册 36 个用例，全部通过。以 `grammar_test/import/` 的示例程序为 oracle（路径经 CMake 的 `MOBIUS_SOURCE_DIR` 定位）：解析四种形式 / 多变量 / 多段名与解析负例；语义正例（`builtin` 静态公开表 24 项与真实 init 对表、`ROOT`/`LIBS` 逐前缀解析、依赖目标去重、绑定名进根 scope 与 `publics`）与负例（裸 `LIBS`/`ROOT`、模块不存在、缺 resolver、变量不存在、非公开名、名字冲突）；transform（`$IR/import` 的 seg/bind `subId`、`$IR/pass`）；MLIR 结构（`biu_import` = 段数、`biu_scope_define` = 语句数、`biu_get` 仅 var 形式、`biu_bytes_new` = 段名+变量名+绑定名、全局常量数、`verify()`）；`CompileManager` 全流程（`demo_root` 依赖 `sub_module`、`demo_libs` 经 `LIBS`、`CompileResult::mlir` 文本含被依赖 init 符号、错误传播）；**JIT 真实执行**（`convert-to-llvm` → `mlir::ExecutionEngine` → 调 `biu_module$init$<名>`，断言模块变量环境真的多出 const 绑定、值与运行期 `biu_import`/`biu_get` 恒等、`biu_set` 拒绝覆盖）（oracle: docs/grammar/import.md §3/§5/§7）。- ✅ 运行时 `biu_rt`：动态库 target 已建立（`libbiu_rt.so`，纯 C 实现、导出 C ABI）；**GC 组件已实现**——六类对象创建、三色标记-清扫回收（终结器为新三参 `BIU_FN`，args 非 NULL 空元组）、pin/unpin 构造协议、无锁队列与 mm 封装；**布局层、调用协议与类型系统已实现**——虚拟栈帧 / closure / var_desc 与函数对象布局（见 [layout.md](runtime/layout.md)）、`biu_call` 调用协议（见 [call.md](runtime/call.md)）、类型系统（函数描述对象 / class / type_spec / type_var / enum / symbol / interface / type_exp 布局与判定、类型特化、类实例化、vTable 生成，见 [type_sys.md](type_sys.md)）；**builtin 内置模块已实现**——两个标准模块入口（`biu_module$init$builtin` / `biu_module$macro$builtin`）与全部 builtin 内容对象（元类型实体 + Bool/Operator 枚举 + False/True 符号 + `builtin.Int` / `builtin.Str` / `builtin.Float` / `builtin.List` class（Operator 成员符号仅存于枚举符号表），填充 27 个模块变量 closure，见 [builtin.md](builtin.md) §3/§5）；**大整数组件已实现（表示 + 构造 + 全部数值运算符）**——`builtin.Int` 的 `$impl` 载荷、构造原语、`biu_new` 零值预填充、mpn 算术与 `__op_table` 14 个原生实现，已接入 libgmp（见 [bigint.md](runtime/bigint.md)），总览见 [runtime.md](runtime/runtime.md) 与 [gc.md](runtime/gc.md)。
- ✅ 可执行文件生成：`biu build` 执行入口解析 → 输出路径（当前目录 stem / package 名 / 目录名 / `-o`）→ `CompileManager` 的 `emit`（完成前端 + MLIR）→ `link`（依赖收集、MLIR→LLVM→PIC 对象、启动 `main`、`cc` 动态链接 `libbiu_rt.so` + rpath、原子替换）；产物可直接运行，入口未捕获异常退出 1；`--lib` 动态库输出延期（[cli.md](cli.md) §3、[compile.md](compile.md) §7/§8）。
- ◑ 语义分析：**部分实现**——`biu build` 在解析成功后先调用 `CompileContext::semanticCheck(AST&)`（独立方法，返回 import 目标列表（`builtin/import*` 登记），见 [compile.md](compile.md) §5/§6.1），再执行 transform 管线 `CompileContext::runTransforms`（[compile.md](compile.md) §5）：`macro.hpp` `initMacrosStmt` 在 `transforms` 表注册三条内置 macro 语句规则的语义检查回调（linkParents、macro 语句文件根 block 归属检查——祖父 rule 须为 `builtin/moduleRoot`（`parseTopLevel` 返回的包装根，见 [compile.md](compile.md) §2）；**不再登记**——宏注册操作编译进模块 macro 入口函数（`biu_module$macro$*`），运行期经宏入口 `args` 的 `biu_native`（指向编译器上下文）访问（[layout.md](runtime/layout.md) §6.2））；包名段合法性由解析层覆盖，语义层不再校验）；语义层的名字解析 / 类别绑定（`+` 的继承扩展、None / qualified_name 类别绑定）未实现；**SyntaxConvert 阶段已挂载**（构造时先注册 `builtin/moduleRoot` 转换规则（最先注册、应用逆序最后执行，把根 rule 改为 `$IR/module`）、再注册 `builtin/commonBlock` 转换规则（把 moduleRoot 子0/子1 两个顶层 commonBlock 包装为两个 `$IR/func`），三条内置 macro 语句规则把自身转换为 `$IR/macro_*` 节点按源码顺序追加到 moduleRoot 子1 并返回空数组，见 [compile.md](compile.md) §3/§5/§6.2）；**AST→MLIR 降级已实现并接入 `compile()`**（`generateIR`，mlir_gen.hpp，**MLIR C++ API**：输入 `MLIRContext&`、返回 `OwningOpRef<ModuleOp>`；`$IR/module` → builtin.module、`$IR/func` → func.func（BIU_FN 签名）、`$IR/macro_*` 运行期注册语义与 func body 降级属后续轮次，见 [compile.md](compile.md) §3/§9）；MLIR 构建接线已完成（冒烟测试 `mlir_smoke_test` 与生成测试 `mlir_gen_test` 通过，见 [compile.md](compile.md) §1/§9）。

- ✅ **变量定义与初始化语句 `let` / `const`**（[grammar/var.md](grammar/var.md)）：两种形式
  `let 名 ( : 约束 )? ( = 初始化 )?` 与 `const 名 ( : 约束 )? = 初始化`（`const` 必须初始化，
  且**只在本次初始化中可写**）。四层语义：① `const` 只读——值槽打 `FIELD_TAG_CONST`，
  `biu_set` 一律拒绝（赋值语句落地时自然生效）；② 变量名在**当前控制流级词法作用域**
  内不重复——该作用域**只在编译期存在、运行期无实体**，可嵌套（内可见外、外不可见内，
  与 C++ if-block 一致），其变量统一由函数级帧承载，故槽号是**函数级**序数；
  ③ **类型约束必写**（`(1, 1)`）：源码不允许省略，`let x = 1` 在解析期即失败；不约束须显式
  写 `Any`，它作为普通表达式求值。「无约束 = Any」只剩 **`$IR` 兜底**（宿主手写不带
  `$IR/var_type` 的 `$IR/var_def` 时生成代码填 `builtin.Any`，**不改写 `NULL` 的含义**——
  `NULL` 在 var_desc 类型槽里恒为 `builtin.None`）；④ `let` 缺初始化时值 = `builtin.None`。
  编译期在 VarRegister 阶段用**无状态扫描**（比较父 block 中先前的兄弟语句）做同块查重，
  文件根 block 的语句还与**模块根 scope**（`importState.rootScope`，与 import 绑定共用）
  双向查重；SyntaxConvert 生成 `$IR/var_def` + 载荷节点 `$IR/var_name` / `$IR/var_type` /
  `$IR/var_init`（省略的部分**不伪造空节点**）。**存放位置按词法层二分**：模块级（文件根
  block）→ 模块 closure（`biu_scope_var_def`，**init 返回后仍存活**、不占帧槽；槽号由
  `irBindModuleScope` 预扫描与 module init 预分配后优先填空槽的写入序对齐），嵌套 block 内 → 栈帧（`biu_var_def` +
  `biu_frame_var_value`）。帧容量 = `求值栈峰值 + 变量数`（模块作用域 block 的变量数为 0），
  两段以 `frameVarBase` 分界（暂存槽放裸值、变量槽放 var_desc）。**`var_desc` 结构定型**：
  恒 3 槽（`BIU_VAR_NAME_FIELD` / `BIU_VAR_TYPE_FIELD` / `BIU_VAR_VALUE_FIELD`），尺寸由
  `biu_var_create(state, pin)` 的签名保证。**非导出变量同样分配**：`publics` 只是可见性
  登记表，与分配无关。留空：嵌套 block 的控制流代码生成、模块级变量导出、
  函数级 closure 变量 / 变量捕获、常量折叠、编译期静态类型推导。
- ✅ **block-category 转换（`commonBlock` 的 `BlockCategory` 阶段）**（[compile.md](compile.md) §5.3）：每条注册在 `commonBlock` 的语句带四个分组属性 `StmtAttr`（`category` / `head` / `next` / `tail`，见 [grammar/parser.md](grammar/parser.md) §5；构造签名不变，默认 `0 / true / true / false`）。阶段回调把**连续的同号分组语句**打包成子 block（合并优先、分组 block 以 `subId = 分组编号` 标记→重复驱动幂等、无分组时恒等不动树），并校验组内 `head` / `next` / `tail` 三条约束（违例 → 带源码位置的编译错误）。复用既有 `builtin/commonBlock` 的 `TransformRule`（一个 `RuleKey` 只能有一条规则，同键第二条在节点驱动阶段永不触发），改写后 `linkParentsRec` 重链子树。当前全部内置语句 `category = 0` → 真实源码上恒等；首个非 0 分组语句出现时需同步扩展「只认直接父/直接子语句」的消费方（`macro` 语义检查、`varRegister`、`irBindModuleScope`、`irDispatch`）。测试 `[BlockCategory]`（11 用例）。
- ✅ **条件控制语句 `if` / `elif` / `else`**（[grammar/if.md](grammar/if.md)）：三条 category 2 的语句规则（`builtin/ifStmt` / `elifStmt` / `elseStmt`，`subBlock` = `commonBlock` 自递归 → 可任意嵌套），属性 `head` / `next` / `tail` 让 BlockCategory 阶段把 `if-elif-else` 打包成一条链（连续两个 `if` 各自成组），再由 `builtin/commonBlock` 的 SyntaxConvert 组装成 `$IR/if`（`$IR/if_branch` / `if_cond` / `if_body`）。代码生成 = **语句级 CFG（`cf.cond_br`）**：条件经 `biu_bool_test` 严格真值化（**非 Bool → 运行时报错**且不进任何分支），命中一支后其余分支在上层 `else` 区内层 → 天然跳出；分支体 `moduleScope = false`（体内 `let` 落本函数栈帧、体内可见 / 体外不可见），帧容量递归规划。**条件表达式 = commonExp 去掉 `Range`**（`:` 归语句块，要写 Range 需加括号 `if (a:b):`）。测试 `[control]`（16 用例）/ `[ExpLowering][if]`（10 用例）/ 示例 `grammar_test/control/demo_if.biu`。
- ✅ **循环 / 块区域控制语句**（[grammar/loop.md](grammar/loop.md)）：六条语句规则——`whileStmt` / `forStmt` / `blockStmt`（category 3，`subBlock` = `commonBlock` 自递归）、`labelStmt`（`~> 名`，category 3 但 `next = tailable = false`）、`breakStmt` / `continueStmt`（category 0，标签名可选）。BlockCategory 把 `[label?, loop]` 打包成一组，`builtin/commonBlock` 的 SyntaxConvert 按 `subId` 分派（2 → `$IR/if`、3 → `$IR/loop`）。代码生成 = **语句级 CFG**：while 先校验条件、for 走迭代协议（`biu_iter_new` 进入前调一次 → 每轮 `done()` 判结束、`next()` 取元素写迭代变量；迭代变量是语句体作用域内的栈帧局部变量）、block 等价 `do … while(0)`；`break` / `continue` 由每函数独立的循环栈解析（无名 → 最内层；有名 → 由内向外第一个同名；`continue` 指向 block → 编译错误）。新增 `StmtAttr.tailable`（第 5 个分组属性，默认 true）。测试 `test/loop_test.cpp`（`[loop]`，15 用例）、`[ExpLowering][loop]`（19 用例）、`[BlockCategory]`（`tailable` 末条校验）；示例 `grammar_test/control/demo_while.biu` / `demo_block.biu`。
- ✅ **函数定义语句与闭包捕获**（[grammar/def.md](grammar/def.md)）：三条辅助结构 `argItem`（**约束必写**，值参数与类型特化参数共用）/ `typeArgList` / `argList` + 语句规则 `builtin/defStmt`（`Keyword("def") + Identifier + typeArgList? + argList + "->" + condExp`，`subBlock` = `commonBlock` 自递归 → 缩进体即函数体），属性 `category 1 / head / next / tail / tailable` 全 true → **每条 `def` 自成一组**，分组出口 `irMakeDefFromGroup` 展平为 `$IR/def`。函数名是 **const 变量**（模块根 → 模块 closure，嵌套 block → 栈帧，被内层捕获 → 本函数 closure）。函数体生成**顶层 `llvm.func`**（MLIR 不允许嵌套 `func.func`，且每个函数需自己的栈帧与 CFG 块），定义点装配参数表 / 返回约束 / `biu_native` / **定义处 closure** 后 `biu_func_new`；参数默认值生成 thunk `llvm.func`，由 `biu_call` 以 `factory(ctx, callee, emptyTuple)` 调用（thunk 因此也能捕获外层变量）。运行期新增 §13 五原语（`biu_native_new` / `biu_func_new` / `biu_arg_at` / `biu_func_param` / `biu_closure_var_def`）并让 `biu_callee_closure` 认识函数对象（读描述对象 `body[BIU_FUNC_CLOSURE_FIELD]`，NULL 合法）。**闭包捕获**：`closure.hpp` 的 `irClosurePlanOf` 按块作用域栈分析，closure 槽号按声明出现顺序分配；**层模型**为「只有拥有被捕获变量的函数才压层」，定义点按同一判据取 closure、跳过无 closure 的层 → 编译期层栈与运行期链逐层对齐（删除旧的 `--hops` 修正）；**模块作用域不是可捕获层**（`bodyIsOuterScope`，模块 closure 是链根）。被捕获声明用 `biu_closure_var_def` 写 closure 槽、不占帧槽。测试 `test/def_test.cpp`（`[def]`，26 用例：文法 / 语义 / `$IR` / MLIR 结构与 JIT 端到端，含嵌套闭包读、写外层局部、跨帧存活、模块级访问、后置模块绑定可见性、builtin 后置 import 与初始化前读取报错、默认值 thunk 捕获、捕获 const 的写拒绝）、`test/closure_test.cpp`（`[closure]`，24 用例；含 `return` 取值表达式捕获）、`test/func_test.cpp`（`[func]`，10 用例）；示例 `grammar_test/def/`。
- ✅ **enum 定义语句与 `enumBlock` 专用块**（[grammar/enum.md](grammar/enum.md)）：三条内置块/语句条目 `macro block enumBlock` / `macro stmt enumItem None Identifier()` / `macro block enumBlock + enumItem`，以及 `macro stmt enumStmt enumBlock Keyword("enum") + Identifier()`（根节点是两者**序列组合**的 `SeqNode`，第三栏 = 缩进子块）。**`enumBlock` 是第二个内置 block**（`blocks[0]` 恒为解析入口 `commonBlock`）：只装配 `enumItem`、**不配置**默认 expression 规则 → 「enum 的 block 中仅能定义枚举项」由 `BlockRule::parse` **自动**保证（非枚举项一律 `block parse failed.`）。属性 `{category=1, head, next, tail, tailable}` 全 true → 与 `defStmt` 同组号但**每条 enum 自成一组**，分组出口按**唯一子节点的规则**分派（`irMakeEnumFromGroup` 展平为 `$IR/enum` + `$IR/enum_name` + N × `$IR/enum_item`）。语义 = 在当前词法上下文**创建一个类型对象**并绑定为 **`const`** 变量（模块根 → 模块 closure，嵌套 block → 栈帧，被内层捕获 → 本函数 closure；赋值经既有 assign 通路报错）；名字唯一性在 **SemanticCheck**（同 `def` 的理由：分组先于 VarRegister），枚举项须唯一。代码生成 `irGenerateEnum`（3 个固定槽：名 / 符号名表 / 复用的项名，故 `irEnumPeak` 恒为 3）+ 新原语 **`biu_enum_new`**（`ops.h` §14）产出与 `builtin.Bool` / `builtin.Operator` **逐字段同构**的对象：用户 enum 与 `builtin.Enum` 是**实例 ↔ 元类型**关系，判定全走既有规则（`biu_type_is_type` 步骤 5b 与第 10 条），**`type_sys.*` 零改动**、**仅新增 1 个导出符号**。**非目标**：枚举项访问语法 `E.A`（`builtin.Enum` 成员索引只有 `__name` / `__symbols`）、枚举项显式取值、枚举方法 / 运算符重载、类型特化参数、`switch` / 模式匹配、**源码层空 enum 体**。
- ✅ **返回语句 `returnStmt`**（[grammar/return.md](grammar/return.md)）：语句规则 `builtin/returnStmt`（`macro stmt returnStmt None Keyword("return") + (refExp | commonExp)(0, 1)`，`category = 0` → **不参与分组**、无可选子块），`$IR/return` 直接带 **0 或 1** 个表达式子节点（裸 `return` 不伪造空节点）。位置限制：**只允许在 `def` 函数体内**（语义检查沿父链找 `builtin/defStmt`；模块入口的契约是返回 module 对象）。代码生成 = **就地** `biu_frame_leave` + `llvm.return`（`%caller` 是块支配的 SSA 值 → 无需出口块；求值槽不弹、帧随即销毁；`llvm.return` 之后的死代码按「无前驱」剪除），落空路径（无 `return`、走到函数体末）保持返回 `builtin.None`。**返回值约束校验上收到调用协议**（[call.md](runtime/call.md) §4.2.1 步骤 9）：`biu_call_impl` 在调用实现之后先经 `biu_resolve_param_constraint_envs` **消解**返回约束（函数自身 / 外层类特化环境，与参数约束逐字同款）、再 `biu_obj_is_type` **判定**，不满足 → 置错且结果为 `None`；**无任何特例**（`None` 能否通过完全由既有判定规则决定），**只置不清**（预先已置错时不校验、不清除）。宿主 / 内建可调用描述对象补齐 `body[4]` 返回约束（`builtin.Int.__prefill` 的 NULL = 严格 `None`，与其成功路径恒返回 `None` 一致）。**非目标**：模块级 `return`、同一函数声明的类型参数默认表达式 / 类型参数自身约束引用该声明自己的类型参数、`return` 表达式化 / 多返回值 / 尾调用优化 / 不可达代码诊断。测试 `[return]`（`return_test.cpp` 文法 / `$IR` / 位置 / MLIR 结构 + `def_test.cpp` 的 JIT 行为）+ `[call]` 返回约束用例（含特化消解）+ `[BlockCategory]`；示例 `grammar_test/return/`。
- ✅ **迭代协议**（[grammar/iter.md](grammar/iter.md)）：两个 builtin 接口对象 `builtin.Iterable`（成员 `iter` → `builtin.Iterator`）与 `builtin.Iterator`（成员 `next` → `Any`、`done` → `Bool`），导出下标 16 / 17（尾部追加，既有 0..15 不变，`BIU_BUILTIN_COUNT` 16 → 18）。运行期三原语 `biu_iter_new` / `biu_iter_done` / `biu_iter_next`（`ops.h` §12）：接口判定走两级（实例成员值 ↔ 约束；类成员索引表约束 ↔ 接口约束——方法成员的约束槽是返回值类型）；不复制函数对象、不改写 self 槽（self 在初始化时填充、调用只读 → 原语直接调成员本人）；`done` 严格真值化，`it == NULL` 直接判「已结束」（避免取迭代器失败后死循环）。测试 `[iter]`（11 用例）+ `[ExpLowering][loop]` 的 mock 迭代器端到端。
- ✅ **赋值语句 `assignStmt`**（[grammar/assign.md](grammar/assign.md)）：语句规则 `builtin/assignStmt`（`macro stmt assignStmt None commonExp + Symbol("=") + commonExp`，注册于 vars 之后、imports 之前 → 逆序匹配时先于 `expression-stmt`，`a == b` 仍归表达式语句），`$IR/assign` 直接带两个表达式子节点。代码生成按**目标最终形态**分三条通路：`Var` → 编译期 `LexicalScope` 解析出位置后按槽号写（`biu_frame_var_set` / `biu_closure_var_set`），`const` 变量与 builtin 导出变量 → **编译期报错**；`Member` → `biu_set`（代码生成首次发射它）；其它 → 目标按 keep-ref 求值（`Ref` / `FuncCall`）后 `biu_ref_assign` 调 setter（目标不是 ref / setter 无效 → **运行期报错**）。写变量前先查 `FIELD_TAG_CONST` 与类型约束，失败**不写**；`biu_set` 的 module 分支本轮补齐同款约束校验。运行期原语见 `ops.h` §11。留空：复合赋值、链式赋值、赋值表达式化、成员级编译期 const 检查。
- ✅ **词法作用域与编译期变量位置分配**（[grammar/exp.md](grammar/exp.md) §9.8）：`Var` 从「运行期按名查 `biu_get`」改为**编译期解析 + 运行期按槽号直取**。查找顺序：当前帧变量区 → 当前 closure → 沿父链逐层上行 → **builtin 导出变量（默认可见，无需 `import`）** → 编译错误。`LexicalScope`（`src/biuc/scope.hpp`，纯数据 + 纯函数、零 MLIR 依赖）在 `generateIR` 阶段建表：模块作用域 = 一层 closure，按生成顺序绑定 `ambientVars`（宿主预置）与每个 `$IR/import` / `$IR/var_def` / 定义名——module init 入口先以 `biu_scope_reserve` 预分配，运行期优先填空槽；写入顺序与预扫描**逐项一致**（同一棵树、同一遍历顺序、同一个取名字 helper）。运行期按位置直取：`biu_frame_read(frame, frameVarBase+i)`（帧局部变量）/ `biu_callee_closure` + `biu_closure_parent`×depth + `biu_closure_var_at(i)`（作用域变量）/ `biu_builtin_var_at(i)`（builtin 变量，下标 = `BIU_BUILTIN_*` 编译期常量）。closure 升级为**作用域链**：`value[0]` = 父 closure（NULL = 链根）、`value[1..]` = var_desc（`BIU_CLOSURE_VAR_BASE = 1`）；任意函数内 `callee.__closure` 就是上层作用域，函数自身的 closure 由 `biu_frame_open_closure` 在**编译期判定需要时**于入口按需创建（父 = `callee.__closure`）。builtin 的 16 个导出变量下标契约由 `src/biu_rt/builtin_var_enum.h` 唯一定义（`static_assert(BIU_BUILTIN_COUNT == 16)`）。`Var` 生成代码里不再出现名字字符串、不再调 `biu_get`（`Member` 的 `a.b` 仍是成员访问，走 `biu_get`）。`VarBinding` 另带 `isConst`（`const` 定义与 import 绑定为真、builtin 导出恒真），供赋值语句做编译期左值检查（[grammar/assign.md](grammar/assign.md) §3.1）。留空：嵌套 block 的控制流代码生成（帧局部变量与函数级 closure 变量因此恒为 0）、嵌套函数与闭包捕获。

---

## 7. 已知问题与注意事项

> 未处理 / 留空事项总表见 [roadmap.md](roadmap.md)；各文档对应章节交叉引用。

1. **MLIR 接线依赖本机安装布局**：本机 MLIR 20.1.8 装于 `/usr/lib/llvm-20`，但该安装缺少 LLVM 20 的 cmake 配置（`MLIRConfig.cmake` 内部执行 `find_package(LLVM 20.1.8 EXACT REQUIRED CONFIG)` 必然失败），因此不走 `find_package(MLIR)`，改按 `MLIR_ROOT` 缓存变量直接定位——`find_path` 找头文件、`find_library` 找 `libMLIR.so`（**MLIR C++ API 实现全部位于其中**，`mlir_gen_test` 生成测试直接链接）/ C API 静态库 `libMLIRCAPIIR.a`（`mlir-c/` 的 C API 符号所在，仅冒烟测试 `mlir_smoke_test` 链接）/ 系统 `libLLVM-20.so`（C API 静态库引用 LLVM 符号，须直链）；`MLIR_ROOT` 可在配置时覆盖；冒烟测试 `mlir_smoke_test` 与生成测试 `mlir_gen_test` 验证头文件可用、库可链接可加载（见 [compile.md](compile.md) §1/§9）。
2. **`demo.biu` 仅为示例源码**：`demo.biu` 保留为示例源码（宏文法示例，`test/macro_test.cpp` 内嵌同文本）；编译入口由 `biu build <module>` 参数指定（[cli.md](cli.md) §3），不再硬编码路径。
3. **拼写错误**：`VERISON_STRING`（`config.h.in`）为历史拼写错误（当前未被源码引用，改名无破坏性）；`expression-stmt`（`compile.hpp` 的 `CompileContext` 构造注册）已修正为正确拼写。
4. **`runeCount` 为字节级近似**：多字节 UTF-8 字符只按"非 0x80 开头字节"计数，非真正码点数；对缩进/列号统计在多字节场景下可能偏差。
5. **module/package 系统限制**：`package.yaml` 由 libyaml-cpp 解析但仅读取 `name` 字段（其余忽略）；同名文件/目录并存时仅文件格式合法，目录格式子树整体不可解析（严格，file-wins）；依赖库根仅**直接子目录**视为 package（嵌套 package 不递归、不检测）；重名 package 属定义错误（行为取排序首个）；**ModuleResolver 无关键字列表**（段校验仅 `IdentifierRE` 全匹配，关键字不构成限制；tokenizer 关键字词表保留，详见 module.md §1/§6）。 **运行期模块名已含 package 首段**（规范名 = `package.name + "." + parts…`，三处一致：`body[0]` / 入口符号 mangle / `moduleCache` 路径）→ 跨 package 同名 module 不再共享缓存条目与符号名（[module.md](module.md) §5.4、[runtime/call.md](runtime/call.md) §3.1）；`builtin` 仍为无 package 段的全局名（保留名，与名为 `builtin` 的 package 冲突）；`moduleCache` 的层重建仍是 O(n²)（模块变量数小，暂可接受）。
6. **GLOB 拾取新源文件需重新 configure**：`CMakeLists.txt` 用 `file(GLOB_RECURSE ...)` 收集 `src/biuc/*.cpp` 与 `test/*.cpp`，新增文件不触发自动重配，需 `cmake -S . -B build` 后再构建。
7. **头文件守卫一律用 `#ifndef`（不用 `#pragma once`）**：命名规则 = 路径前缀 + 文件名 + 扩展名，全大写、`_` 分隔——`src/biuc/**/*.hpp` → `BIUC_[子目录_]名_HPP`（如 `BIUC_UTILS_REGEXP_HPP`）、`src/biu_rt/**/*.h` → `BIU_RT_[子目录_]名_H`（如 `BIU_RT_GC_GC_H`）、`src/config.h.in` → `MOBIUS_CONFIG_H`；正文首行 `#ifndef X` / 次行 `#define X`，文件末尾 `#endif // X`。唯一例外是第三方 vendored 头 `src/biu_rt/murmur/MurmurHash3.h`（保留上游 `_MURMURHASH3_H_`）。
8. **运行时留空项**：类型检查已实现（`biu_obj_is_type` / `biu_type_is_type`，带 ctx，见 [type_sys.md](type_sys.md) §16.1；NULL = builtin.None 严格、无约束用 Any）；**builtin 模块的两个标准入口与全部 builtin 内容对象已实现**（`biu_module$init$builtin` / `biu_module$macro$builtin`，构造元类型实体 + Bool/Operator 枚举 + False/True 符号 + `builtin.Int` / `builtin.Str` / `builtin.Float` / `builtin.List` class 并填充 27 个模块变量 closure，见 [builtin.md](builtin.md) §3/§5；Operator 成员符号仅存于枚举符号表、不进 closure；None 保持 C NULL，`ctx->builtins` 锚点迁移已完成（init 填充 module 对象）；`builtin.Int` 的表示、构造与全部数值运算符见 [bigint.md](runtime/bigint.md)；`builtin.Str` 见 [string.md](runtime/string.md)；Int 的 `__op_table` 14 个原生项 + Convert→Float 由 builtin init 装配，十进制**输出**仍留空；Float 见 [float.md](runtime/float.md)；**比较协议求值已实现**——六个比较符经 ops 的 `biu_compare` 分派 `Compare` 并由 `builtin.Int` 结果的符号推导 `builtin.Bool.True`/`False`（`src/biu_rt/ops.h` §6、[runtime.md](runtime/runtime.md) §2），两个 Int 可直接比较）；**类型特化的函数描述对象已支持**（extendType 分派 + 参数约束惰性消解，见 [call.md](runtime/call.md) §6）；泛型函数描述对象未特化直接调用报错（须先经 `biu_type_spec`）；可变参数（位置可变参数 → 列表对象、命名可变参数 → 字典对象）功能留空，可变参数在参数描述对象中的表示未定义（见 [call.md](runtime/call.md) §6 与 [type_sys.md](type_sys.md) §16.3）；**vTable 全局缓存已接线**（`runtime_ctx.vtableCache` = pin=true 的 `biu_hash_map`，`biu_runtime_ctx_init` 初始化时立即分配；键 = fromType+toType 指针拼接 `biu_bytes`；`biu_vtable_get` 命中恒等 / 未命中缓存 / 无效对不缓存 / 缓存 NULL 降级）+ **vTable 引用计数已接线**（头部后计数槽 refcount：bit31 cache-managed 标志 + 低 31 位计数；`createGCIface` retain、`releaseGCItem` IFACE 分支 release + rc 归 0 移除条目，见 [type_sys.md](type_sys.md) §9.4）；`ctx->builtins` = builtin module 对象（init 填充；Union / Intersection 锚点变量待定义，type_exp 分支保守，见 [builtin.md](builtin.md) §4）；`runtime_ctx.error` 已删除；`runtime_ctx.exception` 是唯一异常/错误载体（旧错误在错误点写通用 Exception），`exceptionTrace` 提供 raise 站点 trace，`exceptionRoot` 是内部 GC 根（[runtime/exception.md](runtime/exception.md)）；异常为粘性状态，ops 入口不再清空；以上留空项统一收录于 [roadmap.md](roadmap.md)。
9. **表达式求值 lowering 的已知限制**（[exp.md](grammar/exp.md) §9.7）：36 个 commonExp 节点已实现 34 个，仍留空的 `Await` / `Range` 在**编译期**报错（异步协议 / `builtin.Range` 未定义）；**多下标访问**（`a[i, j]`）语义未定义，只支持单下标；**`TypeSpec` 具名类型实参**（`x{T = 2}`）编译期报错（`biu_type_spec` 无 kwargs 入口）；**`and`/`or` 已短路**（生成显式 CFG 分支，失败检查可在分支内直接跳到函数级异常目标）；**异常传播**由 try/except/finally 接管（`ctx->exception` 为单一载体，异常为粘性状态）；**大整数字面量**（超出 i64）走 `biu_int_from_decimal`，但十进制**输出**仍留空；`builtin.Int` 的 `__op_table` 已装配 14 项 → `1 + 2` / `1 < 2` 等真实 Int 分派可用（JIT 端到端由 `ExpLowering.JitIntArithmetic` 覆盖）；运算符符号已按枚举位置直取（`biu_op_symbol_at`，符号表缓存在 `ctx->operatorSymbols`）；文法层 VarLike 节点（`(...)` / `{... -> ...}`）没有 `rule`/`subId`，转 `$IR` 时按首 token 规整（`normalizeCommonExpVarLike`）。

---

## 8. 构建与运行

依赖：PCRE2 开发包（`libpcre2-dev`，pcre2-8）、yaml-cpp 开发包（`libyaml-cpp-dev`，v0.7，`find_package(yaml-cpp)` 链接 `yaml-cpp`）、mimalloc 开发包（`libmimalloc-dev`，GC 堆分配，链接 `mimalloc`）、MLIR 20.1.8（`/usr/lib/llvm-20`，编译器中间语言，`MLIR_ROOT` 可配置，见 [compile.md](compile.md) §1）、argparse（v3.1，装于 `/usr/local`，`find_package(argparse)` 链接 `argparse::argparse`，CLI 参数解析，见 [cli.md](cli.md) §1）、Catch2（v3，装于 `/usr/local`，`find_package(Catch2)`）、CMake ≥ 3.30、Ninja、GCC 13。`biu_rt` 另链接 `atomic`（16 字节 CAS 回退）并依赖 pthread（`cnd_*` 线程原语），均随系统自带。

安装（`cmake --install`）、`DESTDIR` 暂存、安装布局与 Debian 包生成见 [packaging.md](packaging.md)；在构建目录运行 `cpack -G DEB` 可生成 `mobius_<version>_amd64.deb`。

```bash
# 配置 + 构建（生成可执行文件 build/biu、运行时动态库 build/libbiu_rt.so 与单元测试程序 build/unit_test）
cmake -S . -B build -G Ninja
cmake --build build

# 运行单元测试（**默认并行**：test 目标带 --parallel，并发度 = 处理器数）
# 覆盖 unit_test 内的 tokenizer、parser 引擎、宏文法、module/package 解析、queue、GC、布局层、调用协议、类型系统、builtin、builtin.Int 大整数、保序 hash 表、编译上下文、CompileManager、module 缓存、ops 通用操作（含比较协议求值、scope 定义原语、builtin canonical 锚点与缓存索引）、import 语句（解析 / 语义 / `$IR` / MLIR / JIT 执行）、ref 表达式组件 / 赋值语句 / block-category 转换 / 条件控制语句 / 循环与块区域控制语句 / 迭代协议、语义高亮 token 收集、构建调试行表、运行时调试检查（含预分配模块 closure、实例成员读取与成员值指针、通用值树）、LSP 与 CLI 全部 988 个用例，外加独立注册的 MLIR 冒烟测试 mlir_smoke_test、$IR→MLIR 生成测试 mlir_gen_test、LLDB 插件测试 lldb_plugin_test 与 Mobius VSCode 调试 UI 测试 vscode_debug_ui_test，ctest 合计 992
ninja -C build test
# 等价显式写法（裸 ctest 不会自动并行：CMake 没有构建文件级的默认并发度开关）
ctest --test-dir build --parallel --output-on-failure
# 或一次性给裸 ctest 设定并发度（ctest 读该环境变量；空值/0 语义见 ctest(1)）
export CTEST_PARALLEL_LEVEL=$(nproc)

# CLI 用法（docs/cli.md）：帮助 / 版本 / 初始化 package / 编译入口 module / 格式化
./build/biu --help
./build/biu --version
./build/biu pkg init vec          # 在当前目录创建 package.yaml（name: vec）
./build/biu build demo.biu        # 编译入口 module，输出当前目录 demo 可执行文件（.biu_cache 缓存 + clean/emit/link）
./build/biu build lib/vec -o vec
./build/biu fmt demo.biu          # 原地格式化
./build/biu fmt . --check          # 检查格式化差异
./build/biu run demo.biu           # 即时 JIT 执行
```

预期输出：`--help` / `--version` 打印用法 / `0.1.0`（退出码 0）；`pkg init vec` 打印 `已初始化 package 'vec'（package.yaml）` 并创建 `package.yaml`；`build demo.biu` 打印 `已生成：<cwd>/demo`（退出码 0）；错误场景（`package.yaml` 已存在、入口缺失、语法错误等）打印 `biu: <原因>` 到 stderr 并以退出码 1 结束（详见 [cli.md](cli.md) §4/§5）。

### 8.1 测试为什么能并行、以及默认并行度从哪来

- **粒度天然对齐**：`catch_discover_tests(unit_test)` 把 988 个 Catch2 用例**逐个**注册为 ctest 用例（外加 `mlir_smoke_test` / `mlir_gen_test` / `lldb_plugin_test` / `vscode_debug_ui_test` 四个 `add_test`，合计 992），每个 ctest 用例是**独立进程**——所以 ctest 的 `--parallel` 是进程级真并行；反过来 `./build/unit_test` 单进程整跑（约 260 s）不受影响，仍是一次跑完全部断言。
- **默认并行度的来源**：`CMakeLists.txt` 里 `set(CMAKE_CTEST_ARGUMENTS --parallel --output-on-failure)`（CMake ≥ 3.17 的变量，会附加到生成的 `test` / `RUN_TESTS` 目标）→ `ninja test`、`cmake --build build --target test`、IDE 的 Run Tests 默认并行。`--parallel` **省略数量**时并发度 = 处理器数（ctest ≥ 3.29 语义），因此核数不写死、换机器自动适配；`--output-on-failure` 让并行下只在失败时打印该用例输出。
- **裸 `ctest` 的限制**：CMake **没有**构建文件级的默认并发度开关（`include(CTest)` 只定义 `BUILD_TESTING`，`CTestTestfile.cmake` 不含并发信息），所以 `ctest --test-dir build` 仍是串行；要并行只能显式 `--parallel`/`-j` 或设环境变量 `CTEST_PARALLEL_LEVEL`（ctest 的文档语义：空值 = 处理器数、`0` = 无上限）。这也是上面命令块给出三种写法的原因。
- **并行安全**：测试夹具的临时目录统一走 `test/temp_dir_util.hpp` 的 `biuc::uniqueTempDir()`（`<前缀>-<pid>-<序号>`）——并行时不同用例是不同进程，只用进程内计数器会撞名并互相 `remove_all`。
- **实测（本仓库开发机：12 逻辑核 / i7-9750H；当时 575 个用例，用例数增加后绝对值会变化）**：串行 `ctest --test-dir build` = **232.3 s**；`ninja test`（默认并行，`--parallel` = 12）= **27.2 s**，约 **11.5×**。并行峰值内存 = 并发度 × 单进程 RSS（unit_test 链接 MLIR，量级几百 MB）→ 内存紧张的机器用 `ctest --parallel 4` 这类写法限流。

---

## 9. 附录：代码规模统计

| 文件 | 约行数 |
|---|---|
| `src/biuc/compile.hpp` | 660 |
| `src/biuc/tokenizer.hpp` | 481 |
| `src/biuc/parser.hpp` | 455 |
| `src/biuc/parser.cpp` | 287 |
| `src/biuc/macro.hpp` | 213 |
| `src/biuc/exp.hpp` | 575 |
| `src/biuc/ref.hpp` | 111 |
| `src/biuc/var.hpp` | 321 |
| `src/biuc/assign.hpp` | 139 |
| `src/biuc/scope.hpp` | 259 |
| `src/biuc/highlight_tokens.hpp` | 122 |
| `src/biuc/highlight_tokens.cpp` | 101 |
| `src/biuc/mlir_gen.hpp` | 3283 |
| `src/biuc/mlir_util.hpp` | 764 |
| `src/biuc/debug_metadata.hpp` | 249 |
| `src/biuc/exception.hpp` | 472 |
| `src/biuc/mlir_exp.hpp` | 1952 |
| `src/biuc/transform.hpp` | 55 |
| `src/biuc/block_category.hpp` | 225 |
| `src/biuc/control.hpp` | 386 |
| `src/biuc/def.hpp` | 700 |
| `src/biuc/closure.hpp` | 490 |
| `src/biuc/return.hpp` | 189 |
| `src/biuc/enum.hpp` | 391 |
| `src/biuc/interface.hpp` | 625 |
| `src/biuc/class.hpp` | 743 |
| `src/biuc/decorator.hpp` | 258 |
| `src/biuc/loop.hpp` | 579 |
| `src/biuc/package.cpp` | 176 |
| `src/biuc/package.hpp` | 62 |
| `src/biuc/compile_manager.hpp` | 238 |
| `src/biuc/compile_manager.cpp` | 525 |
| `src/biuc/import.hpp` | 688 |
| `src/biuc/utils/regexp.hpp` | 93 |
| `src/biuc/main.cpp` | 11 |
| `src/biuc/cli.hpp` | 47 |
| `src/biuc/cli.cpp` | 568 |
| `src/biuc/entry_resolution.cpp` | 69 |
| `src/biuc/entry_resolution.hpp` | 37 |
| `src/biuc/lsp_server.cpp` | 494 |
| `src/biuc/lsp_server.hpp` | 11 |
| `src/biuc/lsp_support.cpp` | 248 |
| `src/biuc/lsp_support.hpp` | 50 |
| `src/biuc/format.hpp` | 14 |
| `src/biuc/format.cpp` | 301 |
| `src/biuc/native_backend.hpp` | 30 |
| `src/biuc/jit_backend.hpp` | 22 |
| `src/biuc/jit_backend.cpp` | 173 |
| `src/biuc/native_backend.cpp` | 355 |
| `src/biu_rt/runtime.c` | 15 |
| `src/biu_rt/runtime.h` | 139 |
| `src/biu_rt/startup.h` | 10 |
| `src/biu_rt/startup.c` | 120 |
| `src/biu_rt/debug.h` | 115 |
| `src/biu_rt/debug.c` | 1866 |
| `src/biu_rt/layout.c` | 45 |
| `src/biu_rt/layout.h` | 104 |
| `src/biu_rt/call.c` | 316 |
| `src/biu_rt/call.h` | 96 |
| `src/biu_rt/op_enum.h` | 118 |
| `src/biu_rt/builtin_var_enum.h` | 142 |
| `src/biu_rt/type_sys.c` | 2572 |
| `src/biu_rt/type_sys.h` | 380 |
| `src/biu_rt/builtin.c` | 567 |
| `src/biu_rt/str.h` | 90 |
| `src/biu_rt/str.c` | 936 |
| `src/biu_rt/flt.h` | 71 |
| `src/biu_rt/flt.c` | 685 |
| `src/biu_rt/list.h` | 84 |
| `src/biu_rt/list.c` | 1260 |
| `src/biu_rt/dict.h` | 76 |
| `src/biu_rt/dict.c` | 996 |
| `src/biu_rt/set.h` | 72 |
| `src/biu_rt/set.c` | 1040 |
| `src/biu_rt/exception.h` | 60 |
| `src/biu_rt/exception.c` | 426 |
| `src/biu_rt/utf8.h` | 148 |
| `src/biu_rt/bigint.h` | 185 |
| `src/biu_rt/bigint.c` | 1549 |
| `src/biu_rt/ops.h` | 803 |
| `src/biu_rt/module_cache.h` | 56 |
| `src/biu_rt/ops.c` | 2718 |
| `src/biu_rt/gc/gc.c` | 490 |
| `src/biu_rt/gc/gc.h` | 120 |
| `src/biu_rt/gc/mm.c` | 104 |
| `src/biu_rt/gc/mm.h` | 50 |
| `src/biu_rt/gc/queue.c` | 172 |
| `src/biu_rt/gc/queue.h` | 58 |
| `CMakeLists.txt` | 157 |
| `tools/lldb/biu_lldb.py` | 865 |
| `tools/lldb/biu_codelldb_ui.py` | 546 |
| `tools/vscode/src/core/debugView.ts` | 392 |
| `tools/vscode/src/debugView.ts` | 504 |
| `tools/vscode/test/debugView.test.ts` | 210 |
| `tools/vscode/src/core/launchTemplates.ts` | 56 |
| `tools/vscode/src/core/debugEntry.ts` | 131 |
| `tools/vscode/src/core/workspaceAvailability.ts` | 33 |
| `tools/vscode/src/core/launchJson.ts` | 90 |
| `tools/vscode/src/debugBuild.ts` | 77 |
| `tools/vscode/src/launchTemplates.ts` | 237 |
| `tools/vscode/src/debugProvider.ts` | 119 |
| `tools/vscode/src/commands.ts` | 169 |
| `tools/vscode/src/extension.ts` | 80 |
| `tools/vscode/scripts/build.mjs` | 32 |
| `tools/vscode/test/launchTemplates.test.ts` | 68 |
| `tools/vscode/test/debugEntry.test.ts` | 242 |
| `tools/vscode/test/workspaceAvailability.test.ts` | 67 |
| `tools/vscode/test/launchJson.test.ts` | 136 |
| `src/biuc/constants.cpp` | 15 |
| `src/config.h.in` | 9 |
| `demo.biu` | 2 |
| `test/macro_test.cpp` | 504 |
| `test/common_exp_test.cpp` | 637 |
| `test/compile_test.cpp` | 1059 |
| `test/format_test.cpp` | 243 |
| `test/cli_test.cpp` | 980 |
| `test/debug_inspection_test.cpp` | 1148 |
| `test/lsp_support_test.cpp` | 102 |
| `test/lsp_server_test.cpp` | 786 |
| `test/semantic_highlight_test.cpp` | 364 |
| `test/package_test.cpp` | 626 |
| `test/compile_manager_test.cpp` | 497 |
| `test/lldb_plugin_test.py` | 1216 |
| `test/vscode_debug_ui_test.py` | 843 |
| `test/jit_run_test.cpp` | 157 |
| `test/startup_test.cpp` | 54 |
| `test/mlir_smoke_test.cpp` | 28 |
| `test/mlir_gen_test.cpp` | 602 |
| `test/ops_test.cpp` | 2966 |
| `test/module_cache_test.cpp` | 571 |
| `test/import_test.cpp` | 1389 |
| `test/exp_lowering_test.cpp` | 4242 |
| `test/int_test.cpp` | 1566 |
| `test/scope_test.cpp` | 352 |
| `test/builtin_test.cpp` | 607 |
| `test/string_test.cpp` | 737 |
| `test/float_test.cpp` | 491 |
| `test/list_test.cpp` | 532 |
| `test/dict_test.cpp` | 350 |
| `test/set_test.cpp` | 323 |
| `test/exception_test.cpp` | 172 |
| `test/layout_test.cpp` | 205 |
| `test/var_test.cpp` | 570 |
| `test/ref_test.cpp` | 236 |
| `test/assign_test.cpp` | 234 |
| `test/block_category_test.cpp` | 365 |
| `test/control_test.cpp` | 398 |
| `test/iter_test.cpp` | 476 |
| `test/func_test.cpp` | 404 |
| `test/closure_test.cpp` | 502 |
| `test/def_test.cpp` | 1317 |
| `test/return_test.cpp` | 410 |
| `test/enum_test.cpp` | 775 |
| `test/interface_test.cpp` | 1047 |
| `test/decorator_test.cpp` | 784 |
| `test/class_runtime_test.cpp` | 1671 |
| `test/loop_test.cpp` | 387 |
| `docs/grammar/ref.md` | 243 |
| `docs/grammar/assign.md` | 209 |
| `docs/grammar/iter.md` | 113 |
| `docs/grammar/loop.md` | 291 |
| **合计** | **约 71600 行** |

> 注：行数以 `wc -l` 实测为准（本轮增量：新增 `src/biuc/assign.hpp`（赋值语句：`initAssignStmt` / `assignStmtInfo` / `$IR/assign` 构造）与 `test/assign_test.cpp` / `docs/grammar/assign.md` / `grammar_test/exp/demo_assign.biu`；`scope.hpp` 的 `VarBinding` 新增 `isConst`（绑定项改存 `SlotInfo`）；`mlir_gen.hpp` 新增 `irGenerateAssign`（三条通路）与 `irBindModuleScope` 的 const 绑定（表 14 → 15 项）；`mlir_exp.hpp` 新增 `irAssignClassify` / `irStripParens` / `irLowerAssignTarget` / `irAssignPeak`，并抽出读、写共用的 `irResolveClosure`；`mlir_util.hpp` 新增三条运行期声明（`biu_frame_var_set` / `biu_closure_var_set` / `biu_ref_assign`）与 `biu_set` 的声明；`ops.*` 新增 §11 的三条原语，并给 `biu_set` 的 module 分支补上类型约束校验；**block-category**：新增 `src/biuc/block_category.hpp`（`stmtAttrOf` / `applyBlockCategory` / `validateGroupBlock` / `makeBlockCategoryCallback`）与 `test/block_category_test.cpp`，`parser.hpp` 的 `StmtRule` 以 `StmtAttr attr` 承载分组属性（构造签名不变；本轮增第 5 个 `tailable`），`compile.hpp` 复用既有 `builtin/commonBlock` 规则补 `blockCategory` 回调——**不新增表项**；**条件控制语句**：新增 `src/biuc/control.hpp`（`makeCondExp` / `controlStmtInfo` / `irMakeIfFromGroup` / `irIfBranches`·`irIfCondOf`·`irIfBodyOf` / `initControlStmt`）与 `test/control_test.cpp`，`block_category.hpp` 的合并判据加入 `next` 准入，`mlir_exp.hpp` 的峰值 / 帧变量统计改为**递归**（`irIsIfNode` / `irExpPeakOfIf` / `irVarDefCountOfIf` / `irFrameVarCountOfBlock`），`mlir_gen.hpp` 新增 `irGenerateIf`（表 15 → 19 项），`exp.hpp` 的 `expression-stmt` 语句层判定接受 `$IR/if_body` 父节点，`transforms` 14 → 17 条）。**本轮增量（迭代协议 + `tailable` + 循环控制语句）**：新增 `src/biuc/loop.hpp`（六条语句规则 / `LoopKind` / `$IR` 访问器 / `irMakeLoopFromGroup` / `initLoopStmt`）、`test/iter_test.cpp`、`test/loop_test.cpp`、`docs/grammar/iter.md`、`docs/grammar/loop.md`、`grammar_test/control/demo_while.biu` / `demo_block.biu`；`parser.hpp` 的 `StmtAttr` 增第 5 个字段 `tailable`（`block_category.hpp` 的 `validateGroupBlock` 增一条末条校验）；`mlir_util.hpp` 新增 `IrLoopContext` / `state.loops` 与 `irTerminated` / `irSetBlock` / `irNewBlock` / `irEnsureOpenBlock`，并声明三条迭代原语；`mlir_gen.hpp` 的 `irGenerateIf` 由嵌套 `scf.if` 改为 **CFG**、`irGenerateFunc` 改为「入口 / 语句 / 出口」三段块 + 剪不可达块 + `llvm.unreachable` 兜底、新增 `irGenerateLoop` / `irGenerateBreak` / `irGenerateContinue`（表 19 → 27 项）；`mlir_exp.hpp` 的峰值与帧变量统计再增 `$IR/loop` 支路（`irHiddenVarCountOfLoop`：for = 2）；`ops.*` 新增 §12 三原语，`builtin.c` 新增两个接口对象（`BIU_BUILTIN_COUNT` 16 → 18）；`macro.hpp` 的 `block` 改为保留关键字；`exp.hpp` 的语句层判定接受 `$IR/loop_body`；`transforms` 17 → 23 条。本表仅列出上表测试清单之外的实现/构建文件与本次涉及的主要测试文件。
