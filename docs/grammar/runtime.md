# Mobius 运行时（biu_rt）参考

> 状态：反映当前实现（Mobius v0.1.0，`biu_rt`）。以源码为准。
> 实现位置：`src/biu_rt/runtime.c`、`src/biu_rt/runtime.h`（纯 C 实现；运行时动态库目标 `biu_rt`，见 `CMakeLists.txt`）。
> GC 组件（对象底层结构、三色标记算法、pin/unpin 协议、队列与 mm 封装）见 [gc.md](gc.md)——**GC 底层类型结构只在 gc.md 解释**。
> 语言前端（tokenizer / parser / macro / module·package）见 [tokenizer.md](tokenizer.md)、[parser.md](parser.md)、[macro.md](macro.md)、[module.md](module.md)。

---

## 1. 定位与交付形态

`biu_rt` 是为编译后的 `.biu` 程序提供**运行时支持**的动态库（shared library），构建产物为 `libbiu_rt.so`（带版本化符号链接，见 §4）。

- **交付形态**：CMake 目标 `biu_rt`（`add_library(biu_rt SHARED ...)`），独立于编译器前端目标 `biuc_core` / `biuc`。
- **边界**：运行时与编译器前端相互独立——编译前端（词法 / 解析 / module·package 解析）**不依赖** `biu_rt`；将来接入代码生成后，由生成产物链接运行时。
- **实现语言**：纯 C，导出 **C ABI**（无 C++ 名称修饰）——便于与编译后的 `.biu` 程序及外部工具链直接链接。注意 `runtime.h` 含 GNU `asm` 扩展（导出符号名固定），相关翻译单元须以 **gnu17** 编译。

## 2. 当前功能

**GC（垃圾回收）组件已实现**（`src/biu_rt/gc/`）：

- 六类 GC 对象（native / bytes / tuple / ref / object / iface）的创建、标记-清扫回收与 finalizer 调用；
- 基于 mimalloc 的三色标记算法、pin/unpin 构造协议、无锁队列与 mm 分配封装；
- 对外 API：`createGCState` / `releaseGCState`、`createGC*` 系列、`pinGCItem` / `unpinGCItem` / `object_set_field_unpin`、`GCCollect`、`GCLoop` 等。

> **GC 的对象底层结构、三色标记语义、pin/unpin 协议、线程模型、队列与 mm 封装详见 [gc.md](gc.md)**，本文档不展开类型结构。

验证方式：

```bash
cmake -S . -B build && cmake --build build
ls -l build/libbiu_rt.so*     # .so.0.1.0 / .so.0 / .so 三项存在
nm -D build/libbiu_rt.so      # 含 createGCState / GCCollect / GCLoop / createGC* 等符号
ldd build/libbiu_rt.so        # 依赖 mimalloc / atomic / pthread
```

## 3. 规划功能范围（未实现，仅作规划记录）

以下为面向 `.biu` 语言的运行时候选能力清单，**均未实现**，不构成承诺；实施时以源码为准并同步本文档：

- 程序入口与启动初始化（运行时启动例程）；
- 内建函数与内置库（语言级内建操作的运行时实现）；
- 模块加载与 package 资源访问（与 [module.md](module.md) §6 的 `ModuleResolver` / `Package` 对接方向）；
- `biu_runtime_create_module`（模块对象创建，仅声明导出符号，见 [gc.md](gc.md) §2.6）；
- 与编译器代码生成阶段的链接约定（符号命名）——运行时导出 C ABI（纯 C 实现），编译产物 / 后端可直接链接 `libbiu_rt.so`。

> 内存管理（对象表示、分配/回收）已由 GC 组件覆盖，不再列入规划；详见 [gc.md](gc.md)。

## 4. 构建与验证

```bash
# 配置 + 构建（生成运行时动态库 build/libbiu_rt.so 及版本化符号链接）
cmake -S . -B build -G Ninja
cmake --build build
```

**依赖**：`biu_rt` 链接 `mimalloc`（GC 堆分配）与 `atomic`（16 字节 CAS，见 [gc.md](gc.md) §8.1）；`cnd_*` 线程原语需要 pthread。三者均随系统自带。

产物（`set_target_properties(biu_rt PROPERTIES VERSION ... SOVERSION ...)`）：

- `build/libbiu_rt.so.0.1.0`（真实文件）
- `build/libbiu_rt.so.0`（soname 符号链接）
- `build/libbiu_rt.so`（开发链接符号链接）

**更新约定**：每当运行时新增/移除功能，须同步更新 §2（当前功能清单）与 §3（规划范围），并保持「以源码为准」原则。
