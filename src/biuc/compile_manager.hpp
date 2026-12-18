// CompileManager：多 module 编译管理（docs/compile.md §8/§9、docs/cli.md §3）
//
// 职责（用户规格 + 设计，见计划「cmdBuild 流程重构 + CompileManager 编译管理类」）：
//   - 编译结果缓存：records_（ModulePath → ModuleRecord），保存已完成的编译结果
//   - 编译队列：queue_（variant<ModulePath, CompileTaskHandle>），存储/分配编译目标；
//     编译完成后结果写入缓存，并通知正在等待该结果的协程（waiters 重新入队）
//   - 编译 worker：单线程循环从队列取任务，调用 compile 协程执行实际编译
//   - emit：注册 module（标记 Compiling）→ 提交编译队列 → 返回可等待完成对象
//     （CompileEmit：协程内 co_await 等待 / 同步场景 .wait()；emit 本身不再等待）
//   - compile：cpp20 协程，执行单个 module 的实际编译
//     （创建上下文 → 编译器注释解析（#biu:macro，支持 ROOT/LIBS 头，返回 ModulePath
//     列表；内部重置 tokenizer）→ macro-import 目标全部 emit + 逐个等待（环检测 +
//     被依赖项传播 + 挂起等待释放 worker 线程）→ 宏入口 stub → parse → 语义检查
//     （semanticCheck，独立拆分阶段，返回 import 列表）→ import 目标 emit + 等待 →
//     完整 transform（其余节点驱动阶段 + 语法转换）→ 纯 $IR AST 生成 MLIR（本轮
//     stub）→ 输出单 module 结果）
//   - link：最后的链接操作（本轮为校验 stub：仅确认目标已编译，写入未实现）
//
// 线程模型（docs/compile.md §9）：
//   - 单 worker 线程，协程在 worker 线程上恢复执行；worker 恢复协程时不持有 mutex_，
//     协程体内 macro-import 处理按需短暂持锁
//   - 同步 wait() 的等待在调用线程（cv_ 等待）；worker 永不阻塞在 cv_ 上
//   - 环检测：边 M→T 时若 T == M 或 T ∈ records_[M].dependents 则成环报错；
//     否则 records_[T].dependents ∪= {M} ∪ records_[M].dependents（被依赖项传递闭包，
//     逐边归纳保证精确，docs/compile.md §6.1/§9）
//
// 已实现 / 未实现（docs/roadmap.md §1）：
//   - 已实现：结果缓存、任务队列 + 单 worker、协程 compile（macro-import 挂起等待、
//     dependents 传播环检测、编译器注释 #biu:macro 流程、语义检查后 import 目标
//     emit + 等待机制）、emit 拆分（CompileEmit）、link 校验
//   - 未实现（stub）：AST→MLIR 降级（mlir=nullopt）、宏入口注入（JIT 未接线）、
//     link 可执行文件写入（output 只接收不写入）、.biu_cache 中间结果落盘；
//     import 语句语法尚未实现（compile.md §6.1；语义检查后触发机制已实现）

#ifndef BIUC_COMPILE_MANAGER_HPP
#define BIUC_COMPILE_MANAGER_HPP

#include <bits/stdc++.h>

#include <coroutine>

#include "package.hpp"
#include "parser.hpp"
#include "compile.hpp" // PublicEntry（公开内容登记条目，docs/compile.md §4）
#include "highlight_tokens.hpp" // 可选语义高亮 token
#include "native_backend.hpp" // NativeModule（可达 module 快照 / 原生链接共用）

namespace biuc
{
    // 单个 module 的编译结果（docs/compile.md §9）：ast 为 transform 后的最终 AST，
    // mlir 为纯 $IR AST 生成的 MLIR 文本（generateIR + 打印），error 为编译错误文本，
    // publics 为本 module 对外公开的名字集合（import 依赖方的 `from … import v` 检查用，
    // docs/grammar/import.md §3）。
    struct CompileResult
    {
        std::optional<AST> ast;
        std::optional<std::string> mlir;
        std::string error;
        std::vector<PublicEntry> publics;
        // 可选语义高亮结果（默认关闭；仅 LSP 诊断编译开启）。源码顺序、已去重，
        // 包含语义标识符与词法类别两类 token。
        std::vector<HighlightTokenSpan> highlightTokens;
        // 调试检查 metadata（仅 emitDebugInfo 开启时非空）：带版本号的 JSON 对象，
        // 含本 module 的带帧函数、源码作用域树、帧槽位与 debug 槽（保存 callee）。
        std::string debugMetadata;
    };

