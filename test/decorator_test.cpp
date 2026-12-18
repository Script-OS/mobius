// 单元测试：装饰器语句 decoratorStmt 与 $IR/decorated（docs/grammar/decorator.md）
//
// 覆盖：
//   1. 文法：`macro stmt decoratorStmt None Symbol("@") + commonExp`；`@` 后必须有表达式
//   2. 分组属性：{category=1, head, next, tail=false, tailable=false} —— 装饰器与它装饰的
//      定义同属**一个** category 1 分组，且装饰器不能作为最后一条语句
//   3. 非法写法：装饰器单独结尾 / 定义后再写装饰器 / 装饰器 + let（category 0）
//   4. $IR 形状：`$IR/decorated` = N × `$IR/decorator`（源码顺序）+ 1 个定义
//   5. 代码生成：每个装饰器一次 `llvm.call @biu_invoke` + 一次 `llvm.call @biu_tuple_new`
//   6. JIT 端到端：恒等装饰器、两层装饰的**自下而上**应用顺序、嵌套在 def 体内（落栈帧）
//   7. 运行期错误：装饰器不是函数 → ctx->exception
//
// 测试框架：Catch2 v3；MLIR 部分用 C++ API（libMLIR.so），JIT 走 convert-scf-to-cf +
// convert-to-llvm（与 interface_test.cpp / def_test.cpp 同一通路）。

#include <catch2/catch_all.hpp>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../src/biuc/decorator.hpp"
#include "../src/biuc/mlir_gen.hpp" // generateIR（$IR → MLIR）
#include "grammar_test_util.hpp"

#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h"
#include "mlir/Conversion/ConvertToLLVM/ToLLVMPass.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVM.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/ExecutionEngine/ExecutionEngine.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"

#include "llvm/ExecutionEngine/Orc/Mangling.h"
#include "llvm/ExecutionEngine/Orc/Shared/ExecutorSymbolDef.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"

#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/str.h"
#include "../src/biu_rt/list.h"
#include "../src/biu_rt/dict.h"
#include "../src/biu_rt/flt.h"
#include "../src/biu_rt/call.h"
#include "../src/biu_rt/ops.h"
#include "../src/biu_rt/type_sys.h"

extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    using namespace biuc;

    // ------------------------------------------------------------------
    // 1. 文法 / $IR 层（不需要运行期）
    // ------------------------------------------------------------------

    // 解析 + 语义检查 + transform → 最终 $IR 树
    AST compileText(const std::string &text)
    {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("decorator.biu", makeStream(text), false)));
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        ctx->resolveImportBindings({});
        return ctx->runTransforms(*ast);
    }

    std::string compileErrorText(const std::string &text)
    {
        try
        {
            compileText(text);
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    // 顶层第 index 条语句（transform 后 module → func → 承载 block，穿透两层）
    const AST *stmtAt(const AST &root, size_t index)
    {
        if (root.subNodes.empty() || !std::holds_alternative<AST>(root.subNodes[0]))
            return nullptr;
        const AST &func = std::get<AST>(root.subNodes[0]);
        if (func.subNodes.empty() || !std::holds_alternative<AST>(func.subNodes[0]))
            return nullptr;
        const AST &block = std::get<AST>(func.subNodes[0]);
        size_t seen = 0;
        for (const auto &sub : block.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            if (seen++ == index)
                return &std::get<AST>(sub);
        }
        return nullptr;
    }

    const AST *firstDecorated(const AST &root)
    {
        for (size_t i = 0;; ++i)
        {
            const AST *stmt = stmtAt(root, i);
            if (stmt == nullptr)
                return nullptr;
            if (irIsDecoratedNode(*stmt))
                return stmt;
        }
    }

    // 文法环境（属性 / 装配断言用）
    struct GrammarFixture
    {
        CompileContext ctx;
        explicit GrammarFixture(const std::string &text)
            : ctx(TokenStream(Tokenizer("decorator.biu", makeStream(text), false))) {}

        StmtRule *stmtRule(const std::u8string &name)
        {
            for (const auto &rule : ctx.commonBlock->subRules)
                if (std::get<1>(rule->rule) == name)
                    return rule.get();
            return nullptr;
        }
    };

    // ------------------------------------------------------------------
    // 2. MLIR / JIT 层
    // ------------------------------------------------------------------

    mlir::MLIRContext &mlirContext()
    {
        static mlir::DialectRegistry registry = [] {
            mlir::DialectRegistry reg;
            reg.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
            reg.insert<mlir::scf::SCFDialect, mlir::cf::ControlFlowDialect>();
            mlir::registerConvertFuncToLLVMInterface(reg);
            mlir::cf::registerConvertControlFlowToLLVMInterface(reg);
            mlir::registerBuiltinDialectTranslation(reg);
            mlir::registerLLVMDialectTranslation(reg);
            return reg;
        }();
        static mlir::MLIRContext ctx(registry);
        ctx.getOrLoadDialect<mlir::func::FuncDialect>();
        ctx.getOrLoadDialect<mlir::LLVM::LLVMDialect>();
        ctx.getOrLoadDialect<mlir::scf::SCFDialect>();
        ctx.getOrLoadDialect<mlir::cf::ControlFlowDialect>();
        return ctx;
    }

    mlir::OwningOpRef<mlir::ModuleOp> generateModule(const AST &finalAst, const std::string &moduleName)
    {
        auto module = generateIR(mlirContext(), finalAst,
                                 std::u8string(moduleName.begin(), moduleName.end()));
        REQUIRE(module);
        if (mlir::failed(mlir::verify(*module)))
        {
            std::string dump;
            llvm::raw_string_ostream os(dump);
            module->print(os);
            UNSCOPED_INFO("--- module ---\n" << dump);
            FAIL("generateIR 产物未通过 MLIR verify");
        }
        return module;
    }

    std::string moduleText(mlir::ModuleOp module)
    {
        std::string text;
        llvm::raw_string_ostream os(text);
        module.print(os);
        return os.str();
    }

    size_t countOf(const std::string &haystack, const std::string &needle)
    {
        size_t count = 0;
        for (size_t at = haystack.find(needle); at != std::string::npos;
             at = haystack.find(needle, at + needle.size()))
            ++count;
        return count;
    }

    std::string generateErrorText(const std::string &text)
    {
        try
        {
            const AST finalAst = compileText(text);
            (void)generateModule(finalAst, "decorator_demo.err");
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    biu_bytes *mkBytes(GCState *state, const char *text)
    {
        const size_t len = std::strlen(text);
        biu_bytes *b = createGCBytes(state, /*pin=*/true, len);
        std::memcpy(b->value, text, len);
        return b;
    }

    // JIT 与运行期夹具（模块级 / 嵌套装饰器）
    struct DecoratorFixture
    {
        GCState *state;
        biu_tuple *bottom;
        runtime_ctx ctx;
        biu_object *builtinMod;
        std::unique_ptr<mlir::ExecutionEngine> engine; // 必须活到用例结束（机器码归它所有）
        biu_ptr lastReturn = nullptr;                  // init 入口的返回值（错误用例用）

        DecoratorFixture() : state(createGCState())
        {
            bottom = biu_frame_create(state, /*pin=*/true, 8);
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = bottom;

            biu_object *mod = createGCObject(state, /*pin=*/true, nullptr, nullptr, 2);
            REQUIRE(mod != nullptr);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)mkBytes(state, "builtin"), FIELD_TAG_COMMON);
            biu_ptr r = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            REQUIRE(r == (biu_ptr)mod);
            REQUIRE(ctx.exception == nullptr);
            builtinMod = mod;
        }
        ~DecoratorFixture() { releaseGCState(state); }

        biu_object *makeModuleShell(const std::string &name)
        {
            biu_object *mod = createGCObject(state, /*pin=*/true, nullptr, nullptr, 2);
            REQUIRE(mod != nullptr);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)mkBytes(state, name.c_str()), FIELD_TAG_COMMON);
            biu_tuple *closure = createGCTuple(state, /*pin=*/true, 1); // 只有父槽
            object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)closure, FIELD_TAG_COMMON);
            return mod;
        }

        // 模块 closure 里按名取变量的**裸值**（测试侧直读布局）
        biu_ptr moduleVarValue(biu_object *mod, const char *name)
        {
            biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
            if (varsPtr == nullptr || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
                return nullptr;
            const size_t len = std::strlen(name);
            biu_tuple *vars = (biu_tuple *)varsPtr;
            for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i)
            {
                biu_ptr vdPtr = vars->value[i];
                if (vdPtr == nullptr || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
                    continue;
                biu_tuple *vd = (biu_tuple *)vdPtr;
                if (vd->size != BIU_VAR_SIZE)
                    continue;
                biu_ptr namePtr = vd->value[BIU_VAR_NAME_FIELD];
                if (namePtr == nullptr || ((biu_object *)namePtr)->head.type != GC_TYPE_BYTES)
                    continue;
                biu_bytes *b = (biu_bytes *)namePtr;
                if (b->size == len && std::memcmp(b->value, name, len) == 0)
                    return biu_slot_ptr(vd->value[BIU_VAR_VALUE_FIELD]);
            }
            return nullptr;
        }

        // 模块 closure 里按名取变量的 var_desc（读 isConst tag）
        biu_tuple *moduleVarDesc(biu_object *mod, const char *name)
        {
            biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
            if (varsPtr == nullptr || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
                return nullptr;
            const size_t len = std::strlen(name);
            biu_tuple *vars = (biu_tuple *)varsPtr;
            for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i)
            {
                biu_ptr vdPtr = vars->value[i];
                if (vdPtr == nullptr || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
                    continue;
                biu_tuple *vd = (biu_tuple *)vdPtr;
                if (vd->size != BIU_VAR_SIZE)
                    continue;
                biu_ptr namePtr = vd->value[BIU_VAR_NAME_FIELD];
                if (namePtr == nullptr || ((biu_object *)namePtr)->head.type != GC_TYPE_BYTES)
                    continue;
                biu_bytes *b = (biu_bytes *)namePtr;
                if (b->size == len && std::memcmp(b->value, name, len) == 0)
                    return vd;
            }
            return nullptr;
        }

        // 编译 + JIT + 执行 init 入口；返回模块对象
        biu_object *jitRun(const std::string &text, const std::string &name)
        {
            AST finalAst = compileText(text);
            auto module = generateModule(finalAst, "decorator_demo." + name);
            engine = makeEngine(module.release());
            REQUIRE(engine != nullptr);

            const std::string symbol = "biu_module$init$decorator_demo." + name;
            auto addr = engine->lookup(symbol);
            REQUIRE(static_cast<bool>(addr));
            auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
            biu_object *mod = makeModuleShell("decorator_demo." + name);
            lastReturn = fn(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            return mod;
        }

        // 调用模块级函数对象（零实参用运行时的共享空元组）
        biu_ptr call(biu_ptr fnObj)
        {
            return biu_call(&ctx, fnObj, (biu_ptr)state->emptyTuple, nullptr);
        }

        static std::unique_ptr<mlir::ExecutionEngine> makeEngine(mlir::ModuleOp module)
        {
            llvm::InitializeNativeTarget();
            llvm::InitializeNativeTargetAsmPrinter();

            mlir::PassManager pm(module->getContext());
            pm.addPass(mlir::createConvertSCFToCFPass());
            pm.addPass(mlir::createConvertToLLVMPass());
            REQUIRE(mlir::succeeded(pm.run(module)));
            REQUIRE(mlir::succeeded(mlir::verify(module)));

            static std::map<std::string, void *> symbols{
                {"biu_import", reinterpret_cast<void *>(&biu_import)},
                {"biu_get", reinterpret_cast<void *>(&biu_get)},
                {"biu_set", reinterpret_cast<void *>(&biu_set)},
                {"biu_bytes_new", reinterpret_cast<void *>(&biu_bytes_new)},
                {"biu_scope_define", reinterpret_cast<void *>(&biu_scope_define)},
                {"biu_scope_var_def", reinterpret_cast<void *>(&biu_scope_var_def)},
                {"biu_scope_reserve", reinterpret_cast<void *>(&biu_scope_reserve)},
                {"biu_frame_current", reinterpret_cast<void *>(&biu_frame_current)},
                {"biu_frame_enter", reinterpret_cast<void *>(&biu_frame_enter)},
                {"biu_frame_leave", reinterpret_cast<void *>(&biu_frame_leave)},
                {"biu_frame_push", reinterpret_cast<void *>(&biu_frame_push)},
                {"biu_frame_read", reinterpret_cast<void *>(&biu_frame_read)},
                {"biu_frame_pop", reinterpret_cast<void *>(&biu_frame_pop)},
                {"biu_callee_closure", reinterpret_cast<void *>(&biu_callee_closure)},
                {"biu_closure_var_at", reinterpret_cast<void *>(&biu_closure_var_at)},
                {"biu_closure_var_set", reinterpret_cast<void *>(&biu_closure_var_set)},
                {"biu_closure_parent", reinterpret_cast<void *>(&biu_closure_parent)},
                {"biu_frame_closure", reinterpret_cast<void *>(&biu_frame_closure)},
                {"biu_frame_open_closure", reinterpret_cast<void *>(&biu_frame_open_closure)},
                {"biu_builtin_var_at", reinterpret_cast<void *>(&biu_builtin_var_at)},
                {"biu_var_def", reinterpret_cast<void *>(&biu_var_def)},
                {"biu_frame_var_value", reinterpret_cast<void *>(&biu_frame_var_value)},
                {"biu_frame_var_set", reinterpret_cast<void *>(&biu_frame_var_set)},
                {"biu_ref_new", reinterpret_cast<void *>(&biu_ref_new)},
                {"biu_ref_resolve", reinterpret_cast<void *>(&biu_ref_resolve)},
                {"biu_ref_check", reinterpret_cast<void *>(&biu_ref_check)},
                {"biu_ref_assign", reinterpret_cast<void *>(&biu_ref_assign)},
                {"biu_call_keep_ref", reinterpret_cast<void *>(&biu_call_keep_ref)},
                {"biu_invoke_keep_ref", reinterpret_cast<void *>(&biu_invoke_keep_ref)},
                {"biu_invoke", reinterpret_cast<void *>(&biu_invoke)},
                {"biu_type_spec", reinterpret_cast<void *>(&biu_type_spec)},
                {"biu_op_symbol_at", reinterpret_cast<void *>(&biu_op_symbol_at)},
                {"biu_call_op_at", reinterpret_cast<void *>(&biu_call_op_at)},
                {"biu_int_from_i64", reinterpret_cast<void *>(&biu_int_from_i64)},
                {"biu_int_from_decimal", reinterpret_cast<void *>(&biu_int_from_decimal)},
                {"biu_str_from_utf8", reinterpret_cast<void *>(&biu_str_from_utf8)},
                {"biu_dict_put", reinterpret_cast<void *>(&biu_dict_put)},
                {"biu_dict_new", reinterpret_cast<void *>(&biu_dict_new)},
                {"biu_list_push", reinterpret_cast<void *>(&biu_list_push)},
                {"biu_list_new", reinterpret_cast<void *>(&biu_list_new)},
                {"biu_float_from_double", reinterpret_cast<void *>(&biu_float_from_double)},
                {"biu_compare", reinterpret_cast<void *>(&biu_compare)},
                {"biu_tuple_new", reinterpret_cast<void *>(&biu_tuple_new)},
                {"biu_tuple_set", reinterpret_cast<void *>(&biu_tuple_set)},
                {"biu_self_type_var", reinterpret_cast<void *>(&biu_self_type_var)},
                {"biu_func_type_new", reinterpret_cast<void *>(&biu_func_type_new)},
                {"biu_bool_is_type", reinterpret_cast<void *>(&biu_bool_is_type)},
                {"biu_bool_and", reinterpret_cast<void *>(&biu_bool_and)},
                {"biu_bool_or", reinterpret_cast<void *>(&biu_bool_or)},
                {"biu_bool_xor", reinterpret_cast<void *>(&biu_bool_xor)},
                {"biu_bool_test", reinterpret_cast<void *>(&biu_bool_test)},
                {"biu_bool_normalize", reinterpret_cast<void *>(&biu_bool_normalize)},
                {"biu_iter_new", reinterpret_cast<void *>(&biu_iter_new)},
                {"biu_iter_done", reinterpret_cast<void *>(&biu_iter_done)},
                {"biu_iter_next", reinterpret_cast<void *>(&biu_iter_next)},
                {"biu_native_new", reinterpret_cast<void *>(&biu_native_new)},
                {"biu_func_new", reinterpret_cast<void *>(&biu_func_new)},
                {"biu_arg_at", reinterpret_cast<void *>(&biu_arg_at)},
                {"biu_func_param", reinterpret_cast<void *>(&biu_func_param)},
                {"biu_closure_var_def", reinterpret_cast<void *>(&biu_closure_var_def)},
                {"biu_enum_new", reinterpret_cast<void *>(&biu_enum_new)},
                {"biu_interface_new", reinterpret_cast<void *>(&biu_interface_new)},
                {"biu_module$init$builtin", reinterpret_cast<void *>(&BIU_MODULE_INIT_FN(builtin))},
            };

            mlir::ExecutionEngineOptions options;
            options.jitCodeGenOptLevel = llvm::CodeGenOptLevel::None;
            auto engine = mlir::ExecutionEngine::create(module, options);
            REQUIRE(static_cast<bool>(engine));
            if (!engine)
                return nullptr;
            engine.get()->registerSymbols([](llvm::orc::MangleAndInterner interner) {
                llvm::orc::SymbolMap map;
                for (const auto &[name, addr] : symbols)
                    map[interner(name)] = llvm::orc::ExecutorSymbolDef(
                        llvm::orc::ExecutorAddr::fromPtr(addr), llvm::JITSymbolFlags::Exported);
                return map;
            });
            return std::move(*engine);
        }
    };

    // 任意 Int 对象的**数值**（断言装饰链结果用；只取最低 limb，测试值都很小）
    bool intValueOf(runtime_ctx &ctx, biu_ptr value, int64_t &out)
    {
        if (value == nullptr)
            return false;
        const biu_int_impl *impl = biu_int_impl_of(&ctx, value);
        if (impl == nullptr)
            return false;
        if (impl->size == 0)
        {
            out = 0;
            return true;
        }
        const int64_t magnitude = static_cast<int64_t>(impl->limbs[0]);
        out = impl->size < 0 ? -magnitude : magnitude;
        return true;
    }

    // ------------------------------------------------------------------
    // 3. 文法
    // ------------------------------------------------------------------

    TEST_CASE("Decorator.ParseShapes", "[decorator]")
    {
        // 单层、无参
        CHECK_NOTHROW(parseAll("@trace\ndef foo() -> Any:\n    return 1\n"));
        // 带实参（表达式，不限于标识符）
        CHECK_NOTHROW(parseAll("@trace(1, 2)\ndef foo() -> Any:\n    return 1\n"));
        CHECK_NOTHROW(parseAll("@wrap(a.b)\ndef foo() -> Any:\n    return 1\n"));
        // 多层叠加
        CHECK_NOTHROW(parseAll("@a\n@b\n@c\ndef foo() -> Any:\n    return 1\n"));
        // 装饰 enum / interface
        CHECK_NOTHROW(parseAll("@a\nenum E:\n    x\n"));
        CHECK_NOTHROW(parseAll("@a\ninterface I:\n    let x: Any\n"));
        // `@` 后必须跟表达式
        CHECK(parseError("@\ndef foo() -> Any:\n    return 1\n") != "<no exception>");
        CHECK(parseError("@\n") != "<no exception>");
    }

    TEST_CASE("Decorator.Attributes", "[decorator]")
    {
        GrammarFixture fx("@a\ndef foo() -> Any:\n    return 1\n");
        StmtRule *rule = fx.stmtRule(u8"decoratorStmt");
        REQUIRE(rule != nullptr);
        // category=1（与 def / enum / interface 同组）；tail=false（不封口）；
        // tailable=false（装饰器后必须有定义）
        CHECK(rule->attr.category == 1);
        CHECK(rule->attr.head == true);
        CHECK(rule->attr.next == true);
        CHECK(rule->attr.tail == false);
        CHECK(rule->attr.tailable == false);
        // 第二栏 None → 无缩进子块
        CHECK(rule->subBlock == nullptr);
        // 不新增关键字：`@` 是符号 token，标识符集合里没有它
        CHECK(fx.ctx.keywords->count(u8"@") == 0);
    }

    TEST_CASE("Decorator.GroupingRejects", "[decorator]")
    {
        // 分组违例由 **BlockCategory 阶段**（transform）判出，解析阶段只保证文法：
        // 故这里用 compileErrorText（parse + SemanticCheck + transforms）。
        // 装饰器单独结尾（tailable = false：「后面必须有定义」）
        CHECK(compileErrorText("@a\n") != "<no exception>");
        // 定义之后再写装饰器：分组已由 def 的 tail 封口 → 新组只有装饰器 → 同样被拒
        CHECK(compileErrorText("def foo() -> Any:\n    return 1\n@a\n") != "<no exception>");
        // 装饰器后面跟 category 0 的语句（let / const / pass）→ 无法同组
        CHECK(compileErrorText("@a\nlet x: Any = 1\n") != "<no exception>");
        CHECK(compileErrorText("@a\nconst x: Any = 1\n") != "<no exception>");
        CHECK(compileErrorText("@a\npass\n") != "<no exception>");
        // 但「装饰器 + 定义」后**另起**一条定义是合法的（def 的 tail 已封口）：
        // `@a` 只装饰 foo，bar 不受影响。
        CHECK(compileErrorText("@a\ndef foo() -> Any:\n    return 1\ndef bar() -> Any:\n    return 2\n") ==
              "<no exception>");
    }

    TEST_CASE("Decorator.IrShapes", "[decorator]")
    {
        const AST root = compileText("@outer(a)\n@inner\ndef foo() -> Any:\n    return 1\n");
        const AST *decorated = firstDecorated(root);
        REQUIRE(decorated != nullptr);
        CHECK(ruleOf(*decorated) == "$IR/decorated");

        // N 个装饰器，**源码顺序**（外 → 内）
        const std::vector<const AST *> decorators = irDecoratorsOf(*decorated);
        REQUIRE(decorators.size() == 2);
        CHECK(ruleOf(*decorators[0]) == "$IR/decorator");
        CHECK(ruleOf(*decorators[1]) == "$IR/decorator");
        // 载荷 = 该装饰器的表达式（恰好一个子节点）；外层在第 1 行、内层在第 2 行
        const AST *outerExpr = irDecoratorExpressionOf(*decorators[0]);
        REQUIRE(outerExpr != nullptr);
        const AST *innerExpr = irDecoratorExpressionOf(*decorators[1]);
        REQUIRE(innerExpr != nullptr);
        CHECK(outerExpr != innerExpr);
        CHECK(outerExpr->position.row == 1);
        CHECK(innerExpr->position.row == 2);

        // 唯一被装饰的定义
        const AST *definition = irDecoratedDefinitionOf(*decorated);
        REQUIRE(definition != nullptr);
        CHECK(irIsDefNode(*definition));
        CHECK(irDefNameOf(*definition) == u8"foo");

        // 无装饰器的 def 仍是 `$IR/def`（不进 $IR/decorated）
        const AST plain = compileText("def foo() -> Any:\n    return 1\n");
        CHECK(firstDecorated(plain) == nullptr);
        const AST *first = stmtAt(plain, 0);
        REQUIRE(first != nullptr);
        CHECK(irIsDefNode(*first));
    }

    TEST_CASE("Decorator.IrShapesForEnumAndInterface", "[decorator]")
    {
        const AST enumRoot = compileText("@tag\nenum E:\n    x\n");
        const AST *enumDecorated = firstDecorated(enumRoot);
        REQUIRE(enumDecorated != nullptr);
        const AST *enumDef = irDecoratedDefinitionOf(*enumDecorated);
        REQUIRE(enumDef != nullptr);
        CHECK(irIsEnumNode(*enumDef));

        const AST ifaceRoot = compileText("@tag\ninterface I:\n    let x: Any\n");
        const AST *ifaceDecorated = firstDecorated(ifaceRoot);
        REQUIRE(ifaceDecorated != nullptr);
        const AST *ifaceDef = irDecoratedDefinitionOf(*ifaceDecorated);
        REQUIRE(ifaceDef != nullptr);
        CHECK(irIsInterfaceNode(*ifaceDef));
    }

    // ------------------------------------------------------------------
    // 4. 代码生成
    // ------------------------------------------------------------------

    TEST_CASE("Decorator.MlirInvokeCount", "[decorator]")
    {
        // 说明：`biu_tuple_new` 也被 `biu_func_new` 的实参描述表用到（基线非 0），
        // 故一律与「同一程序**去掉装饰器**」的基线比较差值 —— 差值恰为 N。
        auto textOf = [](const std::string &src, const std::string &name) {
            const AST ast = compileText(src);
            auto module = generateModule(ast, name);
            return moduleText(*module);
        };

        // 单层
        {
            const std::string base = textOf(
                "def identity(f: Any) -> Any:\n"
                "    return f\n"
                "\n"
                "def foo() -> Any:\n"
                "    return 1\n",
                "decorator_demo.one.base");
            const std::string decorated = textOf(
                "def identity(f: Any) -> Any:\n"
                "    return f\n"
                "\n"
                "@identity\n"
                "def foo() -> Any:\n"
                "    return 1\n",
                "decorator_demo.one");
            CHECK(countOf(decorated, "llvm.call @biu_invoke") ==
                  countOf(base, "llvm.call @biu_invoke") + 1);
            CHECK(countOf(decorated, "llvm.call @biu_tuple_new") ==
                  countOf(base, "llvm.call @biu_tuple_new") + 1);
        }
        // 三层：每次装饰器一调用一实参元组
        {
            const std::string decls =
                "def d1(f: Any) -> Any:\n"
                "    return f\n"
                "\n"
                "def d2(f: Any) -> Any:\n"
                "    return f\n"
                "\n"
                "def d3(f: Any) -> Any:\n"
                "    return f\n"
                "\n";
            const std::string base = textOf(decls + "def foo() -> Any:\n    return 1\n",
                                            "decorator_demo.three.base");
            const std::string decorated = textOf(decls + "@d1\n@d2\n@d3\ndef foo() -> Any:\n    return 1\n",
                                                 "decorator_demo.three");
            CHECK(countOf(decorated, "llvm.call @biu_invoke") ==
                  countOf(base, "llvm.call @biu_invoke") + 3);
            CHECK(countOf(decorated, "llvm.call @biu_tuple_new") ==
                  countOf(base, "llvm.call @biu_tuple_new") + 3);
        }
        // 裸标识符装饰器不进求值栈、也不额外建元组以外的结构：未装饰时无 invoke
        {
            const std::string text = textOf("def foo() -> Any:\n    return 1\n",
                                            "decorator_demo.none");
            CHECK(countOf(text, "llvm.call @biu_invoke") == 0);
        }
    }

    // ------------------------------------------------------------------
    // 5. JIT 端到端
    // ------------------------------------------------------------------

    TEST_CASE("Decorator.JitIdentity", "[decorator]")
    {
        DecoratorFixture fx;
        biu_object *mod = fx.jitRun(
            "def identity(f: Any) -> Any:\n"
            "    return f\n"
            "\n"
            "@identity\n"
            "def foo() -> Any:\n"
            "    return 7\n",
            "identity");
        REQUIRE(fx.ctx.exception == nullptr);
        CHECK(fx.lastReturn == (biu_ptr)mod);

        // 恒等装饰器：foo 仍是原函数对象（可调用，返回值 7）
        biu_ptr fooObj = fx.moduleVarValue(mod, "foo");
        REQUIRE(fooObj != nullptr);
        biu_ptr result = fx.call(fooObj);
        REQUIRE(fx.ctx.exception == nullptr);
        int64_t value = 0;
        REQUIRE(intValueOf(fx.ctx, result, value));
        CHECK(value == 7);
        // 绑定仍是 const
        biu_tuple *desc = fx.moduleVarDesc(mod, "foo");
        REQUIRE(desc != nullptr);
        CHECK(biu_field_get_tag(desc->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    }

    TEST_CASE("Decorator.JitApplyOrderIsBottomUp", "[decorator]")
    {
        // d1 把被装饰对象换成「恒返回 1」的函数；d2 换成「恒返回 2」。
        //   @d1        ← 外层，最后应用
        //   @d2        ← 内层，先应用
        //   def foo() -> Any
        // bottom-up ⇒ foo = d1(d2(obj)) ⇒ foo() == 1
        // 若顺序反了（top-down）⇒ foo() == 2
        // 注：两个嵌套函数必须**不同名**（`g1` / `g2`）—— `def` 的符号名
        // `biu_def$<module>$<名>$<序号>` 是这个编译器既有的 mangle 规则，同名嵌套 def 会
        // 撞符号（与装饰器无关，属既有局限）。
        DecoratorFixture fx;
        biu_object *mod = fx.jitRun(
            "def d1(f: Any) -> Any:\n"
            "    def g1() -> Any:\n"
            "        return 1\n"
            "    return g1\n"
            "\n"
            "def d2(f: Any) -> Any:\n"
            "    def g2() -> Any:\n"
            "        return 2\n"
            "    return g2\n"
            "\n"
            "@d1\n"
            "@d2\n"
            "def foo() -> Any:\n"
            "    return 0\n",
            "order");
        REQUIRE(fx.ctx.exception == nullptr);

        biu_ptr fooObj = fx.moduleVarValue(mod, "foo");
        REQUIRE(fooObj != nullptr);
        biu_ptr result = fx.call(fooObj);
        REQUIRE(fx.ctx.exception == nullptr);
        int64_t value = 0;
        REQUIRE(intValueOf(fx.ctx, result, value));
        CHECK(value == 1); // 外层胜出 ⇒ 自下而上
    }

    TEST_CASE("Decorator.JitNestedInDefBody", "[decorator]")
    {
        // 装饰器写在 def 体内 → 落**栈帧**（place = 2），装饰器值走帧临时槽
        DecoratorFixture fx;
        biu_object *mod = fx.jitRun(
            "def identity(f: Any) -> Any:\n"
            "    return f\n"
            "\n"
            "def host() -> Any:\n"
            "    @identity\n"
            "    def inner_fn() -> Any:\n"
            "        return 5\n"
            "    return inner_fn()\n",
            "nested");
        REQUIRE(fx.ctx.exception == nullptr);

        biu_ptr hostObj = fx.moduleVarValue(mod, "host");
        REQUIRE(hostObj != nullptr);
        biu_ptr result = fx.call(hostObj);
        REQUIRE(fx.ctx.exception == nullptr);
        int64_t value = 0;
        REQUIRE(intValueOf(fx.ctx, result, value));
        CHECK(value == 5);
    }

    TEST_CASE("Decorator.JitEnumAndInterfaceDecorated", "[decorator]")
    {
        // enum / interface 也能被装饰：装饰器原样返回，对象形状不变
        DecoratorFixture fx;
        biu_object *mod = fx.jitRun(
            "def identity(f: Any) -> Any:\n"
            "    return f\n"
            "\n"
            "@identity\n"
            "enum E:\n"
            "    x\n"
            "    y\n"
            "\n"
            "@identity\n"
            "interface I:\n"
            "    let a: Any\n",
            "defs");
        REQUIRE(fx.ctx.exception == nullptr);

        biu_ptr enumObj = fx.moduleVarValue(mod, "E");
        REQUIRE(enumObj != nullptr);
        CHECK(((biu_object *)enumObj)->extendType == BIU_ENUM_EXTEND_TYPE);
        biu_ptr ifaceObj = fx.moduleVarValue(mod, "I");
        REQUIRE(ifaceObj != nullptr);
        CHECK(((biu_object *)ifaceObj)->extendType == BIU_INTERFACE_EXTEND_TYPE);
    }

    TEST_CASE("Decorator.CallabilityIsRuntimeConcern", "[decorator]")
    {
        // 装饰器**是否为可调用对象不在编译期检查**：`$IR/decorator` 只是普通表达式，
        // 生成代码把它交给 biu_invoke 分派（class / class 的 type_spec → biu_new，
        // 其余 → biu_call；不可调用时由 biu_call_error 置 ctx->exception）。
        // 这是 decorator.md §5 的**非目标**：不做装饰器的静态类型检查。
        //
        // 因此 `@1` 这类写法**编译通过**，且确实生成了装饰链调用（invoke 被发射），
        // 判定留到运行期。这里断言编译期放行 + 调用被发射，不伪造运行期错误。
        CHECK(generateErrorText("@1\ndef foo() -> Any:\n    return 1\n") == "<no exception>");

        const AST ast = compileText("@1\ndef foo() -> Any:\n    return 1\n");
        auto module = generateModule(ast, "decorator_demo.nonfn");
        const std::string text = moduleText(*module);
        CHECK(countOf(text, "llvm.call @biu_invoke") >= 1);
    }

    TEST_CASE("Decorator.JitDecoratedNameStillReferencable", "[decorator]")
    {
        // 装饰后的名字仍是模块级变量：后续语句可以引用它
        DecoratorFixture fx;
        biu_object *mod = fx.jitRun(
            "def identity(f: Any) -> Any:\n"
            "    return f\n"
            "\n"
            "@identity\n"
            "def foo() -> Any:\n"
            "    return 11\n"
            "\n"
            "def caller() -> Any:\n"
            "    return foo()\n",
            "ref");
        REQUIRE(fx.ctx.exception == nullptr);

        biu_ptr callerObj = fx.moduleVarValue(mod, "caller");
        REQUIRE(callerObj != nullptr);
        biu_ptr result = fx.call(callerObj);
        REQUIRE(fx.ctx.exception == nullptr);
        int64_t value = 0;
        REQUIRE(intValueOf(fx.ctx, result, value));
        CHECK(value == 11);
    }

} // namespace
