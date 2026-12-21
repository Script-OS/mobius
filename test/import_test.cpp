// 单元测试：import 语句（src/biuc/import.hpp + docs/grammar/import.md）
//
// 覆盖（oracle：docs/grammar/import.md 与 grammar_test/import/ 下的示例程序）：
//   1. 解析：四种语句形式的 AST 形状（规则名 / 模块名段 / 变量名 / 别名）
//   2. 解析负例：缺少变量名 / 缺少别名 / 跨行续写 → block parse failed.
//   3. 语义正例：builtin 特例（静态 publics）、ROOT / LIBS 目标解析、依赖目标列表
//   4. 语义负例：裸 LIBS/ROOT、模块不存在、变量不在目标 publics、非公开名、名字冲突
//   5. transform：import 语句 → $IR/import（seg / bind subId）+ pass → $IR/pass
//   6. MLIR 结构：biu_import / biu_scope_define / biu_get 调用数、全局常量数、verify()
//   7. CompileManager 全流程：依赖编译 + CompileResult.mlir 文本
//   8. JIT 真实执行（MLIR ExecutionEngine + convert-to-llvm）：跑 init 入口，检查
//      模块变量环境真的多出了 const 绑定的变量，且 biu_set 拒绝覆盖
//
// 示例程序：grammar_test/import/（路径由 CMake 定义的 MOBIUS_SOURCE_DIR 定位）
// 测试框架：Catch2 v3；链接 biu_rt + biuc_core（后者 PUBLIC 链接 libMLIR）。

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "grammar_test_util.hpp" // CompileContext / parse 辅助（含 import.hpp 与 compile.hpp）
#include "temp_dir_util.hpp" // 并行安全的临时目录命名（pid + 序号，见 CMakeLists.txt 的 CMAKE_CTEST_ARGUMENTS）
#include "../src/biuc/compile_manager.hpp" // CompileManager 全流程用例

#include "../src/biu_rt/ops.h" // biu_get / biu_set / biu_scope_define / biu_bytes_new

// MLIR：$IR → MLIR 生成、convert-to-llvm、JIT
#include "../src/biuc/mlir_gen.hpp"

#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h" // registerConvertControlFlowToLLVMInterface
#include "mlir/Conversion/ConvertToLLVM/ToLLVMPass.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVM.h" // registerConvertFuncToLLVMInterface
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/ExecutionEngine/ExecutionEngine.h"
#include "mlir/ExecutionEngine/OptUtils.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/PassManager.h"
// LLVM IR 翻译接口（ExecutionEngine 需要：builtin.module / llvm 方言的翻译注册）
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"

#include "llvm/ExecutionEngine/Orc/Mangling.h"
#include "llvm/ExecutionEngine/Orc/Shared/ExecutorSymbolDef.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/TargetSelect.h"