    // 入口可达 module 快照：modules 按**依赖优先**顺序（先被依赖项，后依赖方），
    // 每个 module 只出现一次；entryName 为入口规范 module 全名。供原生 link 与 JIT
    // 运行共用（docs/compile.md §8/§9）。
    struct ReachableModuleSet
    {
        std::u8string entryName;
        std::vector<NativeModule> modules;
    };

    // compile 协程的任务类型（cpp20 coroutine）：initial_suspend/final_suspend 均为
    // suspend_always —— 协程创建后挂起在 initial_suspend（由 worker 显式 resume），
    // 完成后挂起在 final_suspend（由 worker 读取 promise 结果后 destroy）。
    struct CompileTask
    {
        struct promise_type
        {
            package::ModulePath mp;                 // 本协程编译的 module（协程体启动时写入）
            std::optional<CompileResult> result;    // 编译结果（协程体写入）
            std::exception_ptr eptr;                // 未捕获异常（unhandled_exception 捕获）

            CompileTask get_return_object() noexcept
            {
                return CompileTask{std::coroutine_handle<promise_type>::from_promise(*this)};
            }
            std::suspend_always initial_suspend() noexcept { return {}; }
            std::suspend_always final_suspend() noexcept { return {}; }
            void return_void() noexcept {}
            void unhandled_exception() noexcept { eptr = std::current_exception(); }
        };

        std::coroutine_handle<promise_type> handle;
    };

    using CompileTaskHandle = std::coroutine_handle<CompileTask::promise_type>;

    // ModulePath 严格弱序（records_ 的 map 键）：package.path → package.name →
    // parts（长度 → 逐段）→ sourceFile（有无 → 内容）→ isDir。
    struct ModulePathLess
    {
        bool operator()(const package::ModulePath &a, const package::ModulePath &b) const
        {
            if (int c = a.package.path.compare(b.package.path); c != 0)
                return c < 0;
            if (a.package.name != b.package.name)
                return a.package.name < b.package.name;
            if (a.parts.size() != b.parts.size())
                return a.parts.size() < b.parts.size();
            for (size_t i = 0; i < a.parts.size(); ++i)
            {
                if (a.parts[i] != b.parts[i])
                    return a.parts[i] < b.parts[i];
            }
            if (a.sourceFile.has_value() != b.sourceFile.has_value())
                return !a.sourceFile.has_value(); // 无值 < 有值
            if (a.sourceFile.has_value())
            {
                if (int c = a.sourceFile->compare(*b.sourceFile); c != 0)
                    return c < 0;
            }
            return a.isDir < b.isDir;
        }
    };

    class CompileManager
    {
    public:
        // 内存源码覆盖：键为规范化绝对路径（LSP 文档表使用同一规范化结果）；值替换该
        // module 的磁盘源码。覆盖表在构造时固定（shared_ptr<const>），worker 只读。
        using SourceOverlay = std::map<std::filesystem::path, std::string>;

        // cacheDir：编译中间结果缓存目录（.biu_cache）；resolver：module 引用解析器
        //（构造即启动 worker 线程，析构停止并 join）。sourceOverlay 可选：入口及
        // import/macro 依赖编译优先使用覆盖内容，未覆盖时从磁盘读取。
        CompileManager(const std::filesystem::path &cacheDir, std::shared_ptr<package::ModuleResolver> resolver,
                       std::shared_ptr<const SourceOverlay> sourceOverlay = nullptr,
                       bool collectHighlightTokens = false, bool emitDebugInfo = false);
        ~CompileManager();

        CompileManager(const CompileManager &) = delete;
        CompileManager &operator=(const CompileManager &) = delete;
        CompileManager(CompileManager &&) = delete;
        CompileManager &operator=(CompileManager &&) = delete;

        // 清理缓存：清空记录与队列、重建缓存目录（前置：无进行中编译——cmdBuild 在 emit 前调用）。
        void clean();

        // 可等待完成对象：emit 的返回类型（协程内 co_await 等待 / 同步 .wait() 等待）。
        // 等待目标 module 编译完成（等待期间协程挂起、释放 worker 线程；wait() 为同步
        // cv_ 等待，供 cmdBuild / 测试使用）。await_ready：持锁检查状态（非 Compiling
        // 直通）；await_suspend：持锁复查，仍是 Compiling 则登记为 waiters 并挂起
        //（返回 true）；await_resume / wait：结果校验（Error → 抛原错误文本）。
        struct CompileEmit
        {
            CompileManager *mgr;
            package::ModulePath target;

