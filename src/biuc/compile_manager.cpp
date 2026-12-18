// CompileManager 实现（docs/compile.md §6/§8/§9、docs/cli.md §3）
//
// 线程模型：单 worker 线程（workerLoop）；协程在 worker 线程上创建/恢复；
// 同步 wait() 的等待在调用线程。恢复协程前必须释放 mutex_；协程体内 macro-import
// 处理按需短暂持锁。环检测与 dependents 传播均在持锁下完成（挂起之前）。
//
// macro-import 处理（docs/compile.md §6.2/§6.4）：compile 协程在创建上下文后先调用
// ctx.parseCompilerComments() 解析文件开头的编译器注释段（该函数内部将 lexer 重置到
// 文件开始），得到全部 #biu:macro 目标后，在 parse 前统一处理：
//   1. 解析失败（合法名但 ModuleResolver 无法解析）→ 静默跳过（oracle：
//      Cli.BuildWithMacroImport 须 rc 0；注释格式错误则在注释解析期抛
//      「编译器注释格式错误」，成为本模块的编译错误）
//   2. 解析成功 → 持锁环检测（M→T：T==M 或 T∈records_[M].dependents → 抛循环依赖）
//      → 注册/入队目标 → records_[T].dependents ∪= {M} ∪ records_[M].dependents
//      → 全部目标先 emit（返回 CompileEmit，不等待），再逐个 co_await 等待完成
//      （挂起释放 worker 线程，多目标可并发编译；目标 Error 则向本模块传播）
//   3. 宏入口调用 stub：运行期应依次执行目标 module 的 macro 入口（biu_module$macro）
//      修改当前编译上下文——需 JIT 执行目标编译产物，本轮为无操作（docs/roadmap.md §1）。
// 注：`import` 语句语法尚未注册（compile.md §6.1），编译器注释 #biu:macro 是当前唯一的
// 依赖触发形式；emit 拆分（返回可等待完成对象）为将来 import 语句在语义检查后触发复用。

#include "compile_manager.hpp"

#include "compile.hpp"
#include "debug_metadata.hpp" // 调试检查 metadata 收集（-g）
#include "mlir_gen.hpp" // generateIR（$IR AST → MLIR；biuc_core 链接 libMLIR）
#include "native_backend.hpp" // 原生对象 + 可执行文件链接
#include "tokenizer.hpp"
#include "transform.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace biuc
{
namespace
{
    // GetHandle：让协程体拿到自身句柄（await_suspend 保存 caller 后返回 false 立即恢复，
    // await_resume 返回句柄）——协程体需要句柄以写入 promise.mp / promise.result。
    struct GetHandle
    {
        CompileTaskHandle handle;
        bool await_ready() const noexcept { return false; }
        bool await_suspend(CompileTaskHandle caller) noexcept
        {
            handle = caller;
            return false;
        }
        CompileTaskHandle await_resume() const noexcept { return handle; }
    };

    // 覆盖表路径规范化：与 LSP 文档表共享同一规则（绝对化、解符号链接，失败时 lexical）。
    std::filesystem::path normalizeSourcePath(const std::filesystem::path &p)
    {
        std::error_code ec;
        const auto absolute = std::filesystem::absolute(p, ec);
        if (ec)
            return p.lexically_normal();
        const auto canonical = std::filesystem::weakly_canonical(absolute, ec);
        if (ec)
            return absolute.lexically_normal();
        return canonical;
    }

    // module 名描述：各段以 '.' 连接；空段 = 包根 module。
    std::string describeModule(const package::ModulePath &mp)
    {
        std::string s;
        for (size_t i = 0; i < mp.parts.size(); ++i)
        {
            if (i > 0)
                s += ".";
            s.append(mp.parts[i].begin(), mp.parts[i].end());
        }
        if (s.empty())
            s = "<包根>";
        return s;
    }

    // 模块全名 = 规范 module 名（docs/module.md §5.4、docs/grammar/import.md §5）：
    // package.name + "." + parts 逐段——**恒含 package 首段**（包根 module（parts 空）
    // 即 package 名）。该字符串同时决定三处：模块对象 body[0]、入口符号
    // biu_module$init$/macro$ 的 mangle 输入、moduleCache 的路径（首层 = package）——
    // 跨 package 的同名 module 因此不会共享缓存条目/符号名。
    std::u8string moduleFullName(const package::ModulePath &mp)
    {
        std::u8string s(mp.package.name.begin(), mp.package.name.end());
        for (const auto &part : mp.parts)
        {
            s += u8'.';
            s += part;
        }
        return s;
    }

    // exception_ptr → what() 文本（非 std::exception → 未知错误）。
    std::string exceptionWhat(const std::exception_ptr &eptr)
    {
        try
        {
            std::rethrow_exception(eptr);
        }
        catch (const std::exception &e)
        {
            return e.what();
        }
        catch (...)
        {
            return "未知错误";
        }
    }

    // ModulePath 等价判定（ModulePathLess 严格弱序的双向比较；生产代码无 operator==）。
    bool modulePathEq(const package::ModulePath &a, const package::ModulePath &b)
    {
        ModulePathLess less;
        return !less(a, b) && !less(b, a);
    }
} // namespace

CompileManager::CompileManager(const std::filesystem::path &cacheDir, std::shared_ptr<package::ModuleResolver> resolver,
                               std::shared_ptr<const SourceOverlay> sourceOverlay,
                               bool collectHighlightTokens, bool emitDebugInfo)
    : cacheDir_(cacheDir), resolver_(std::move(resolver)), sourceOverlay_(std::move(sourceOverlay)),
      collectHighlightTokens_(collectHighlightTokens), emitDebugInfo_(emitDebugInfo)
{
    // 全部成员已初始化后再启动 worker（stop_ 在 worker_ 之前声明并带类内初始值）。
    worker_ = std::thread(&CompileManager::workerLoop, this);
}

CompileManager::~CompileManager()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable())
        worker_.join();
    // 残留协程句柄（防御：正常流程中已完成协程在 worker 内已销毁）
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &[mp, rec] : records_)
    {
        if (rec.handle)
            rec.handle.destroy();
    }
}

