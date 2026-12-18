#include "native_backend.hpp"

#include "mlir_util.hpp" // irMangleModuleName

#include <lsp/json/json.h> // 调试检查 metadata 聚合

#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h"
#include "mlir/Conversion/ConvertToLLVM/ToLLVMPass.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVMPass.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/LLVMIR/Transforms/Passes.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/AsmState.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <cerrno>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#ifndef BIU_RT_INCLUDE_DIR
#error "BIU_RT_INCLUDE_DIR 未定义（CMake 应注入运行时头文件目录）"
#endif

#ifndef BIU_RT_LIBRARY_DIR
#error "BIU_RT_LIBRARY_DIR 未定义（CMake 应注入 libbiu_rt.so 目录）"
#endif

namespace biuc
{
namespace
{
    std::mutex g_targetMutex;
    bool g_targetInitialized = false;

    void ensureNativeTarget()
    {
        std::lock_guard<std::mutex> lock(g_targetMutex);
        if (g_targetInitialized)
            return;
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::InitializeNativeTargetAsmParser();
        g_targetInitialized = true;
    }

    std::string cEscape(const std::string &s)
    {
        std::string out;
        out.reserve(s.size() + 8);
        for (unsigned char c : s)
        {
            if (c == '\\' || c == '"')
            {
                out.push_back('\\');
                out.push_back(static_cast<char>(c));
            }
            else if (c < 0x20 || c >= 0x7f)
            {
                char buf[5];
                std::snprintf(buf, sizeof(buf), "\\%03o", c);
                out += buf;
            }
            else
                out.push_back(static_cast<char>(c));
        }
        return out;
    }

    std::string runTool(const std::vector<std::string> &args, const std::string &what)
    {
        int pipefd[2];
        if (pipe(pipefd) != 0)
            throw std::runtime_error(what + "失败：无法创建管道（" + std::strerror(errno) + "）");
        const pid_t pid = fork();
        if (pid < 0)
        {
            close(pipefd[0]);
            close(pipefd[1]);
            throw std::runtime_error(what + "失败：无法创建子进程（" + std::strerror(errno) + "）");
        }
        if (pid == 0)
        {
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            dup2(pipefd[1], STDERR_FILENO);
            close(pipefd[1]);
            std::vector<char *> argv;
            argv.reserve(args.size() + 1);
            for (const auto &arg : args)
                argv.push_back(const_cast<char *>(arg.c_str()));
            argv.push_back(nullptr);
            execvp(argv[0], argv.data());
            std::fprintf(stderr, "%s: %s\n", argv[0], std::strerror(errno));
            _exit(127);
        }

        close(pipefd[1]);
        std::string output;
        char buffer[4096];
        while (true)
        {
            const ssize_t n = read(pipefd[0], buffer, sizeof(buffer));
            if (n > 0)
                output.append(buffer, static_cast<size_t>(n));
            else if (n == 0)
                break;
            else if (errno != EINTR)
                break;
        }
        close(pipefd[0]);

        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            throw std::runtime_error(what + "失败：\n" + output);
        return output;
    }