            bool await_ready();
            bool await_suspend(CompileTaskHandle caller);
            void await_resume();
            void wait();
        };

        // 注册并提交编译（不等待）：无记录 → 注册（Compiling）+ 入队；已注册 → 幂等。
        // 返回可等待完成对象 CompileEmit：协程内 co_await 等待（挂起释放 worker 线程），
        // 同步场景调用 .wait()；目标编译失败 → 抛 runtime_error（错误文本与原异常一致）。
        CompileEmit emit(const package::ModulePath &mp);

        // 链接：收集目标 module 及其 import/macro 依赖的编译结果，生成原生对象并
        // 链接为 output 可执行文件（docs/compile.md §7/§8）。
        void link(const package::ModulePath &mp, const std::filesystem::path &output);

        // 收集入口及其 import/macro 依赖的已编译 module 快照（依赖优先、去重；见
        // ReachableModuleSet）。未编译/编译失败时按 link 的既有规则抛 runtime_error。
        // 返回的 MLIR 文本是副本，调用方可脱离 mutex 与 worker 线程使用（run/JIT）。
        ReachableModuleSet collectReachableModules(const package::ModulePath &mp);

        // 读取已完成 module 的编译结果（docs/compile.md §9）：Done → 结果（ast / mlir 文本 /
        // publics）；Error → 抛原错误文本（与 resultOfChecked 一致）；未注册 / 仍在编译 →
        // nullopt。供 CLI 与测试检查 MLIR 文本、import 依赖方收集 publics。
        std::optional<CompileResult> tryResult(const package::ModulePath &mp);

    private:
        enum class State
        {
            Compiling, // 编译中（协程已创建或仍在队列中）
            Done,      // 编译完成（result 有效）
            Error,     // 编译失败（result->error 为错误文本）
        };

        // 一个 module 的编译记录（受 mutex_ 保护）。
        struct ModuleRecord
        {
            State state = State::Compiling;
            std::set<package::ModulePath, ModulePathLess> dependents; // 被依赖项（传递闭包，环检测用）
            std::set<package::ModulePath, ModulePathLess> dependencies; // 本 module 直接依赖（link 收集）
            std::optional<CompileResult> result;                      // Done/Error 时的结果
            CompileTaskHandle handle;                                 // 协程句柄（挂起于 final_suspend 时非空；销毁后置空）
            std::vector<CompileTaskHandle> waiters;                   // 等待本 module 完成的协程（完成后重新入队）
        };

        // compile 协程（cpp20 coroutine）：执行单个 module 的实际编译（docs/compile.md §6/§8/§9）。
        CompileTask compile(package::ModulePath mp);

        // worker 主循环：取队列任务（ModulePath → 创建协程并 resume；协程句柄 → resume），
        // 完成的协程经 finishModule 结算。恢复协程时不持锁。
        void workerLoop();

        // 持锁：注册 module（无记录则建 Compiling 记录并提交 ModulePath 任务入队）。
        void registerAndEnqueueLocked(const package::ModulePath &mp);

        // 持锁：结算已完成协程（读 promise → 置状态/结果 → 等待者重新入队 → notify）。
        void finishModule(CompileTaskHandle h);

        // 持锁：校验记录状态，Error → 抛 runtime_error(record.result->error)；否则返回结果。
        CompileResult resultOfChecked(const package::ModulePath &mp);

        std::filesystem::path cacheDir_;
        std::shared_ptr<package::ModuleResolver> resolver_;
        std::shared_ptr<const SourceOverlay> sourceOverlay_;
        bool collectHighlightTokens_ = false; // 只在构造时设置；worker 只读
        bool emitDebugInfo_ = false;          // 只在构造时设置；开启时把调试元数据写入 CompileResult::mlir
        std::mutex mutex_;
        std::condition_variable cv_;
        std::queue<std::variant<package::ModulePath, CompileTaskHandle>> queue_;
        std::map<package::ModulePath, ModuleRecord, ModulePathLess> records_;
        bool stop_ = false; // 声明在 worker_ 之前：线程启动时已初始化（ctor 体中启动线程）
        std::thread worker_;
    };
} // namespace biuc

#endif // BIUC_COMPILE_MANAGER_HPP