void CompileManager::clean()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto &[mp, rec] : records_)
        {
            if (rec.handle)
                rec.handle.destroy(); // 前置：无进行中编译 → 均为 final_suspend 挂起
        }
        records_.clear();
        while (!queue_.empty())
            queue_.pop();
    }
    std::error_code ec;
    std::filesystem::remove_all(cacheDir_, ec);
    std::filesystem::create_directories(cacheDir_, ec);
}

CompileManager::CompileEmit CompileManager::emit(const package::ModulePath &mp)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!records_.count(mp))
        {
            // 新注册：标记 Compiling（ModuleRecord 默认 state）并提交编译目标
            records_.try_emplace(mp);
            queue_.push(mp);
            cv_.notify_all();
        }
    }
    // 不等待：返回可等待完成对象（协程内 co_await / 同步 .wait() 时结算）
    return CompileEmit{this, mp};
}

ReachableModuleSet CompileManager::collectReachableModules(const package::ModulePath &mp)
{
    ReachableModuleSet out;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto entryIt = records_.find(mp);
        if (entryIt == records_.end() || entryIt->second.state != State::Done)
            throw std::runtime_error("模块尚未编译：" + describeModule(mp));

        // 从入口沿直接依赖做后序 DFS：先收集依赖、再收集依赖方，得到依赖优先
        // 顺序；seen 使重复/菱形依赖只出现一次。复制 MLIR 后释放锁，后续 JIT/
        // 原生链接不在 mutex_ 下运行（docs/compile.md §8/§9）。
        out.entryName = moduleFullName(mp);
        std::set<package::ModulePath, ModulePathLess> seen;
        std::function<void(const package::ModulePath &)> visit = [&](const package::ModulePath &cur)
        {
            if (!seen.insert(cur).second)
                return;
            auto it = records_.find(cur);
            if (it == records_.end())
                throw std::runtime_error("模块尚未编译：" + describeModule(cur));
            if (it->second.state == State::Error)
                throw std::runtime_error(it->second.result ? it->second.result->error
                                                           : "模块编译失败：" + describeModule(cur));
            if (it->second.state != State::Done || !it->second.result || !it->second.result->mlir)
                throw std::runtime_error("模块尚未编译：" + describeModule(cur));
            for (const auto &dep : it->second.dependencies)
                visit(dep);
            out.modules.push_back(NativeModule{moduleFullName(cur), *it->second.result->mlir,
                                               it->second.result->debugMetadata});
        };
        visit(mp);
    }
    return out;
}