    void emitNativeObject(const NativeModule &module, const std::filesystem::path &objectPath,
                          bool debugInfo)
    {
        mlir::DialectRegistry registry;
        registry.insert<mlir::func::FuncDialect>();
        registry.insert<mlir::LLVM::LLVMDialect>();
        registry.insert<mlir::cf::ControlFlowDialect>();
        registry.insert<mlir::scf::SCFDialect>();
        mlir::registerBuiltinDialectTranslation(registry);
        mlir::registerLLVMDialectTranslation(registry);
        mlir::MLIRContext mlirContext(registry);
        mlir::ParserConfig parserConfig(&mlirContext);
        auto parsed = mlir::parseSourceString<mlir::ModuleOp>(
            mlir::StringRef(module.mlir.data(), module.mlir.size()), parserConfig, "compiled.mlir");
        if (!parsed)
            throw std::runtime_error("原生后端：无法解析 module 的 MLIR：" + std::string(module.fullName.begin(), module.fullName.end()));
        mlir::ModuleOp mlirModule = parsed.get();

        mlir::PassManager pm(&mlirContext);
        pm.addPass(mlir::createConvertSCFToCFPass());
        pm.addPass(mlir::createConvertControlFlowToLLVMPass());
        pm.addPass(mlir::createConvertFuncToLLVMPass());
        pm.addPass(mlir::createConvertToLLVMPass());
        // 仅在显式调试构建中 materialize DISubprogram：该 pass 会为 MLIR 文本位置
        // 合成调试作用域，若默认构建也运行会产出 compiled.mlir 行表。
        if (debugInfo)
            pm.addPass(mlir::LLVM::createDIScopeForLLVMFuncOpPass());
        if (mlir::failed(pm.run(mlirModule)) || mlir::failed(mlir::verify(mlirModule)))
            throw std::runtime_error("原生后端：MLIR 降级失败：" + std::string(module.fullName.begin(), module.fullName.end()));

        ensureNativeTarget();
        llvm::LLVMContext llvmContext;
        std::string moduleName(module.fullName.begin(), module.fullName.end());
        auto llvmModule = mlir::translateModuleToLLVMIR(mlirModule.getOperation(), llvmContext, moduleName);
        if (!llvmModule)
            throw std::runtime_error("原生后端：LLVM 翻译失败：" + moduleName);

        const std::string tripleStr = llvm::sys::getDefaultTargetTriple();
        std::string targetError;
        const llvm::Target *target = llvm::TargetRegistry::lookupTarget(tripleStr, targetError);
        if (target == nullptr)
            throw std::runtime_error("原生后端：找不到本机 LLVM 目标：" + targetError);
        llvm::TargetOptions targetOptions;
        auto targetMachine = std::unique_ptr<llvm::TargetMachine>(target->createTargetMachine(
            tripleStr, "generic", "", targetOptions, std::optional<llvm::Reloc::Model>(llvm::Reloc::PIC_)));
        if (!targetMachine)
            throw std::runtime_error("原生后端：无法创建 LLVM TargetMachine");

        llvmModule->setTargetTriple(tripleStr);
        llvmModule->setDataLayout(targetMachine->createDataLayout());

        std::error_code ec;
        llvm::raw_fd_ostream out(objectPath.string(), ec, llvm::sys::fs::OF_None);
        if (ec)
            throw std::runtime_error("原生后端：无法写入对象文件 " + objectPath.string() + "：" + ec.message());
        llvm::legacy::PassManager codegen;
        if (targetMachine->addPassesToEmitFile(codegen, out, nullptr, llvm::CodeGenFileType::ObjectFile))
            throw std::runtime_error("原生后端：本机目标不支持对象文件生成");
        codegen.run(*llvmModule);
        out.flush();
    }

    void writeStartupC(const std::filesystem::path &source,
                       const std::u8string &entryFullName)
    {
        const std::u8string mangled = irMangleModuleName(entryFullName);
        std::string symbol = "biu_module$init$";
        symbol.append(reinterpret_cast<const char *>(mangled.data()), mangled.size());
        std::string moduleName(reinterpret_cast<const char *>(entryFullName.data()), entryFullName.size());
        std::ofstream out(source);
        if (!out.good())
            throw std::runtime_error("无法写入启动文件：" + source.string());
        out << "#include \"startup.h\"\n"
            << "extern biu_ptr module_entry(runtime_ctx *, biu_ptr, biu_ptr) __asm__(\""
            << cEscape(symbol) << "\");\n"
            << "int main(int argc, char **argv) { return biu_runtime_run_module_with_args("
            << "module_entry, \"" << cEscape(moduleName)
            << "\", argc, (const char *const *)argv); }\n";
        if (!out.good())
            throw std::runtime_error("写入启动文件失败：" + source.string());
    }

    // 聚合各 module 的调试检查 metadata：每个 module 的 JSON 是
    //   {"version":1,"functions":[...]}
    // 最终产物只保留一个 version 和合并后的 functions 数组。
    std::string mergeDebugMetadata(const std::vector<NativeModule> &modules)
    {
        lsp::json::Array functions;
        for (const NativeModule &module : modules)
        {
            if (module.debugMetadata.empty())
                continue;
            try
            {
                lsp::json::Value parsed = lsp::json::parse(module.debugMetadata);
                if (!parsed.isObject())
                    throw std::runtime_error("不是 JSON 对象");
                lsp::json::Object &object = parsed.object();
                lsp::json::Value *entries = object.find("functions");
                if (entries == nullptr || !entries->isArray())
                    throw std::runtime_error("缺少 functions 数组");
                for (lsp::json::Value &entry : entries->array())
                    functions.push_back(std::move(entry));
            }
            catch (const std::exception &e)
            {
                throw std::runtime_error("原生链接：调试 metadata 聚合失败（module " +
                                         std::string(module.fullName.begin(), module.fullName.end()) +
                                         "）：" + e.what());
            }
        }
        lsp::json::Object root;
        root.insert("version", 1);
        root.insert("functions", std::move(functions));
        return lsp::json::stringify(root);
    }

