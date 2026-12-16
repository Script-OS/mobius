#include "jit_backend.hpp"

#include "mlir_util.hpp" // irMangleModuleName
#include "runtime.h"     // biu_runtime_run_module_with_args

#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h"
#include "mlir/Conversion/ConvertToLLVM/ToLLVMPass.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVMPass.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/ExecutionEngine/ExecutionEngine.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "llvm/ExecutionEngine/Orc/Mangling.h"
#include "llvm/ExecutionEngine/Orc/Shared/ExecutorSymbolDef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/TargetSelect.h"

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef BIU_RT_LIBRARY_DIR
#error "BIU_RT_LIBRARY_DIR 未定义（CMake 应注入运行时库目录）"
#endif

namespace biuc
{
namespace
{
    std::once_flag g_jitTargetOnce;

    void ensureJitTarget()
    {
        std::call_once(g_jitTargetOnce, [] {
            llvm::InitializeNativeTarget();
            llvm::InitializeNativeTargetAsmPrinter();
            llvm::InitializeNativeTargetAsmParser();
        });
    }

    std::string moduleNameText(const std::u8string &name)
    {
        return std::string(reinterpret_cast<const char *>(name.data()), name.size());
    }

    std::string initSymbol(const std::u8string &name)
    {
        return "biu_module$init$" + moduleNameText(irMangleModuleName(name));
    }

    mlir::DialectRegistry jitDialectRegistry()
    {
        mlir::DialectRegistry registry;
        registry.insert<mlir::func::FuncDialect>();
        registry.insert<mlir::LLVM::LLVMDialect>();
        registry.insert<mlir::cf::ControlFlowDialect>();
        registry.insert<mlir::scf::SCFDialect>();
        mlir::registerBuiltinDialectTranslation(registry);
        mlir::registerLLVMDialectTranslation(registry);
        return registry;
    }

    void lowerToLLVM(mlir::ModuleOp module, const std::string &name)
    {
        mlir::PassManager pm(module->getContext());
        pm.addPass(mlir::createConvertSCFToCFPass());
        pm.addPass(mlir::createConvertControlFlowToLLVMPass());
        pm.addPass(mlir::createConvertFuncToLLVMPass());
        pm.addPass(mlir::createConvertToLLVMPass());
        if (mlir::failed(pm.run(module)) || mlir::failed(mlir::verify(module)))
            throw std::runtime_error("JIT：MLIR 降级失败：" + name);
    }
} // namespace

int runJitModules(const std::vector<NativeModule> &modules,
                  const std::u8string &entryName,
                  const std::vector<std::string> &args)
{
    if (modules.empty())
        throw std::runtime_error("JIT：没有可执行的 module");

    const std::filesystem::path runtimeLibrary =
        std::filesystem::path(BIU_RT_LIBRARY_DIR) / "libbiu_rt.so";
    if (!std::filesystem::is_regular_file(runtimeLibrary))
        throw std::runtime_error("JIT：找不到运行时库：" + runtimeLibrary.string());

    ensureJitTarget();

    // 所有 module 共用上下文；引擎与 module 都在运行期调用返回前保持存活，避免
    // ExecutionEngine 销毁后仍被模块入口/import 引用。
    mlir::MLIRContext context(jitDialectRegistry());
    std::vector<mlir::OwningOpRef<mlir::ModuleOp>> mlirModules;
    std::vector<std::unique_ptr<mlir::ExecutionEngine>> engines;
    std::map<std::string, void *> moduleInitSymbols; // 已解析的 module init → JIT 地址
    void *entry = nullptr;

    std::vector<llvm::StringRef> sharedLibs;

    for (const NativeModule &module : modules)
    {
        const std::string name = moduleNameText(module.fullName);
        mlir::ParserConfig parserConfig(&context);
        auto parsed = mlir::parseSourceString<mlir::ModuleOp>(
            llvm::StringRef(module.mlir.data(), module.mlir.size()),
            parserConfig, "jit_" + name + ".mlir");
        if (!parsed)
            throw std::runtime_error("JIT：无法解析 module 的 MLIR：" + name);
        mlir::ModuleOp moduleOp = parsed.get();
        lowerToLLVM(moduleOp, name);

        std::string runtimePath = runtimeLibrary.string();
        sharedLibs.clear();
        sharedLibs.emplace_back(runtimePath);
        mlir::ExecutionEngineOptions options;
        options.jitCodeGenOptLevel = llvm::CodeGenOptLevel::None;
        options.sharedLibPaths = sharedLibs;

        auto engineOr = mlir::ExecutionEngine::create(moduleOp, options);
        if (!engineOr)
            throw std::runtime_error("JIT：无法创建执行引擎：" + llvm::toString(engineOr.takeError()));
        std::unique_ptr<mlir::ExecutionEngine> engine = std::move(*engineOr);

        // 运行时 C 符号由共享库解析；被依赖 module 的 init 是 JIT 产物，逐个注册。
        engine->registerSymbols([&](llvm::orc::MangleAndInterner interner) {
            llvm::orc::SymbolMap map;
            for (const auto &[symbol, address] : moduleInitSymbols)
                map[interner(symbol)] = llvm::orc::ExecutorSymbolDef(
                    llvm::orc::ExecutorAddr::fromPtr(address), llvm::JITSymbolFlags::Exported);
            return map;
        });

        const std::string symbol = initSymbol(module.fullName);
        auto address = engine->lookup(symbol);
        if (!address)
            throw std::runtime_error("JIT：无法查找入口 " + symbol + "：" + llvm::toString(address.takeError()));
        void *initAddress = address.get();
        moduleInitSymbols[symbol] = initAddress;
        if (module.fullName == entryName)
            entry = initAddress;

        mlirModules.push_back(std::move(parsed));
        engines.push_back(std::move(engine));
    }

    if (entry == nullptr)
        throw std::runtime_error("JIT：找不到入口 module：" + moduleNameText(entryName));

    std::vector<const char *> argv;
    argv.reserve(args.size());
    for (const std::string &arg : args)
        argv.push_back(arg.c_str());
    const char *const *argvPtr = argv.empty() ? nullptr : argv.data();

    return biu_runtime_run_module_with_args(
        reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(entry),
        moduleNameText(entryName).c_str(),
        static_cast<int>(args.size()), argvPtr);
}
} // namespace biuc