void CompileManager::link(const package::ModulePath &mp, const std::filesystem::path &output)
{
    ReachableModuleSet reachable = collectReachableModules(mp);
    linkNativeExecutable(reachable.modules, reachable.entryName, cacheDir_, output, emitDebugInfo_);
}

// ---------------------------------------------------------------------------
// compile 协程：执行单个 module 的实际编译（docs/compile.md §6/§8）
// ---------------------------------------------------------------------------
CompileTask CompileManager::compile(package::ModulePath mp)
{
    CompileTaskHandle h = co_await GetHandle{};
    h.promise().mp = mp;

    if (!mp.sourceFile)
        throw std::runtime_error("模块没有源文件：" + describeModule(mp));

    // 内存源码覆盖优先于磁盘；覆盖表是构造后不可变快照，worker 线程只读。
    std::optional<std::string> overlaySource;
    if (sourceOverlay_)
    {
        const auto key = normalizeSourcePath(*mp.sourceFile);
        if (auto it = sourceOverlay_->find(key); it != sourceOverlay_->end())
            overlaySource = it->second;
    }

    // 创建编译上下文（docs/compile.md §2/§6）：词法读取器就绪，供编译器注释解析使用；
    // 同时设置 import 语义所需的 module 解析器与当前 module（docs/grammar/import.md §3）。
    CompileContext ctx = overlaySource
                             ? CompileContext(mp.sourceFile->string(), *overlaySource)
                             : CompileContext(mp.sourceFile->string());
    ctx.importState.resolver = resolver_.get();
    ctx.importState.currentModule = mp;

    // ① 编译器注释解析（docs/compile.md §6.4）：用 ctx 的 tokenizer 调用注释解析器，
    // 解析文件开头的注释段（空行 / #! / #biu: 行）；该函数在返回前将 tokenizer
    // 重置到文件开始，后续 parse 从文件头正常进行。支持 ROOT/LIBS 头，返回已解析
    // 目标的 ModulePath 列表（解析失败静默跳过；格式错误抛「编译器注释格式错误」）。
    auto macroTargets = ctx.parseCompilerComments(mp, *resolver_);

    // ② 依赖目标登记（macro-import 与 import 共用；docs/compile.md §6.1/§6.2）：
    // 环检测（dependents 传递闭包）+ 注册 + 被依赖项传播（持锁、挂起之前完成）；
    // 返回可等待完成对象（不等待）。
    auto enqueueTarget = [&](const package::ModulePath &target) -> CompileEmit {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto cur = records_.find(mp);
            if (cur == records_.end())
                throw std::runtime_error("模块未注册：" + describeModule(mp)); // 防御
            if (modulePathEq(target, mp) || cur->second.dependents.count(target))
                throw std::runtime_error("import 循环依赖：" + describeModule(mp) + " -> " + describeModule(target));
            registerAndEnqueueLocked(target);
            cur->second.dependencies.insert(target);
            auto &rec = records_.at(target);
            auto deps = cur->second.dependents;
            rec.dependents.insert(mp); // 边 M→T：{M}
            rec.dependents.insert(deps.begin(), deps.end()); // ∪ records_[M].dependents（传递闭包）
        }
        // emit 在锁外调用（emit 内部自行加锁，持锁调用会重入死锁）
        return emit(target); // 幂等注册；返回可等待完成对象（不等待）
    };

    // ③ macro-import（注释解析后、parse 前；docs/compile.md §6.2/§6.4）：全部目标先
    // emit（并发、不等待），再逐个 co_await 等待完成——等待期间协程挂起、释放
    // worker 线程，多目标模块可并发编译。
    std::vector<CompileEmit> emits;
    for (const auto &target : macroTargets)
        emits.push_back(enqueueTarget(target));
    for (auto &e : emits)
        co_await e; // 等待全部目标完成（目标 Error → 此处抛错传播）

    // ④ 宏入口调用（docs/compile.md §6.2）：运行期依次执行目标 module 的 macro 入口
    //（biu_module$macro，需 JIT）修改当前编译上下文——本轮为无操作 stub，
    // 见 docs/roadmap.md §1。

    // ⑤ 正常编译流程（tokenizer 已由注释解析器重置到文件开始）：
    //    a. parse → 语义检查（semanticCheck，docs/compile.md §5：独立拆分阶段，
    //       返回 import 目标列表——import 语句规则把目标登记进 ctx.imports）；
    //    b. import 目标（docs/compile.md §6.1）：逐个 emit + co_await 等待完成（挂起释放
    //       worker 线程）；随后把各目标的 publics 交给 ctx.resolveImportBindings 做
    //       `from … import v` 的变量存在性检查（docs/grammar/import.md §3）；
    //    c. 继续完整 transform（block-category → 变量名注册 → 变量分析 → 语法转换）；
    //    d. 纯 $IR AST → MLIR 文本（generateIR，docs/compile.md §1 流程⑤）。
    auto ast = ctx.parseTopLevel();
    auto importTargets = ctx.semanticCheck(*ast);
    std::vector<CompileEmit> importEmits;
    for (const auto &target : importTargets)
        importEmits.push_back(enqueueTarget(target));
    for (auto &e : importEmits)
        co_await e;
    // 目标均已编译完成 → 收集 publics（含 builtin 的静态表由 import.hpp 处理）
    std::vector<ResolvedImport> importResults;
    for (const auto &target : importTargets)
    {
        CompileResult targetResult = resultOfChecked(target);
        ResolvedImport resolved;
        resolved.path = target;
        for (const auto &entry : targetResult.publics)
            resolved.publics.push_back(entry.name);
        importResults.push_back(std::move(resolved));
    }
    ctx.resolveImportBindings(importResults);

    auto finalAst = ctx.runTransforms(*ast);

    // 纯 $IR AST → MLIR（docs/compile.md §1 流程⑤ / §3）：先 transform 到 $IR，再生成
    // 一个 MLIR module 并把文本存入编译结果（产物落盘 / 可执行文件仍留空）。
    std::string mlirText;
    HighlightTokenCollector highlightCollector;
    HighlightTokenCollector *highlightSink = collectHighlightTokens_ ? &highlightCollector : nullptr;
    DebugMetadataCollector debugMetadataCollector;
    DebugMetadataCollector *debugMetadataSink = emitDebugInfo_ ? &debugMetadataCollector : nullptr;
    std::vector<HighlightTokenSpan> highlightTokens;
    std::string debugMetadata;
    {
        mlir::DialectRegistry registry;
        registry.insert<mlir::func::FuncDialect>();
        registry.insert<mlir::LLVM::LLVMDialect>();
        mlir::MLIRContext mlirCtx(registry);
        auto moduleOp = generateIR(mlirCtx, finalAst, moduleFullName(mp),
                                   /*emitDebugInfo=*/true, {}, highlightSink, debugMetadataSink);
        llvm::raw_string_ostream os(mlirText);
        mlir::OpPrintingFlags printFlags;
        if (emitDebugInfo_)
            printFlags.enableDebugInfo();
        moduleOp->print(os, printFlags);
    }
    if (debugMetadataSink != nullptr)
        debugMetadata = debugMetadataCollector.toJson();
    if (highlightSink != nullptr)
    {
        highlightTokens = collectLexicalHighlightTokens(ctx.lexer);
        highlightTokens.insert(highlightTokens.end(), highlightCollector.tokens().begin(),
                               highlightCollector.tokens().end());
        highlightTokens = normalizeHighlightTokens(std::move(highlightTokens));
    }

    h.promise().result =
        CompileResult{std::move(finalAst), std::move(mlirText), {}, ctx.publics,
                      std::move(highlightTokens), std::move(debugMetadata)};
    co_return;
}