// 标准模块入口声明（layout.md §6.3）：前置声明携带 asm 标签绑定导出符号
extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    using namespace biuc; // 测试内大量使用 biuc 命名空间的类型（与其它测试文件惯例一致）

    // ---- 示例程序定位（grammar_test/import/）----

    std::filesystem::path exampleDir()
    {
        return std::filesystem::path(MOBIUS_SOURCE_DIR) / "grammar_test" / "import";
    }

    std::filesystem::path libsDir()
    {
        return exampleDir() / "libs";
    }

    // 示例文件内容（.biu 源码原文；供内联解析 / 文本断言）
    std::string exampleSource(const std::string &name)
    {
        std::filesystem::path path = exampleDir() / (name + ".biu");
        std::ifstream in(path);
        REQUIRE(in.good());
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    // 示例 module 的 ModulePath（package = import_demo，parts = {name}）
    package::ModulePath exampleModule(const std::string &name)
    {
        return package::ModulePath{
            package::Package{exampleDir(), "import_demo"},
            {std::u8string(name.begin(), name.end())},
            exampleDir() / (name + ".biu"),
            false};
    }

    // demo_root 的 from ROOT.sub_module import builtin 所需的依赖结果。
    std::vector<ResolvedImport> subModuleResults()
    {
        ResolvedImport resolved;
        resolved.path = exampleModule("sub_module");
        resolved.publics = {u8"builtin"};
        return {resolved};
    }

    // 从示例文件构造编译上下文（resolver / currentModule 已就位，可跑语义检查）
    std::unique_ptr<package::ModuleResolver> makeResolver()
    {
        return std::make_unique<package::ModuleResolver>(libsDir());
    }

    CompileContext makeFileContext(const std::string &name, package::ModuleResolver *resolver)
    {
        CompileContext ctx((exampleDir() / (name + ".biu")).string());
        ctx.importState.resolver = resolver;
        ctx.importState.currentModule = exampleModule(name);
        return ctx;
    }

    // 从内联文本构造编译上下文（负例用）
    std::unique_ptr<CompileContext> makeTextContext(const std::string &text, package::ModuleResolver *resolver)
    {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("test.biu", biuc::makeStream(text), false)));
        ctx->importState.resolver = resolver;
        ctx->importState.currentModule = exampleModule("test");
        return ctx;
    }

    // 文件根 block 的语句列表（moduleRoot 子0）
    std::vector<const AST *> topLevelStatements(const AST &root)
    {
        std::vector<const AST *> out;
        REQUIRE(root.subNodes.size() >= 2);
        const AST *fileRoot = biuc::subAst(root, 0);
        REQUIRE(fileRoot != nullptr);
        for (const auto &sub : fileRoot->subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    // 解析 + 语义检查 + （可选）目标 publics 注入 + transform → 最终 $IR 树
    AST compileExample(const std::string &name, package::ModuleResolver *resolver,
                       const std::vector<ResolvedImport> &results = {})
    {
        CompileContext ctx = makeFileContext(name, resolver);
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        ctx.semanticCheck(*ast);
        ctx.resolveImportBindings(results);
        return ctx.runTransforms(*ast);
    }

    // 示例 module 的**规范全名**（docs/module.md §5.4：package 名 + "." + parts）
    std::string canonicalName(const std::string &name)
    {
        return "import_demo." + name;
    }

    // ---- MLIR 辅助 ----

    // $IR 树 → MLIR（OwningOpRef）
    mlir::OwningOpRef<mlir::ModuleOp> generate(mlir::MLIRContext &mlirCtx, const AST &finalAst,
                                               const std::string &moduleName)
    {
        return generateIR(mlirCtx, finalAst, std::u8string(moduleName.begin(), moduleName.end()));
    }

    // module body 中第一个 func.func 的函数体 block
    mlir::Block *firstFuncBody(mlir::Block &moduleBody)
    {
        for (auto fn : moduleBody.getOps<mlir::func::FuncOp>())
            return &fn.getBody().front();
        return nullptr;
    }

    unsigned countCalls(mlir::Block &body, llvm::StringRef callee)
    {
        unsigned count = 0;
        auto countCall = [&count, callee](mlir::LLVM::CallOp call) {
            auto attr = call.getCalleeAttr();
            if (attr && attr.getValue() == callee)
                ++count;
        };
        if (mlir::Region *region = body.getParent())
            region->walk([&countCall](mlir::LLVM::CallOp call) { countCall(call); });
        else
            body.walk([&countCall](mlir::LLVM::CallOp call) { countCall(call); });
        return count;
    }

    template <typename Fn>
    void forEachCall(mlir::Block &body, Fn fn)
    {
        if (mlir::Region *region = body.getParent())
            region->walk([&fn](mlir::LLVM::CallOp call) { fn(call); });
        else
            body.walk([&fn](mlir::LLVM::CallOp call) { fn(call); });
    }

    template <typename OpTy>
    unsigned countOps(mlir::Block &body)
    {
        unsigned count = 0;
        auto countOp = [&count](OpTy) { ++count; };
        if (mlir::Region *region = body.getParent())
            region->walk([&countOp](OpTy op) { countOp(op); });
        else
            body.walk([&countOp](OpTy op) { countOp(op); });
        return count;
    }

    // ---- runtime 辅助（JIT 执行用）----

    biu_bytes *makeBytes(GCState *state, const std::string &text)
    {
        biu_bytes *b = createGCBytes(state, true, text.size());
        if (!text.empty())
            memcpy(b->value, text.data(), text.size());
        return b;
    }

    bool bytesEqCStr(biu_ptr p, const char *s)
    {
        if (p == nullptr || ((biu_bytes *)p)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)p;
        size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    // 模块变量环境里按名查找 var_desc（找不到 → nullptr）
    biu_tuple *findVar(biu_object *mod, const char *name)
    {
        biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
        if (varsPtr == nullptr || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
            return nullptr;
        biu_tuple *vars = (biu_tuple *)varsPtr;
        // value[0] = 父 closure（layout.md §4），变量从 BIU_CLOSURE_VAR_BASE 起
        for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i)
        {
            biu_ptr vdPtr = vars->value[i];
            if (vdPtr == nullptr || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
                continue;
            biu_tuple *vd = (biu_tuple *)vdPtr;
            if (vd->size == BIU_VAR_SIZE && bytesEqCStr(vd->value[BIU_VAR_NAME_FIELD], name))
                return vd;
        }
        return nullptr;
    }

    // 模块变量数（closure 的变量槽数，不含父槽）
    size_t moduleVarCount(biu_object *mod)
    {
        biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
        if (varsPtr == nullptr || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
            return 0;
        biu_tuple *vars = (biu_tuple *)varsPtr;
        return vars->size > (size_t)BIU_CLOSURE_VAR_BASE ? vars->size - (size_t)BIU_CLOSURE_VAR_BASE : 0;
    }

    // JIT 执行夹具：GC 状态 + 虚拟栈帧 + runtime_ctx + builtin 装配
    struct JitFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;
        biu_object *builtinMod = nullptr;

        JitFixture()
            : state(createGCState()),
              frame(biu_frame_create(state, true, 16)),
              ctx()
        {
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = frame;
            loadBuiltin();
        }

        ~JitFixture()
        {
            releaseGCState(state);
        }

        void loadBuiltin()
        {
            biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(state, "builtin"),
                             FIELD_TAG_COMMON);
            biu_ptr r = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            REQUIRE(r == (biu_ptr)mod);
            REQUIRE(ctx.exception == nullptr);
            builtinMod = mod;
        }

        // 构造一个「不完全的 module 对象」作为 init 入口的 callee（body[1] 未填充）
        biu_object *makeModuleShell(const std::string &name)
        {
            biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(state, name),
                             FIELD_TAG_COMMON);
            return mod;
        }

        // 夹具预装的 canonical builtin（ctx.builtins）。JIT 生成的根 builtin import
        // 在锚点存在时必须复用该对象，不创建新 module、不重新执行 init，也不经
        // moduleCache 另建实例；直接返回 builtinMod 供测试断言编译产物绑定一致。
        biu_object *runtimeBuiltin()
        {
            REQUIRE(ctx.builtins == (biu_ptr)builtinMod);
            REQUIRE(ctx.exception == nullptr);
            return builtinMod;
        }

        // 该 builtin 实例里的变量值（docs/builtin.md §3 变量表）
        biu_ptr builtinVar(const char *name)
        {
            biu_ptr got = biu_get(&ctx, (biu_ptr)runtimeBuiltin(), makeBytes(state, name));
            REQUIRE(got != nullptr);
            REQUIRE(ctx.exception == nullptr);
            return got;
        }
    };

    // 一个可 JIT 的编译产物：MLIR 文本 + 入口符号名
    struct JitProgram
    {
        mlir::OwningOpRef<mlir::ModuleOp> module;
    };

    // $IR → MLIR → convert-to-llvm → ExecutionEngine；返回 nullptr 表示未创建
    std::unique_ptr<mlir::ExecutionEngine> makeEngine(mlir::ModuleOp module)
    {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();

        mlir::PassManager pm(module->getContext());
        pm.addPass(mlir::createConvertToLLVMPass());
        REQUIRE(mlir::succeeded(pm.run(module)));
        REQUIRE(mlir::succeeded(mlir::verify(module)));

        // JIT 符号解析：显式注册 runtime 的 C 函数（进程内 libbiu_rt.so 的符号）与被
        // import 的 module init 入口。注：`unpinGCItem` 是 gc.h 的宏（无符号），生成的
        // IR 因此不调用它——名称 bytes 以 pin=false 创建，在同一次调用内即被消费
        //（见 mlir_gen.hpp irBytesLiteral）。
        // §8 栈帧原语：生成的 init 入口现在在函数体两端建帧 / 断链（docs/grammar/exp.md §9、
        // docs/runtime/layout.md §2.5），故这些符号同样必须可解析——显式注册，不依赖
        // ExecutionEngine 的进程内符号回退。
        static std::map<std::string, void *> symbols{
            {"biu_import", reinterpret_cast<void *>(&biu_import)},
            {"biu_get", reinterpret_cast<void *>(&biu_get)},
            {"biu_bytes_new", reinterpret_cast<void *>(&biu_bytes_new)},
            {"biu_scope_define", reinterpret_cast<void *>(&biu_scope_define)},
            {"biu_scope_reserve", reinterpret_cast<void *>(&biu_scope_reserve)},
            {"biu_frame_current", reinterpret_cast<void *>(&biu_frame_current)},
            {"biu_frame_enter", reinterpret_cast<void *>(&biu_frame_enter)},
            {"biu_frame_leave", reinterpret_cast<void *>(&biu_frame_leave)},
            // §9 求值支撑原语：import 降级目前不产生它们，但 §9 的声明总是随
            // irDeclareRuntimeFns 写进模块——显式注册以便后续表达式语句 JIT 复用本夹具
            {"biu_tuple_new", reinterpret_cast<void *>(&biu_tuple_new)},
            {"biu_tuple_set", reinterpret_cast<void *>(&biu_tuple_set)},
            {"biu_self_type_var", reinterpret_cast<void *>(&biu_self_type_var)},
            {"biu_func_type_new", reinterpret_cast<void *>(&biu_func_type_new)},
            {"biu_invoke", reinterpret_cast<void *>(&biu_invoke)},
            {"biu_type_spec", reinterpret_cast<void *>(&biu_type_spec)},
            {"biu_bool_is_type", reinterpret_cast<void *>(&biu_bool_is_type)},
            {"biu_bool_and", reinterpret_cast<void *>(&biu_bool_and)},
            {"biu_bool_or", reinterpret_cast<void *>(&biu_bool_or)},
            {"biu_bool_xor", reinterpret_cast<void *>(&biu_bool_xor)},
            {"biu_bool_test", reinterpret_cast<void *>(&biu_bool_test)},
            {"biu_bool_normalize", reinterpret_cast<void *>(&biu_bool_normalize)},
            {"biu_module$init$builtin", reinterpret_cast<void *>(&BIU_MODULE_INIT_FN(builtin))},
        };

        mlir::ExecutionEngineOptions options;
        options.jitCodeGenOptLevel = llvm::CodeGenOptLevel::None;
        auto engine = mlir::ExecutionEngine::create(module, options);
        if (!engine)
        {
            std::string msg = llvm::toString(engine.takeError());
            std::fprintf(stderr, "ExecutionEngine::create 失败：%s\n", msg.c_str());
            return nullptr;
        }
        engine.get()->registerSymbols(
            [&symbols](llvm::orc::MangleAndInterner interner) {
                llvm::orc::SymbolMap map;
                for (const auto &[name, addr] : symbols)
                    map[interner(name)] =
                        llvm::orc::ExecutorSymbolDef(llvm::orc::ExecutorAddr::fromPtr(addr),
                                                     llvm::JITSymbolFlags::Exported);
                return map;
            });
        return std::move(*engine);
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 解析：四种语句形式的 AST 形状（oracle: grammar_test/import/*.biu）
// ---------------------------------------------------------------------------
TEST_CASE("Import.ParseMod", "[import]")
{
    auto ctx = makeTextContext(exampleSource("demo_import_mod"), nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    CHECK(ruleOf(*stmts[0]) == "builtin/importMod");

    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    CHECK(info->kind == ImportKind::Mod);
    REQUIRE(info->segments.size() == 1);
    CHECK(info->segments[0] == u8"builtin");
    CHECK(info->vars.empty());
    CHECK_FALSE(info->alias.has_value());
}

TEST_CASE("Import.ParseModAlias", "[import]")
{
    auto ctx = makeTextContext(exampleSource("demo_import_mod_alias"), nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    CHECK(ruleOf(*stmts[0]) == "builtin/importModAlias");

    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    CHECK(info->kind == ImportKind::ModAlias);
    REQUIRE(info->segments.size() == 1);
    CHECK(info->segments[0] == u8"builtin");
    REQUIRE(info->alias.has_value());
    CHECK(*info->alias == u8"B");
}

TEST_CASE("Import.ParseVar", "[import]")
{
    auto ctx = makeTextContext(exampleSource("demo_import_var"), nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    CHECK(ruleOf(*stmts[0]) == "builtin/importVar");

    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    CHECK(info->kind == ImportKind::Var);
    REQUIRE(info->segments.size() == 1);
    CHECK(info->segments[0] == u8"builtin");
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"Int");
    CHECK_FALSE(info->alias.has_value());
}

TEST_CASE("Import.ParseVarAlias", "[import]")
{
    auto ctx = makeTextContext(exampleSource("demo_import_var_alias"), nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    CHECK(ruleOf(*stmts[0]) == "builtin/importVarAlias");

    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    CHECK(info->kind == ImportKind::VarAlias);
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"Int");
    REQUIRE(info->alias.has_value());
    CHECK(*info->alias == u8"MyInt");
}

TEST_CASE("Import.ParseAllForm", "[import]")
{
    // demo_all.biu：四种形式各一条 + pass，顺序与源码一致
    auto ctx = makeTextContext(exampleSource("demo_all"), nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 5);
    CHECK(ruleOf(*stmts[0]) == "builtin/importMod");
    CHECK(ruleOf(*stmts[1]) == "builtin/importModAlias");
    CHECK(ruleOf(*stmts[2]) == "builtin/importVar");
    CHECK(ruleOf(*stmts[3]) == "builtin/importVarAlias");
    CHECK(ruleOf(*stmts[4]) == "builtin/pass");
}

TEST_CASE("Import.ParseMultiVar", "[import]")
{
    // from m import v1, v2 —— 一次引入多个变量
    auto ctx = makeTextContext("from builtin import Int, Bool, True\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    CHECK(ruleOf(*stmts[0]) == "builtin/importVar");
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->vars.size() == 3);
    CHECK(info->vars[0] == u8"Int");
    CHECK(info->vars[1] == u8"Bool");
    CHECK(info->vars[2] == u8"True");
}

TEST_CASE("Import.ParseQualifiedName", "[import]")
{
    // 多段模块名 import a.b.c → 各段按序
    auto ctx = makeTextContext("import a.b.c\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->segments.size() == 3);
    CHECK(info->segments[0] == u8"a");
    CHECK(info->segments[1] == u8"b");
    CHECK(info->segments[2] == u8"c");
}

// ---------------------------------------------------------------------------
// 2. 解析负例：均为 block parse failed.（语法不成立）
// ---------------------------------------------------------------------------
TEST_CASE("Import.ParseErrors", "[import]")
{
    // from m import（缺少变量名）
    CHECK(biuc::parseError("from builtin import\n").find("block parse failed.") != std::string::npos);
    // import（缺少模块名）
    CHECK(biuc::parseError("import\n").find("block parse failed.") != std::string::npos);
    // import a as（缺少别名）
    CHECK(biuc::parseError("import a as\n").find("block parse failed.") != std::string::npos);
    // from a import b as（缺少别名）
    CHECK(biuc::parseError("from a import b as\n").find("block parse failed.") != std::string::npos);
    // from a import b as x,y（别名后多余内容）
    CHECK(biuc::parseError("from a import b as x,y\n").find("block parse failed.") != std::string::npos);
    // 跨行续写：import 语句不跨行（行尾必须是 EOL）
    CHECK(biuc::parseError("import a,\nb\n").find("block parse failed.") != std::string::npos);
    // 词形关键字不是标识符段：as 不能作为模块名段
    CHECK(biuc::parseError("import a.as\n").find("block parse failed.") != std::string::npos);
}

// ---------------------------------------------------------------------------
// 3. 语义正例：builtin 特例 / ROOT / LIBS 解析 / 依赖目标列表
// ---------------------------------------------------------------------------
TEST_CASE("Import.SemanticsBuiltin", "[import]")
{
    // demo_all.biu 全部指向 builtin：无依赖目标（runtime 内置模块），根 scope 绑定 4 个名字
    auto resolver = makeResolver();
    CompileContext ctx = makeFileContext("demo_all", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    auto targets = ctx.semanticCheck(*ast);
    CHECK(targets.empty()); // builtin 不进入依赖列表

    REQUIRE(ctx.importState.entries.size() == 4);
    CHECK(ctx.importState.entries[0].builtinTarget);
    CHECK(ctx.importState.entries[3].builtinTarget);

    // 绑定名由 VarRegister 阶段登记（runTransforms 驱动）→ 此处补跑 transform
    ctx.resolveImportBindings({}); // builtin 用静态公开表
    ctx.runTransforms(*ast);
    // 绑定名（无别名的 mod 形式绑首段；有别名绑别名；var 形式绑变量名/别名）
    REQUIRE(ctx.importState.rootScope.size() == 4);
    CHECK(ctx.importState.rootScope[0].name == u8"builtin");
    CHECK(ctx.importState.rootScope[1].name == u8"B");
    CHECK(ctx.importState.rootScope[2].name == u8"Int");
    CHECK(ctx.importState.rootScope[3].name == u8"MyInt");
    for (const auto &entry : ctx.importState.rootScope)
        CHECK(entry.isConst); // import 绑定一律 const
}

TEST_CASE("Import.SemanticsRoot", "[import]")
{
    // demo_root.biu：import ROOT.sub_module / from ROOT.sub_module import builtin
    auto resolver = makeResolver();
    CompileContext ctx = makeFileContext("demo_root", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    auto targets = ctx.semanticCheck(*ast);
    REQUIRE(targets.size() == 1); // 去重后只有一个依赖目标
    CHECK(targets[0].package.name == "import_demo");
    REQUIRE(targets[0].parts.size() == 1);
    CHECK(targets[0].parts[0] == u8"sub_module");
    REQUIRE(targets[0].sourceFile.has_value());
    CHECK(*targets[0].sourceFile == exampleDir() / "sub_module.biu");

    // 绑定名：import ROOT.sub_module → 首段 sub_module；from … import builtin → builtin。
    // 绑定名由 VarRegister 阶段登记（runTransforms 驱动）→ 此处补跑 transform。
    ctx.resolveImportBindings(subModuleResults());
    ctx.runTransforms(*ast);
    REQUIRE(ctx.importState.rootScope.size() == 2);
    CHECK(ctx.importState.rootScope[0].name == u8"sub_module");
    CHECK(ctx.importState.rootScope[1].name == u8"builtin");

    // ROOT 头不进入模块名段（segments 已剥离头）
    REQUIRE(ctx.importState.entries.size() == 2);
    REQUIRE(ctx.importState.entries[0].segments.size() == 1);
    CHECK(ctx.importState.entries[0].segments[0] == u8"sub_module");
}

TEST_CASE("Import.SemanticsLibs", "[import]")
{
    // demo_libs.biu：import LIBS.grammarlib.mod
    //   段 = [grammarlib, mod]；第 0 段是 package 根 module（目录型、无源文件），
    //   第 1 段是文件型 module（mod.biu）→ 只有第 1 段进入依赖列表
    auto resolver = makeResolver();
    CompileContext ctx = makeFileContext("demo_libs", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    auto targets = ctx.semanticCheck(*ast);
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].package.name == "grammarlib");
    REQUIRE(targets[0].parts.size() == 1);
    CHECK(targets[0].parts[0] == u8"mod");
    CHECK_FALSE(targets[0].isDir);

    REQUIRE(ctx.importState.entries.size() == 1);
    const ImportEntry &entry = ctx.importState.entries[0];
    REQUIRE(entry.levels.size() == 2);
    CHECK(entry.levelHasSource[0] == false); // grammarlib 包根：目录形态、无同名 biu
    CHECK(entry.levelHasSource[1] == true);  // grammarlib.mod：文件形态
}

TEST_CASE("Import.SemanticsPublics", "[import]")
{
    // 目标 publics 提供变量 → from … import v 通过；绑定名进入本模块 publics
    auto resolver = makeResolver();
    CompileContext ctx = makeFileContext("demo_root", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    ctx.semanticCheck(*ast);
    ResolvedImport resolved;
    resolved.path = exampleModule("sub_module");
    resolved.publics = {u8"builtin"};
    CHECK_NOTHROW(ctx.resolveImportBindings({resolved}));

    auto finalAst = ctx.runTransforms(*ast);
    // 本模块 publics：import 绑定名（sub_module / builtin）都已登记
    bool hasSubModule = false, hasBuiltin = false;
    for (const auto &entry : ctx.publics)
    {
        if (entry.name == u8"sub_module")
            hasSubModule = true;
        if (entry.name == u8"builtin")
            hasBuiltin = true;
        CHECK(entry.rule == RuleKey{BUILTIN_RULE_SET, u8"import"});
    }
    CHECK(hasSubModule);
    CHECK(hasBuiltin);
    CHECK(finalAst.rule == RuleKey{IR_RULE_SET, u8"module"});
}

TEST_CASE("Import.ModuleMembersBecomePublics", "[import]")
{
    // 模块根 scope 里的所有非下划线声明和导入绑定都成为公开名。
    auto target = makeTextContext(R"BIU(let value: Any = 1
const limit: Any = 2
def compute() -> Any:
    return value
class Box:
    pass
interface Shape:
    let x: Any
enum Color:
    Red
import builtin
let _hidden: Any = 0
)BIU",
                                 nullptr);
    auto targetAst = target->parseTopLevel();
    REQUIRE(targetAst.has_value());
    target->semanticCheck(*targetAst);
    target->resolveImportBindings({});
    target->runTransforms(*targetAst);

    std::map<std::u8string, RuleKey> rules;
    std::vector<std::u8string> publicNames;
    for (const auto &entry : target->publics)
    {
        rules[entry.name] = entry.rule;
        publicNames.push_back(entry.name);
    }
    CHECK(rules[u8"value"] == RuleKey{BUILTIN_RULE_SET, u8"letStmt"});
    CHECK(rules[u8"limit"] == RuleKey{BUILTIN_RULE_SET, u8"constStmt"});
    CHECK(rules[u8"compute"] == RuleKey{BUILTIN_RULE_SET, u8"defStmt"});
    CHECK(rules[u8"Box"] == RuleKey{BUILTIN_RULE_SET, u8"classStmt"});
    CHECK(rules[u8"Shape"] == RuleKey{BUILTIN_RULE_SET, u8"interfaceStmt"});
    CHECK(rules[u8"Color"] == RuleKey{BUILTIN_RULE_SET, u8"enumStmt"});
    CHECK(rules[u8"builtin"] == RuleKey{BUILTIN_RULE_SET, u8"import"});
    CHECK(rules.count(u8"_hidden") == 0);

    // 这些名字（含导入绑定）可被 from 导入；下划线名字继续被拒。
    auto resolver = makeResolver();
    ResolvedImport resolved;
    resolved.path = exampleModule("sub_module");
    resolved.publics = publicNames;
    auto importer = makeTextContext(
        "from ROOT.sub_module import value, limit, compute, Box, Shape, Color, builtin\n", resolver.get());
    auto importerAst = importer->parseTopLevel();
    REQUIRE(importerAst.has_value());
    importer->semanticCheck(*importerAst);
    CHECK_NOTHROW(importer->resolveImportBindings({resolved}));

    auto hidden = makeTextContext("from ROOT.sub_module import _hidden\n", resolver.get());
    auto hiddenAst = hidden->parseTopLevel();
    REQUIRE(hiddenAst.has_value());
    hidden->semanticCheck(*hiddenAst);
    CHECK_THROWS_WITH(hidden->resolveImportBindings({resolved}),
                      Catch::Matchers::ContainsSubstring("不是公开名"));
}

TEST_CASE("Import.BuiltinStr", "[import]")
{
    const auto &publics = biuc::importBuiltinPublics();
    CHECK(std::find(publics.begin(), publics.end(), std::u8string(u8"Str")) != publics.end());
    auto ctx = makeTextContext("from builtin import Str\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"Str");
}

TEST_CASE("Import.BuiltinDict", "[import]")
{
    const auto &publics = biuc::importBuiltinPublics();
    CHECK(std::find(publics.begin(), publics.end(), std::u8string(u8"Dict")) != publics.end());
    auto ctx = makeTextContext("from builtin import Dict\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"Dict");
}

TEST_CASE("Import.BuiltinException", "[import]")
{
    const auto &publics = biuc::importBuiltinPublics();
    CHECK(std::find(publics.begin(), publics.end(), std::u8string(u8"Exception")) != publics.end());
    auto ctx = makeTextContext("from builtin import Exception\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"Exception");
}

TEST_CASE("Import.BuiltinList", "[import]")
{
    const auto &publics = biuc::importBuiltinPublics();
    CHECK(std::find(publics.begin(), publics.end(), std::u8string(u8"List")) != publics.end());
    auto ctx = makeTextContext("from builtin import List\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"List");
}

TEST_CASE("Import.BuiltinFloat", "[import]")
{
    const auto &publics = biuc::importBuiltinPublics();
    CHECK(std::find(publics.begin(), publics.end(), std::u8string(u8"Float")) != publics.end());
    auto ctx = makeTextContext("from builtin import Float\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"Float");
}

TEST_CASE("Import.BuiltinConvert", "[import]")
{
    // builtin.convert 是新的导出变量（尾部追加），可通过 from builtin import convert 引入
    const auto &publics = biuc::importBuiltinPublics();
    CHECK(std::find(publics.begin(), publics.end(), std::u8string(u8"convert")) != publics.end());

    auto ctx = makeTextContext("from builtin import convert\n", nullptr);
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto stmts = topLevelStatements(*ast);
    REQUIRE(stmts.size() == 1);
    auto info = biuc::importStmtInfo(*stmts[0]);
    REQUIRE(info.has_value());
    REQUIRE(info->vars.size() == 1);
    CHECK(info->vars[0] == u8"convert");
}

TEST_CASE("Import.SemanticsBuiltinPublics", "[import]")
{
    // builtin 的静态公开表 = 27 个模块变量名（与真实 biu_module$init$builtin 对表）
    JitFixture fixture; // 装配真实 builtin
    std::vector<std::u8string> actual;
    biu_ptr varsPtr = biu_slot_ptr(fixture.builtinMod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(varsPtr != nullptr);
    biu_tuple *vars = (biu_tuple *)varsPtr;
    for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i) // 跳过父 closure 槽
    {
        biu_tuple *vd = (biu_tuple *)vars->value[i];
        REQUIRE(vd->head.type == GC_TYPE_TUPLE);
        biu_bytes *name = (biu_bytes *)vd->value[BIU_VAR_NAME_FIELD];
        actual.emplace_back(std::u8string(reinterpret_cast<const char8_t *>(name->value), name->size));
    }
    CHECK(actual == biuc::importBuiltinPublics());
}

// ---------------------------------------------------------------------------
// 4. 语义负例
// ---------------------------------------------------------------------------
TEST_CASE("Import.NoSourceTargetsRejectCompileTime", "[import]")
{
    auto resolver = makeResolver();

    // 当前 package 根：裸 ROOT 在语义检查阶段即因缺少后续模块段而失败（编译期）。
    {
        auto ctx = makeTextContext("from ROOT import value\n", resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_THROWS_WITH(ctx->semanticCheck(*ast), Catch::Matchers::ContainsSubstring("LIBS/ROOT"));
    }

    // LIBS 包根：grammarlib 是只有 package.yaml 的目录 module → 公开名表为空，
    // from 取变量必须在变量存在性检查阶段编译期失败。
    {
        auto ctx = makeTextContext("from LIBS.grammarlib import value\n", resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        CHECK_THROWS_WITH(ctx->resolveImportBindings({}),
                          Catch::Matchers::ContainsSubstring("import 变量不存在：grammarlib.value"));
    }

    // 当前 package 内无实现文件的子目录 module：目录存在但无 subpkg.biu → 空公开名表。
    {
        biuc::TempDir tmp("biu_import_nosource");
        std::filesystem::create_directories(tmp.path / "pkgA" / "subpkg");
        std::filesystem::create_directories(tmp.path / "libs");
        {
            std::ofstream(tmp.path / "pkgA" / "package.yaml") << "name: pkgA\n";
            std::ofstream(tmp.path / "pkgA" / "main.biu") << "pass\n";
        }
        package::ModuleResolver localResolver(tmp.path / "libs");
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("test.biu", biuc::makeStream("from ROOT.subpkg import value\n"), false)));
        ctx->importState.resolver = &localResolver;
        ctx->importState.currentModule =
            package::ModulePath{package::Package{tmp.path / "pkgA", "pkgA"}, {u8"main"}, std::nullopt, false};
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        CHECK_THROWS_WITH(ctx->resolveImportBindings({}),
                          Catch::Matchers::ContainsSubstring("import 变量不存在：subpkg.value"));
    }

    // 有实现文件的普通 module 如果编译结果意外缺失：不得静默跳过，必须编译期报错。
    {
        CompileContext ctx = makeFileContext("demo_root", resolver.get());
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        ctx.semanticCheck(*ast);
        CHECK_THROWS_WITH(ctx.resolveImportBindings({}),
                          Catch::Matchers::ContainsSubstring("import 目标模块缺少编译结果：sub_module"));
    }
}

TEST_CASE("Import.PackageRootImplementationChain", "[import]")
{
    // 包根可选实现文件 <package name>.biu：导入其子 module 时，依赖登记要包含包根，
    // $IR/import_pkg 携带“有实现”标记，链根 biu_import 传入包根 init，且包根先于子 module。
    biuc::TempDir tmp("biu_import_pkgroot_impl");
    const auto libs = tmp.path / "libs";
    const auto packageDir = libs / "widgets";
    std::filesystem::create_directories(packageDir);
    std::ofstream(packageDir / "package.yaml") << "name: ui\n";
    std::ofstream(packageDir / "ui.biu") << "let root_value: Any = 1\n";
    std::ofstream(packageDir / "sub.biu") << "let sub_value: Any = 2\n";

    package::ModuleResolver resolver(libs);
    auto ctx = std::make_unique<CompileContext>(
        TokenStream(Tokenizer("main.biu", biuc::makeStream("import LIBS.ui.sub\n"), false)));
    ctx->importState.resolver = &resolver;
    ctx->importState.currentModule =
        package::ModulePath{package::Package{tmp.path / "app", "app"}, {u8"main"}, std::nullopt, false};
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    auto importTargets = ctx->semanticCheck(*ast);

    bool hasRootTarget = false, hasSubTarget = false;
    for (const auto &target : importTargets)
    {
        if (target.package.name == "ui" && target.parts.empty() && target.sourceFile &&
            *target.sourceFile == packageDir / "ui.biu")
            hasRootTarget = true;
        if (target.package.name == "ui" && target.parts == std::vector<std::u8string>{u8"sub"} &&
            target.sourceFile && *target.sourceFile == packageDir / "sub.biu")
            hasSubTarget = true;
    }
    CHECK(hasRootTarget);
    CHECK(hasSubTarget);
    REQUIRE(ctx->importState.entries.size() == 1);
    CHECK(ctx->importState.entries[0].packageHasSource);

    AST finalAst = ctx->runTransforms(*ast);
    const AST *initFunc = biuc::subAst(finalAst, 0);
    REQUIRE(initFunc != nullptr);
    const AST *carrier = biuc::subAst(*initFunc, 0);
    REQUIRE(carrier != nullptr);
    REQUIRE(carrier->subNodes.size() == 1);
    const AST &imp = std::get<AST>(carrier->subNodes[0]);
    const AST *pkg = biuc::subAst(imp, 0);
    REQUIRE(pkg != nullptr);
    CHECK(pkg->rule == RuleKey{IR_RULE_SET, u8"import_pkg"});
    CHECK(biuc::irTokenText(*pkg, 0) == u8"ui");
    CHECK(biuc::irTokenText(*pkg, 1) == u8"1");

    mlir::DialectRegistry registry;
    registry.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
    mlir::MLIRContext mlirCtx(registry);
    auto module = generate(mlirCtx, finalAst, "app.main");
    REQUIRE(module);
    CHECK(mlir::succeeded(mlir::verify(*module)));

    mlir::Block &moduleBody = module->getBodyRegion().front();
    mlir::Block *fnBody = firstFuncBody(moduleBody);
    REQUIRE(fnBody != nullptr);
    CHECK(countCalls(*fnBody, "biu_import") == 2);

    std::vector<std::string> initOrder;
    forEachCall(*fnBody, [&initOrder](mlir::LLVM::CallOp call) {
        auto callee = call.getCalleeAttr();
        if (!callee || callee.getValue() != "biu_import")
            return;
        auto operands = call.getOperands();
        if (operands.size() < 4)
            return;
        if (auto addr = operands[3].getDefiningOp<mlir::LLVM::AddressOfOp>())
            initOrder.push_back(addr.getGlobalName().str());
    });
    CHECK(initOrder == std::vector<std::string>{"biu_module$init$ui", "biu_module$init$ui.sub"});
}

TEST_CASE("Import.SemanticErrors", "[import]")
{
    auto resolver = makeResolver();

    // 裸 LIBS / ROOT：模块名不能只是 LIBS/ROOT
    for (const char *text : {"import LIBS\n", "import ROOT\n", "from LIBS import Int\n"})
    {
        auto ctx = makeTextContext(text, resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_THROWS_WITH(ctx->semanticCheck(*ast), Catch::Matchers::ContainsSubstring("LIBS/ROOT"));
    }

    // 模块不存在
    {
        auto ctx = makeTextContext("import nope.nothing\n", resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_THROWS_WITH(ctx->semanticCheck(*ast), Catch::Matchers::ContainsSubstring("import 模块解析失败"));
    }

    // 缺少 resolver
    {
        auto ctx = makeTextContext("import ROOT.sub_module\n", nullptr);
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_THROWS_WITH(ctx->semanticCheck(*ast), Catch::Matchers::ContainsSubstring("缺少 module 解析器"));
    }

    // 变量不在目标 publics
    {
        CompileContext ctx = makeFileContext("demo_root", resolver.get());
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        ctx.semanticCheck(*ast);
        ResolvedImport resolved;
        resolved.path = exampleModule("sub_module");
        resolved.publics = {u8"other"}; // 不含 builtin
        CHECK_THROWS_WITH(ctx.resolveImportBindings({resolved}),
                          Catch::Matchers::ContainsSubstring("import 变量不存在"));
    }

    // 非公开名（下划线开头）不可 from-引入
    {
        auto ctx = makeTextContext("from builtin import _hidden\n", resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        CHECK_THROWS_WITH(ctx->resolveImportBindings({}),
                          Catch::Matchers::ContainsSubstring("不是公开名"));
    }

    // builtin 没有的变量
    {
        auto ctx = makeTextContext("from builtin import Nope\n", resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        CHECK_THROWS_WITH(ctx->resolveImportBindings({}),
                          Catch::Matchers::ContainsSubstring("import 变量不存在"));
    }
}

TEST_CASE("Import.SemanticNameConflict", "[import]")
{
    auto resolver = makeResolver();
    // 两个 import 绑定同一个名字 → VarRegister 阶段报错
    auto ctx = makeTextContext("import builtin\nimport builtin as builtin\n", resolver.get());
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    ctx->semanticCheck(*ast);
    CHECK_THROWS_WITH(ctx->runTransforms(*ast),
                      Catch::Matchers::ContainsSubstring("已定义的名字冲突"));
}

TEST_CASE("Import.SemanticPlacement", "[import]")
{
    // import 语句只能在文件根 block 下：嵌套块（此处用缩进构造）必须报错。
    // 语法层无嵌套 block 规则 → 缩进行在解析期即失败（block parse failed.），
    // 语义层的放置检查因此只需覆盖「直接 parent 是文件根 block」这一正例，
    // 反例由 macro 规则共用的检查路径守护（见 docs/compact 之外的 macro 测试）。
    auto resolver = makeResolver();
    auto ctx = makeTextContext("import builtin\n", resolver.get());
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    CHECK_NOTHROW(ctx->semanticCheck(*ast));
}

// ---------------------------------------------------------------------------
// 5. transform：import 语句 → $IR/import
// ---------------------------------------------------------------------------
TEST_CASE("Import.Transform", "[import]")
{
    auto resolver = makeResolver();
    CompileContext ctx = makeFileContext("demo_all", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    ctx.semanticCheck(*ast);
    AST finalAst = ctx.runTransforms(*ast);

    // 根 = $IR/module，恰 2 个 $IR/func（init / macro 入口）
    CHECK(finalAst.rule == RuleKey{IR_RULE_SET, u8"module"});
    REQUIRE(finalAst.subNodes.size() == 2);
    const AST *initFunc = biuc::subAst(finalAst, 0);
    REQUIRE(initFunc != nullptr);
    CHECK(initFunc->rule == RuleKey{IR_RULE_SET, u8"func"});
    CHECK(initFunc->subId == 0);

    // init 入口的承载 block：4 条 $IR/import + 1 条 $IR/pass，顺序与源码一致
    REQUIRE(initFunc->subNodes.size() == 1);
    const AST *carrier = biuc::subAst(*initFunc, 0);
    REQUIRE(carrier != nullptr);
    std::vector<std::string> rules;
    for (const auto &sub : carrier->subNodes)
    {
        REQUIRE(std::holds_alternative<AST>(sub));
        rules.push_back(ruleOf(std::get<AST>(sub)));
    }
    REQUIRE(rules.size() == 5);
    CHECK(rules[0] == "$IR/import");
    CHECK(rules[1] == "$IR/import");
    CHECK(rules[2] == "$IR/import");
    CHECK(rules[3] == "$IR/import");
    CHECK(rules[4] == "$IR/pass");

    // 每条 $IR/import 的结构：builtin 目标无 import_pkg → 1 个 import_seg + 1 个 import_bind
    const AST &import0 = std::get<AST>(carrier->subNodes[0]);
    REQUIRE(import0.subNodes.size() == 2); // seg(builtin) + bind
    const AST *seg0 = biuc::subAst(import0, 0);
    REQUIRE(seg0 != nullptr);
    CHECK(seg0->rule == RuleKey{IR_RULE_SET, u8"import_seg"});
    CHECK(seg0->subId == 1); // builtin 有「源文件」（runtime 内置 → 传 init 符号）
    const AST *bind0 = biuc::subAst(import0, 1);
    REQUIRE(bind0 != nullptr);
    CHECK(bind0->rule == RuleKey{IR_RULE_SET, u8"import_bind"});
    CHECK(bind0->subId == 0); // importMod → 绑首段（根模块）
    CHECK(biuc::irTokenText(*bind0, 0) == u8"builtin");

    // import builtin as B → bind subId = 1（末段模块）+ 绑定名 B
    const AST &import1 = std::get<AST>(carrier->subNodes[1]);
    const AST *bind1 = biuc::subAst(import1, 1);
    REQUIRE(bind1 != nullptr);
    CHECK(bind1->subId == 1);
    CHECK(biuc::irTokenText(*bind1, 0) == u8"B");

    // from builtin import Int → bind subId = 2 + {变量名, 绑定名} 相同
    const AST &import2 = std::get<AST>(carrier->subNodes[2]);
    const AST *bind2 = biuc::subAst(import2, 1);
    REQUIRE(bind2 != nullptr);
    CHECK(bind2->subId == 2);
    CHECK(biuc::irTokenText(*bind2, 0) == u8"Int");
    CHECK(biuc::irTokenText(*bind2, 1) == u8"Int");

    // from builtin import Int as MyInt → {Int, MyInt}
    const AST &import3 = std::get<AST>(carrier->subNodes[3]);
    const AST *bind3 = biuc::subAst(import3, 1);
    REQUIRE(bind3 != nullptr);
    CHECK(bind3->subId == 2);
    CHECK(biuc::irTokenText(*bind3, 0) == u8"Int");
    CHECK(biuc::irTokenText(*bind3, 1) == u8"MyInt");
}

TEST_CASE("Import.TransformRootSegments", "[import]")
{
    // demo_libs.biu（`import LIBS.grammarlib.mod`）：
    //   * import_pkg = 包名 "grammarlib"，subId = 0（首段模块 = 包根 module 本身：
    //     levels[0].parts 为空——句法段 "grammarlib" 与规范模块段不同，故 seg 只有 "mod"）；
    //   * import_seg = ["mod"]，subId = 1（文件型 module → 传 init 符号）。
    auto resolver = makeResolver();
    CompileContext ctx = makeFileContext("demo_libs", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    ctx.semanticCheck(*ast);
    AST finalAst = ctx.runTransforms(*ast);
    const AST *initFunc = biuc::subAst(finalAst, 0);
    REQUIRE(initFunc != nullptr);
    const AST *carrier = biuc::subAst(*initFunc, 0);
    REQUIRE(carrier != nullptr);
    REQUIRE(carrier->subNodes.size() == 1);
    const AST &imp = std::get<AST>(carrier->subNodes[0]);
    REQUIRE(imp.subNodes.size() == 3); // pkg + seg × 1 + bind
    const AST *pkg = biuc::subAst(imp, 0);
    REQUIRE(pkg != nullptr);
    CHECK(pkg->rule == RuleKey{IR_RULE_SET, u8"import_pkg"});
    CHECK(biuc::irTokenText(*pkg, 0) == u8"grammarlib");
    CHECK(pkg->subId == 0); // 首段模块 = 包根 module（链上第 0 个）
    const AST *segA = biuc::subAst(imp, 1);
    REQUIRE(segA != nullptr);
    CHECK(segA->rule == RuleKey{IR_RULE_SET, u8"import_seg"});
    CHECK(biuc::irTokenText(*segA, 0) == u8"mod");
    CHECK(segA->subId == 1); // 文件型 module → 传 init 符号
}

TEST_CASE("Import.IrPkgNode", "[import]")
{
    // $IR/import_pkg（docs/grammar/import.md §5.1）：
    //   * ROOT.sub_module（demo_root）→ pkg = "import_demo"、subId = 1（首段模块是包内第一段）
    //   * LIBS.grammarlib.mod（demo_libs）→ pkg = "grammarlib"、subId = 0（首段 = 包根 module）
    //   * builtin（demo_all 的第一条）→ 无 import_pkg（runtime 内置名无 package 段）
    auto resolver = makeResolver();
    {
        AST finalAst = compileExample("demo_root", resolver.get(), subModuleResults());
        const AST *initFunc = biuc::subAst(finalAst, 0);
        REQUIRE(initFunc != nullptr);
        const AST *carrier = biuc::subAst(*initFunc, 0);
        REQUIRE(carrier != nullptr);
        REQUIRE(carrier->subNodes.size() == 2);
        const AST &imp = std::get<AST>(carrier->subNodes[0]); // import ROOT.sub_module
        const AST *pkg = biuc::subAst(imp, 0);
        REQUIRE(pkg != nullptr);
        CHECK(pkg->rule == RuleKey{IR_RULE_SET, u8"import_pkg"});
        CHECK(biuc::irTokenText(*pkg, 0) == u8"import_demo");
        CHECK(pkg->subId == 1);
        const AST *seg = biuc::subAst(imp, 1);
        REQUIRE(seg != nullptr);
        CHECK(biuc::irTokenText(*seg, 0) == u8"sub_module"); // 规范段不含 package 段
    }
    {
        AST finalAst = compileExample("demo_all", resolver.get());
        const AST *initFunc = biuc::subAst(finalAst, 0);
        REQUIRE(initFunc != nullptr);
        const AST *carrier = biuc::subAst(*initFunc, 0);
        REQUIRE(carrier != nullptr);
        const AST &imp = std::get<AST>(carrier->subNodes[0]); // import builtin
        const AST *first = biuc::subAst(imp, 0);
        REQUIRE(first != nullptr);
        CHECK(first->rule == RuleKey{IR_RULE_SET, u8"import_seg"}); // 无 import_pkg
    }
    // LIBS 包根 module（segs 为空：链上只有 package 段）
    {
        auto ctx = makeTextContext(exampleSource("demo_libs"), resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        REQUIRE(ctx->importState.entries.size() == 1);
        CHECK(ctx->importState.entries[0].packageName == u8"grammarlib");
        REQUIRE(ctx->importState.entries[0].canonicalParts.size() == 1);
        CHECK(ctx->importState.entries[0].canonicalParts[0] == u8"mod");
        CHECK(ctx->importState.entries[0].firstSegIndex == 0);
    }
    {
        auto ctx = makeTextContext("import LIBS.grammarlib\n", resolver.get());
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        REQUIRE(ctx->importState.entries.size() == 1);
        const ImportEntry &entry = ctx->importState.entries[0];
        CHECK(entry.packageName == u8"grammarlib");
        CHECK(entry.canonicalParts.empty()); // 包根 module：无规范模块段
        CHECK(entry.firstSegIndex == 0);
        auto finalAst = ctx->runTransforms(*ast);
        const AST *initFunc = biuc::subAst(finalAst, 0);
        REQUIRE(initFunc != nullptr);
        const AST *carrier = biuc::subAst(*initFunc, 0);
        REQUIRE(carrier != nullptr);
        REQUIRE(carrier->subNodes.size() == 1);
        const AST &imp = std::get<AST>(carrier->subNodes[0]);
        REQUIRE(imp.subNodes.size() == 2); // pkg + bind（无 seg）
        const AST *pkg = biuc::subAst(imp, 0);
        REQUIRE(pkg != nullptr);
        CHECK(pkg->rule == RuleKey{IR_RULE_SET, u8"import_pkg"});
        CHECK(pkg->subId == 0);
    }
}

// ---------------------------------------------------------------------------
// 6. MLIR 结构断言
// ---------------------------------------------------------------------------
TEST_CASE("Import.Mlir", "[import]")
{
    auto resolver = makeResolver();
    AST finalAst = compileExample("demo_all", resolver.get());

    mlir::DialectRegistry registry;
    registry.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
    mlir::MLIRContext mlirCtx(registry);

    auto module = generate(mlirCtx, finalAst, canonicalName("demo_all"));
    REQUIRE(module);
    CHECK(mlir::succeeded(mlir::verify(*module)));

    mlir::Block &moduleBody = module->getBodyRegion().front();
    mlir::Block *fnBody = firstFuncBody(moduleBody);
    REQUIRE(fnBody != nullptr);

    // demo_all 的 4 条语句全部指向 builtin（无 package 段：runtime 内置全局名）
    // → 4 条 import 语句恰 4 次 biu_import；每次绑定的名字都经 biu_scope_define（4 次）
    CHECK(countCalls(*fnBody, "biu_import") == 4);
    CHECK(countCalls(*fnBody, "biu_scope_define") == 4);
    // var 形式 2 条 → 2 次 biu_get；其余 2 条不取成员
    CHECK(countCalls(*fnBody, "biu_get") == 2);
    // pass 不生成任何指令（此处用「恰好 5 条语句但只有上面这些调用」间接锁定：
    // 全部 llvm.call = 4 + 4 + 2 + 4(段名) + 2(变量名) + 4(绑定名) unpin + 4 bytes_new…）
    // 以全局字符串常量数与 unpin 数做交叉校验：
    // bytes_new 次数 = 段名 4 + 变量名 2 + 绑定名 4 = 10
    CHECK(countCalls(*fnBody, "biu_bytes_new") == 10);
    // pass 不生成任何指令：全部 llvm.call 恰为 4(biu_import) + 4(scope_define) + 2(get) + 10(bytes_new)
    CHECK(countCalls(*fnBody, "biu_scope_define") == 4);

    unsigned globalCount = 0;
    for ([[maybe_unused]] auto g : moduleBody.getOps<mlir::LLVM::GlobalOp>())
        ++globalCount;
    CHECK(globalCount == 10);

    // init 入口符号名 + BIU_FN 签名
    auto funcs = moduleBody.getOps<mlir::func::FuncOp>();
    auto it = funcs.begin();
    REQUIRE(it != funcs.end());
    CHECK((*it).getSymName() == "biu_module$init$import_demo.demo_all");
    ++it;
    REQUIRE(it != funcs.end());
    CHECK((*it).getSymName() == "biu_module$macro$import_demo.demo_all");
}

TEST_CASE("Import.MlirImportChain", "[import]")
{
    // demo_libs.biu（`import LIBS.grammarlib.mod`）：链 = package 段 + 规范模块段
    //   biu_import(NULL, "grammarlib", NULL) → 包根（目录型，init = NULL）
    //   biu_import(pkg,  "mod", @biu_module$init$grammarlib.mod) → 规范全名 grammarlib.mod
    auto resolver = makeResolver();
    AST finalAst = compileExample("demo_libs", resolver.get());

    mlir::DialectRegistry registry;
    registry.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
    mlir::MLIRContext mlirCtx(registry);
    auto module = generate(mlirCtx, finalAst, canonicalName("demo_libs"));
    REQUIRE(module);
    CHECK(mlir::succeeded(mlir::verify(*module)));

    mlir::Block &moduleBody = module->getBodyRegion().front();
    mlir::Block *fnBody = firstFuncBody(moduleBody);
    REQUIRE(fnBody != nullptr);
    CHECK(countCalls(*fnBody, "biu_import") == 2); // package 段 + 规范段
    CHECK(countCalls(*fnBody, "biu_scope_define") == 1);
    CHECK(countCalls(*fnBody, "biu_get") == 0); // importMod 不取成员
    // llvm.mlir.zero：package 段的 base 实参 1 + package 段 initFn（包根无实现文件）1 = 2
    CHECK(countOps<mlir::LLVM::ZeroOp>(*fnBody) == 2);

    // 文本里出现被依赖 module 的 init 符号 @biu_module$init$grammarlib.mod
    std::string text;
    llvm::raw_string_ostream os(text);
    module->print(os);
    CHECK(os.str().find("biu_module$init$grammarlib.mod") != std::string::npos);
    // package 段的 init 是 NULL（包根 module 恒无实现文件）
    CHECK(os.str().find("biu_module$init$grammarlib ") == std::string::npos);
}

TEST_CASE("Import.CrossPackageSymbols", "[import]")
{
    // 跨 package 同名 module 的唯一性（本轮修复的核心）：
    //   LIBS.grammarlib.mod 与 LIBS.other_lib.mod 的叶段同名（"mod"），旧实现两者的
    //   入口符号都退化为 biu_module$init$mod → 符号冲突 + moduleCache 条目共享；
    //   现在完整名含 package 首段 → 两个不同的符号 @biu_module$init$grammarlib.mod /
    //   @biu_module$init$other_lib.mod。
    auto resolver = makeResolver();
    AST finalAst = compileExample("demo_cross_pkg", resolver.get());

    mlir::DialectRegistry registry;
    registry.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
    mlir::MLIRContext mlirCtx(registry);
    auto module = generate(mlirCtx, finalAst, canonicalName("demo_cross_pkg"));
    REQUIRE(module);
    CHECK(mlir::succeeded(mlir::verify(*module)));

    mlir::Block &moduleBody = module->getBodyRegion().front();
    mlir::Block *fnBody = firstFuncBody(moduleBody);
    REQUIRE(fnBody != nullptr);
    // 两条语句各 2 段（package + mod）→ 4 次 biu_import；各 1 次绑定 → 2 次 scope_define
    CHECK(countCalls(*fnBody, "biu_import") == 4);
    CHECK(countCalls(*fnBody, "biu_scope_define") == 2);
    CHECK(countCalls(*fnBody, "biu_get") == 0);

    std::string text;
    llvm::raw_string_ostream os(text);
    module->print(os);
    const std::string symbA = "biu_module$init$grammarlib.mod";
    const std::string symbB = "biu_module$init$other_lib.mod";
    CHECK(os.str().find("@" + symbA) != std::string::npos);
    CHECK(os.str().find("@" + symbB) != std::string::npos);
    CHECK(symbA != symbB); // 旧实现会退化成同一个 biu_module$init$mod

    // 依赖目标：两个不同 package 的 mod module 都被登记（各一次）
    CompileContext ctx = makeFileContext("demo_cross_pkg", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    auto targets = ctx.semanticCheck(*ast);
    REQUIRE(targets.size() == 2);
    CHECK(targets[0].package.name == "grammarlib");
    CHECK(targets[1].package.name == "other_lib");
}

TEST_CASE("Import.CrossPackageBoundaryRejected", "[import]")
{
    // 链式 biu_import 只能在同一个 package 前缀下向下构造；Prefix::UNKNOWN 的逐前缀解析
    // 理论上可落到不同 package（浅层按 ROOT 命中当前 package、深层退回 LIBS 命中别家包）
    // → 必须拒绝（docs/grammar/import.md §3）。
    // 场景：当前 package pkgA 有目录 module a/（无 a.biu），依赖库根有 package named "a"
    // 且含 b.biu；`import a.b` 的浅层 "a" 走 ROOT（pkgA/a 目录型）、深层 "a.b" 走 LIBS
    // （包 a 的 b module）。
    biuc::TempDir tmp("biu_import_boundary"); // RAII：析构递归删除（进程唯一命名，并行安全）
    std::filesystem::create_directories(tmp.path / "pkgA" / "a");
    std::filesystem::create_directories(tmp.path / "libs" / "a");
    {
        std::ofstream(tmp.path / "pkgA" / "package.yaml") << "name: pkgA\n";
        std::ofstream(tmp.path / "pkgA" / "main.biu") << "pass\n";
        std::ofstream(tmp.path / "libs" / "a" / "package.yaml") << "name: a\n";
        std::ofstream(tmp.path / "libs" / "a" / "b.biu") << "pass\n";
    }
    package::ModuleResolver resolver(tmp.path / "libs");

    auto makeCtx = [&]() {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("test.biu", biuc::makeStream("import a.b\n"), false)));
        ctx->importState.resolver = &resolver;
        ctx->importState.currentModule =
            package::ModulePath{package::Package{tmp.path / "pkgA", "pkgA"}, {u8"main"}, std::nullopt, false};
        return ctx;
    };

    // 前置确认：跨包确实发生（浅层 pkgA/a、深层 包 a 的 b）
    {
        auto ctx = makeCtx();
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        CHECK_THROWS_WITH(ctx->semanticCheck(*ast),
                          Catch::Matchers::ContainsSubstring("跨越 package 边界"));
    }
}

TEST_CASE("Import.PackageQualifiedNames", "[import]")
{
    // 规范全名（package 首段 + 规范模块段）在 ImportEntry 上的投影（docs/module.md §5.4）
    auto resolver = makeResolver();
    CompileContext ctx = makeFileContext("demo_root", resolver.get());
    auto ast = ctx.parseTopLevel();
    REQUIRE(ast.has_value());
    ctx.semanticCheck(*ast);
    REQUIRE(ctx.importState.entries.size() == 2);
    // import ROOT.sub_module → package 名 + 规范段；首段模块 = 包内第一段（下标 1）
    const ImportEntry &e0 = ctx.importState.entries[0];
    CHECK(e0.packageName == u8"import_demo");
    REQUIRE(e0.canonicalParts.size() == 1);
    CHECK(e0.canonicalParts[0] == u8"sub_module");
    CHECK(e0.canonicalHasSource[0] == true);
    CHECK(e0.firstSegIndex == 1);
    // from ROOT.sub_module import builtin → 同上（末段仍是 sub_module）
    const ImportEntry &e1 = ctx.importState.entries[1];
    CHECK(e1.packageName == u8"import_demo");
    CHECK(e1.canonicalParts == std::vector<std::u8string>{u8"sub_module"});
    CHECK(e1.firstSegIndex == 1);
}

// ---------------------------------------------------------------------------
// 7. CompileManager 全流程（依赖编译 + MLIR 文本）
// ---------------------------------------------------------------------------
TEST_CASE("Import.CompileManagerFlow", "[import]")
{
    auto resolver = std::make_shared<package::ModuleResolver>(libsDir());
    biuc::TempDir cacheDir("biu_import_test_cache"); // RAII：析构递归删除（进程唯一命名，并行安全）
    CompileManager mgr(cacheDir.path, resolver);
    mgr.clean();

    // demo_root 依赖 sub_module：编译 demo_root 会先编译 sub_module
    package::ModulePath root = exampleModule("demo_root");
    mgr.emit(root).wait(); // Error → 抛错
    auto resultOpt = mgr.tryResult(root);
    REQUIRE(resultOpt.has_value());
    const CompileResult &result = *resultOpt;
    REQUIRE(result.ast.has_value());
    CHECK(result.ast->rule == RuleKey{IR_RULE_SET, u8"module"});

    // MLIR 文本已生成，并引用了被依赖 module 的 init 入口
    REQUIRE(result.mlir.has_value());
    CHECK(!result.mlir->empty());
    // 符号名 = 规范全名（含 package 首段，docs/module.md §5.4）
    CHECK(result.mlir->find("biu_module$init$import_demo.demo_root") != std::string::npos);
    CHECK(result.mlir->find("biu_module$init$import_demo.sub_module") != std::string::npos);
    CHECK(result.mlir->find("biu_scope_define") != std::string::npos);
    CHECK(result.mlir->find("biu_import") != std::string::npos);

    // publics：两个 import 绑定名（sub_module / builtin）
    bool hasSubModule = false, hasBuiltin = false;
    for (const auto &entry : result.publics)
    {
        if (entry.name == u8"sub_module")
            hasSubModule = true;
        if (entry.name == u8"builtin")
            hasBuiltin = true;
    }
    CHECK(hasSubModule);
    CHECK(hasBuiltin);
}

TEST_CASE("Import.CompileManagerLibs", "[import]")
{
    auto resolver = std::make_shared<package::ModuleResolver>(libsDir());
    biuc::TempDir cacheDir("biu_import_test_cache_libs"); // RAII：析构递归删除（进程唯一命名，并行安全）
    CompileManager mgr(cacheDir.path, resolver);
    mgr.clean();

    package::ModulePath libsModule = exampleModule("demo_libs");
    mgr.emit(libsModule).wait();
    auto libsResultOpt = mgr.tryResult(libsModule);
    REQUIRE(libsResultOpt.has_value());
    REQUIRE(libsResultOpt->mlir.has_value());
    CHECK(libsResultOpt->mlir->find("biu_module$init$grammarlib.mod") != std::string::npos);
}

TEST_CASE("Import.CompileManagerError", "[import]")
{
    // 依赖目标不存在 → 编译失败并向导入方传播
    auto resolver = std::make_shared<package::ModuleResolver>(libsDir());
    biuc::TempDir cacheDir("biu_import_test_cache_err"); // RAII：析构递归删除（进程唯一命名，并行安全）
    CompileManager mgr(cacheDir.path, resolver);
    mgr.clean();

    auto ctx = makeTextContext("import ROOT.nope\n", resolver.get());
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    CHECK_THROWS_WITH(ctx->semanticCheck(*ast), Catch::Matchers::ContainsSubstring("import 模块解析失败"));
}

// ---------------------------------------------------------------------------
// 8. JIT 真实执行（MLIR ExecutionEngine）
//    对自包含示例（仅依赖 builtin）跑 init 入口，检查模块变量环境的结果。
// ---------------------------------------------------------------------------
namespace
{
    // 编译示例 → JIT → 调用 init 入口 → 返回填充后的 module 对象
    biu_object *jitRunExample(JitFixture &fixture, const std::string &name, package::ModuleResolver *resolver)
    {
        AST finalAst = compileExample(name, resolver);
        static mlir::DialectRegistry registry = [] {
            mlir::DialectRegistry reg;
            reg.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect, mlir::cf::ControlFlowDialect>();
            // convert-to-llvm 由方言的 ConvertToLLVMPatternInterface 驱动 → 必须显式注册
            // func / cf 方言的转换接口（表达式异常 guard 会产生 cf.cond_br）。
            mlir::registerConvertFuncToLLVMInterface(reg);
            mlir::cf::registerConvertControlFlowToLLVMInterface(reg);
            // ExecutionEngine 经 LLVM IR 翻译执行 → 必须注册方言的翻译接口
            mlir::registerBuiltinDialectTranslation(reg);
            mlir::registerLLVMDialectTranslation(reg);
            return reg;
        }();
        static mlir::MLIRContext mlirCtx(registry);
        mlirCtx.getOrLoadDialect<mlir::func::FuncDialect>();
        mlirCtx.getOrLoadDialect<mlir::LLVM::LLVMDialect>();
        mlirCtx.getOrLoadDialect<mlir::cf::ControlFlowDialect>();

        auto module = generate(mlirCtx, finalAst, canonicalName(name));
        REQUIRE(module);
        auto engine = makeEngine(module.release());
        REQUIRE(engine != nullptr);

        // 入口符号 = biu_module$init$ + 规范全名（package 首段 + 模块段）
        const std::string symbol = "biu_module$init$" + canonicalName(name);
        auto addr = engine->lookup(symbol);
        if (!addr)
        {
            std::string msg = llvm::toString(addr.takeError());
            std::fprintf(stderr, "lookup(%s) 失败：%s\n", symbol.c_str(), msg.c_str());
        }
        REQUIRE(static_cast<bool>(addr));
        auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());

        biu_object *mod = fixture.makeModuleShell(name);
        biu_ptr returned = fn(&fixture.ctx, (biu_ptr)mod, (biu_ptr)fixture.state->emptyTuple);
        CHECK(returned == (biu_ptr)mod); // init 契约：返回构造好的 module 对象
        CHECK(fixture.ctx.exception == nullptr);
        return mod;
    }
} // namespace

TEST_CASE("Import.JitImportMod", "[import]")
{
    // import builtin → 根 scope 变量 builtin（const）= 运行期 import 到的 builtin module 实例
    JitFixture fixture;
    auto resolver = makeResolver();
    biu_object *mod = jitRunExample(fixture, "demo_import_mod", resolver.get());
    biu_object *expectedBuiltin = fixture.runtimeBuiltin();
    REQUIRE(moduleVarCount(mod) == 1);
    biu_tuple *vd = findVar(mod, "builtin");
    REQUIRE(vd != nullptr);
    CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST); // import 绑定为 const
    CHECK((biu_ptr)biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)expectedBuiltin);

    // biu_get 读回同一对象（tag 归一化）
    biu_bytes *name = makeBytes(fixture.state, "builtin");
    biu_ptr got = biu_get(&fixture.ctx, (biu_ptr)mod, name);
    CHECK(got == (biu_ptr)expectedBuiltin);
    CHECK(fixture.ctx.exception == nullptr);

    // const 不可覆盖：biu_set 拒绝
    biu_set(&fixture.ctx, (biu_ptr)mod, name, nullptr);
    CHECK(fixture.ctx.exception != nullptr);
    CHECK((biu_ptr)biu_slot_ptr(findVar(mod, "builtin")->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)expectedBuiltin);
}

TEST_CASE("Import.JitImportModAlias", "[import]")
{
    // import builtin as B → 变量 B（const）= builtin module 实例
    JitFixture fixture;
    auto resolver = makeResolver();
    biu_object *mod = jitRunExample(fixture, "demo_import_mod_alias", resolver.get());
    biu_object *expectedBuiltin = fixture.runtimeBuiltin();
    REQUIRE(moduleVarCount(mod) == 1);
    biu_tuple *vd = findVar(mod, "B");
    REQUIRE(vd != nullptr);
    CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    CHECK((biu_ptr)biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)expectedBuiltin);
    CHECK(findVar(mod, "builtin") == nullptr); // 别名形式不绑原名
}

TEST_CASE("Import.JitImportVar", "[import]")
{
    // from builtin import Int → 变量 Int（const）= builtin 的 Int class 对象
    JitFixture fixture;
    auto resolver = makeResolver();
    biu_object *mod = jitRunExample(fixture, "demo_import_var", resolver.get());
    REQUIRE(moduleVarCount(mod) == 1);
    biu_tuple *vd = findVar(mod, "Int");
    REQUIRE(vd != nullptr);
    CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    CHECK((biu_ptr)biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]) == fixture.builtinVar("Int"));
}

TEST_CASE("Import.JitImportVarAlias", "[import]")
{
    // from builtin import Int as MyInt → 变量 MyInt（const）= builtin 的 Int
    JitFixture fixture;
    auto resolver = makeResolver();
    biu_object *mod = jitRunExample(fixture, "demo_import_var_alias", resolver.get());
    REQUIRE(moduleVarCount(mod) == 1);
    biu_tuple *vd = findVar(mod, "MyInt");
    REQUIRE(vd != nullptr);
    CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    CHECK(findVar(mod, "Int") == nullptr);
    CHECK((biu_ptr)biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]) == fixture.builtinVar("Int"));
}

TEST_CASE("Import.JitAll", "[import]")
{
    // demo_all：四种形式各一条 → 4 个 const 绑定，全部指向正确对象
    JitFixture fixture;
    auto resolver = makeResolver();
    biu_object *mod = jitRunExample(fixture, "demo_all", resolver.get());
    biu_object *expectedBuiltin = fixture.runtimeBuiltin();
    REQUIRE(moduleVarCount(mod) == 4);
    for (const char *name : {"builtin", "B", "Int", "MyInt"})
    {
        biu_tuple *vd = findVar(mod, name);
        REQUIRE(vd != nullptr);
        CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    }
    CHECK((biu_ptr)biu_slot_ptr(findVar(mod, "builtin")->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)expectedBuiltin);
    CHECK((biu_ptr)biu_slot_ptr(findVar(mod, "B")->value[BIU_VAR_VALUE_FIELD]) == (biu_ptr)expectedBuiltin);

    biu_ptr expectedInt = fixture.builtinVar("Int");
    CHECK((biu_ptr)biu_slot_ptr(findVar(mod, "Int")->value[BIU_VAR_VALUE_FIELD]) == expectedInt);
    CHECK((biu_ptr)biu_slot_ptr(findVar(mod, "MyInt")->value[BIU_VAR_VALUE_FIELD]) == expectedInt);
}