    void writeDebugMetadataC(const std::filesystem::path &source, const std::string &json)
    {
        std::ofstream out(source);
        if (!out.good())
            throw std::runtime_error("无法写入调试 metadata 文件：" + source.string());
        out << "const char biu_debug_metadata[] = \"" << cEscape(json) << "\";\n";
        if (!out.good())
            throw std::runtime_error("写入调试 metadata 文件失败：" + source.string());
    }
} // namespace

void linkNativeExecutable(const std::vector<NativeModule> &modules,
                          const std::u8string &entryFullName,
                          const std::filesystem::path &cacheDir,
                          const std::filesystem::path &output,
                          bool debugInfo)
{
    if (modules.empty())
        throw std::runtime_error("原生链接：没有可链接的 module");
    if (output.empty())
        throw std::runtime_error("原生链接：输出路径为空");
    const std::filesystem::path runtimeDir = BIU_RT_LIBRARY_DIR;
    const std::filesystem::path includeDir = BIU_RT_INCLUDE_DIR;
    if (!std::filesystem::is_regular_file(runtimeDir / "libbiu_rt.so"))
        throw std::runtime_error("原生链接：找不到运行时库 " + (runtimeDir / "libbiu_rt.so").string());

    std::error_code ec;
    const std::filesystem::path objectsDir = cacheDir / "objects";
    std::filesystem::create_directories(objectsDir, ec);
    if (ec)
        throw std::runtime_error("原生链接：无法创建对象目录：" + ec.message());

    std::vector<std::filesystem::path> objects;
    for (size_t i = 0; i < modules.size(); ++i)
    {
        std::filesystem::path object = objectsDir / ("module_" + std::to_string(i) + ".o");
        emitNativeObject(modules[i], object, debugInfo);
        objects.push_back(std::move(object));
    }

    const std::filesystem::path startupSource = cacheDir / "startup.c";
    const std::filesystem::path startupObject = cacheDir / "startup.o";
    writeStartupC(startupSource, entryFullName);
    runTool({"cc", "-I" + includeDir.string(), "-fPIC", "-c", startupSource.string(),
             "-o", startupObject.string()},
            "编译可执行启动文件");

    if (debugInfo)
    {
        const std::filesystem::path metadataSource = cacheDir / "debug_metadata.c";
        const std::filesystem::path metadataObject = cacheDir / "debug_metadata.o";
        writeDebugMetadataC(metadataSource, mergeDebugMetadata(modules));
        runTool({"cc", "-fPIC", "-c", metadataSource.string(), "-o", metadataObject.string()},
                "编译调试 metadata");
        objects.push_back(metadataObject);
    }

    std::filesystem::path temp = output;
    temp += ".biu_tmp_" + std::to_string(static_cast<long long>(getpid()));
    std::filesystem::remove(temp, ec);
    std::vector<std::string> linkArgs{"cc", "-o", temp.string()};
    for (const auto &object : objects)
        linkArgs.push_back(object.string());
    linkArgs.push_back(startupObject.string());
    linkArgs.push_back("-L" + runtimeDir.string());
    linkArgs.push_back("-Wl,-rpath," + runtimeDir.string());
    linkArgs.push_back("-lbiu_rt");
    try
    {
        runTool(linkArgs, "链接可执行文件");
    }
    catch (...)
    {
        std::filesystem::remove(temp, ec);
        throw;
    }

    std::filesystem::rename(temp, output, ec);
    if (ec)
    {
        std::filesystem::remove(temp, ec);
        throw std::runtime_error("原生链接：无法写入输出路径 " + output.string() + "：" + ec.message());
    }
}
} // namespace biuc