// ---------------------------------------------------------------------------
// worker 主循环：取任务 → 恢复协程 → 结算完成的协程
// ---------------------------------------------------------------------------
void CompileManager::workerLoop()
{
    while (true)
    {
        std::variant<package::ModulePath, CompileTaskHandle> task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_ && queue_.empty())
                return;
            task = std::move(queue_.front());
            queue_.pop();
        }

        if (std::holds_alternative<package::ModulePath>(task))
        {
            // 新编译目标：创建协程（initial_suspend 挂起，体尚未运行），resume。
            // 注意：mp 不能 move 进协程——resume 后还需以 mp 查 records_。
            package::ModulePath mp = std::get<package::ModulePath>(task);
            CompileTaskHandle h;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = records_.find(mp);
                if (it == records_.end())
                    continue; // 防御：记录已被清理
                if (it->second.handle)
                    continue; // 防御：协程已存在（重复入队不会发生）
                it->second.handle = compile(mp).handle;
                h = it->second.handle;
            }
            h.resume(); // 不持锁
            std::lock_guard<std::mutex> lock(mutex_);
            if (h.done())
            {
                finishModule(h);
                records_.at(mp).handle = nullptr; // 防止析构重复销毁
                h.destroy();
            }
            // 未完成 → 协程已作为目标 waiters 挂起，待目标 finishModule 后重新入队恢复
        }
        else
        {
            // 等待者协程恢复：目标已完成（finishModule 置状态后将其入队）
            CompileTaskHandle h = std::get<CompileTaskHandle>(task);
            h.resume(); // 不持锁
            std::lock_guard<std::mutex> lock(mutex_);
            if (h.done())
            {
                package::ModulePath mp = h.promise().mp;
                finishModule(h);
                auto it = records_.find(mp);
                if (it != records_.end())
                    it->second.handle = nullptr;
                h.destroy();
            }
        }
    }
}

void CompileManager::registerAndEnqueueLocked(const package::ModulePath &mp)
{
    auto [it, inserted] = records_.try_emplace(mp);
    if (inserted)
    {
        // 新注册：入队编译目标（ModuleRecord 默认 state = Compiling）
        queue_.push(mp);
    }
}

void CompileManager::finishModule(CompileTaskHandle h)
{
    // 前置：持锁调用。读 promise → 置状态/结果 → 等待者重新入队 → 唤醒。
    auto &p = h.promise();
    auto it = records_.find(p.mp);
    if (it == records_.end())
        return; // 防御：记录已被清理
    auto &rec = it->second;
    if (p.eptr)
    {
        rec.state = State::Error;
        rec.result = CompileResult{std::nullopt, std::nullopt, exceptionWhat(p.eptr)};
    }
    else
    {
        rec.state = State::Done;
        rec.result = std::move(p.result);
    }
    for (auto waiter : rec.waiters)
        queue_.push(waiter);
    rec.waiters.clear();
    cv_.notify_all();
}

std::optional<CompileResult> CompileManager::tryResult(const package::ModulePath &mp)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(mp);
    if (it == records_.end())
        return std::nullopt; // 未注册
    auto &rec = it->second;
    if (rec.state == State::Error)
        throw std::runtime_error(rec.result ? rec.result->error : std::string("未知错误"));
    if (!rec.result)
        return std::nullopt; // 仍在编译
    return *rec.result;
}

CompileResult CompileManager::resultOfChecked(const package::ModulePath &mp){
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(mp);
    if (it == records_.end())
        return CompileResult{}; // 防御：无记录
    auto &rec = it->second;
    if (rec.state == State::Error)
    {
        std::string msg = rec.result ? rec.result->error : std::string("未知错误");
        throw std::runtime_error(msg);
    }
    if (rec.result)
        return *rec.result;
    return CompileResult{};
}

// ---------------------------------------------------------------------------
// CompileEmit awaiter：等待目标 module 编译完成
// ---------------------------------------------------------------------------
bool CompileManager::CompileEmit::await_ready()
{
    std::lock_guard<std::mutex> lock(mgr->mutex_);
    auto it = mgr->records_.find(target);
    return it == mgr->records_.end() || it->second.state != State::Compiling;
}

bool CompileManager::CompileEmit::await_suspend(CompileTaskHandle caller)
{
    std::lock_guard<std::mutex> lock(mgr->mutex_);
    auto it = mgr->records_.find(target);
    if (it == mgr->records_.end() || it->second.state != State::Compiling)
        return false; // 防御复查：目标已完成 → 不挂起（await_resume 仍会被调用）
    it->second.waiters.push_back(caller);
    return true;
}

void CompileManager::CompileEmit::await_resume()
{
    mgr->resultOfChecked(target); // Error → 抛原错误文本（向导入方传播）
}

void CompileManager::CompileEmit::wait()
{
    {
        std::unique_lock<std::mutex> lock(mgr->mutex_);
        mgr->cv_.wait(lock, [&] {
            auto it = mgr->records_.find(target);
            return it == mgr->records_.end() || it->second.state != State::Compiling;
        });
    }
    mgr->resultOfChecked(target); // Error → 抛原错误文本（调用方 catch → rc 1）
}
} // namespace biuc
