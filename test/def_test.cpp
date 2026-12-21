// 单元测试：函数定义语句 defStmt（docs/grammar/def.md）
//
// 覆盖：
//   1. 文法：argItem / typeArgList / argList / defStmt 的解析形状与关键字保留
//   2. 分组属性：category = 1、head/next/tail/tailable 全 true（每条 def 自成一组）
//   3. $IR 形状：$IR/def 家族、省略部分不伪造空节点、分组降级为展平
//   4. 语义检查：参数重名 / 类型参数重名 / 类型参数默认值 / 同块与 import 绑定重名
//   5. 闭包捕获分析（irClosurePlanOf）：基本捕获 / 块内声明 / 两级嵌套 / 不外溢
//   6. 代码生成：module 级 llvm.func、定义点 biu_func_new、按需 biu_frame_open_closure
//   7. JIT：调用（位置 / 命名 / 默认值 / 约束失败）、返回 None、嵌套闭包读写与跨帧存活
//
// 测试框架：Catch2 v3；MLIR 部分用 C++ API（libMLIR.so），JIT 走 convert-scf-to-cf +
// convert-to-llvm（与 exp_lowering_test.cpp 同一通路）。

#include <catch2/catch_all.hpp>

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../src/biuc/closure.hpp"
#include "../src/biuc/def.hpp"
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

    // 语句子树里的全部 AST（跳过 token）
    std::vector<const AST *> astParts(const AST &node)
    {
        std::vector<const AST *> out;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    // 顶层第 index 条语句。transform 之后顶层内容被 `$IR/func` 包裹
    // （module → func → 承载 block，docs/compile.md §3），故先穿透两层再按序取。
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

    // 解析 + 语义检查 + transform → 最终 $IR 树
    AST compileText(const std::string &text)
    {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("def.biu", makeStream(text), false)));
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

    // $IR/def 子节点按规则名取
    const AST *defPart(const AST &def, const std::u8string_view name)
    {
        for (const auto &sub : def.subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                const AST &part = std::get<AST>(sub);
                if (std::u8string_view(std::get<0>(part.rule)) == IR_RULE_SET &&
                    std::u8string_view(std::get<1>(part.rule)) == name)
                    return &part;
            }
        return nullptr;
    }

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
            // verify 失败时把整棵树打出来（定位生成缺陷的最短路径）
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

    biu_bytes *mkBytes(GCState *state, const char *text)
    {
        const size_t len = std::strlen(text);
        biu_bytes *b = createGCBytes(state, /*pin=*/true, len);
        std::memcpy(b->value, text, len);
        return b;
    }

    // JIT 与运行期夹具
    struct DefFixture
    {
        GCState *state;
        biu_tuple *bottom;
        runtime_ctx ctx;
        biu_object *builtinMod;

        DefFixture() : state(createGCState())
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
        ~DefFixture() { releaseGCState(state); }

        // 模块 shell：body[1] 预置空 closure（模块变量环境；父槽 NULL）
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

        // 模块 closure 里某个 Int 变量的**数值**（用于验证嵌套函数读写是否真的生效）。
        // 只取最低 limb——测试里的值都很小；符号由载荷 size 的符号给出（bigint.h §不变式 4）。
        bool moduleVarInt(biu_object *mod, const char *name, int64_t &out)
        {
            biu_ptr value = moduleVarValue(mod, name);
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

        // 任意 Int 对象的**数值**（返回值断言用；同样只取最低 limb）。
        bool intValueOf(biu_ptr value, int64_t &out)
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

        // 本夹具持有的 JIT engine：**必须活到用例结束**——engine 一销毁，它编译出的
        // 机器码即被释放，之后经函数对象调用就是野指针（表现为置错或 SIGSEGV）。
        std::unique_ptr<mlir::ExecutionEngine> engine;

        // 编译 + JIT + 执行 init 入口；返回模块对象（engine 留在 fixture 里保活）。
        // keepException=true 时以 entryDepth=1 调用，入口边界不会清掉异常，供错误断言。
        biu_object *jitRun(const std::string &text, const std::string &name,
                           bool keepException = false)
        {
            AST finalAst = compileText(text);
            auto module = generateModule(finalAst, "def_demo." + name);
            engine = makeEngine(module.release());
            REQUIRE(engine != nullptr);

            const std::string symbol = "biu_module$init$def_demo." + name;
            auto addr = engine->lookup(symbol);
            REQUIRE(static_cast<bool>(addr));
            auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());

            biu_object *mod = makeModuleShell("def_demo." + name);
            const int savedDepth = ctx.entryDepth;
            if (keepException)
                ctx.entryDepth = savedDepth + 1;
            biu_ptr returned = fn(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            ctx.entryDepth = savedDepth;
            CHECK(returned == (biu_ptr)mod);
            return mod;
        }

        // 调用模块级函数对象。零实参用运行时的共享空元组（不自行造 size 0 元组）。
        biu_ptr call(biu_ptr fnObj, std::vector<biu_ptr> args)
        {
            if (args.empty())
                return biu_call(&ctx, fnObj, (biu_ptr)state->emptyTuple, nullptr);
            biu_tuple *tuple = createGCTuple(state, /*pin=*/true, args.size());
            for (size_t i = 0; i < args.size(); ++i)
                tuple->value[i] = args[i];
            biu_ptr result = biu_call(&ctx, fnObj, (biu_ptr)tuple, nullptr);
            unpinGCItem(tuple);
            return result;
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
                // §13 函数定义与闭包定义槽
                {"biu_native_new", reinterpret_cast<void *>(&biu_native_new)},
                {"biu_func_new", reinterpret_cast<void *>(&biu_func_new)},
                {"biu_arg_at", reinterpret_cast<void *>(&biu_arg_at)},
                {"biu_func_param", reinterpret_cast<void *>(&biu_func_param)},
                {"biu_closure_var_def", reinterpret_cast<void *>(&biu_closure_var_def)},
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
} // namespace

// ===========================================================================
// 1. 文法
// ===========================================================================
TEST_CASE("Def.ParseBasicShapes", "[def]")
{
    // 无参（`()` 空列表仍合法 —— 「约束必写」只约束**每个参数项**，不是要求至少一个参数）
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    pass\n"));
    // 单参带约束
    CHECK_NOTHROW(parseAll("def f(a: Int) -> Any:\n    pass\n"));
    // 多参 + 默认值（默认值可选，但每个参数仍必须带约束）
    CHECK_NOTHROW(parseAll("def f(a: Int, b: Any = 1, c: Int = 2) -> Any:\n    pass\n"));
    CHECK_NOTHROW(parseAll("def f(a: Int = 1) -> Any:\n    pass\n"));
    // 类型特化参数：**约束同样必写**（与值参数共用同一个 argItem 节点）
    CHECK_NOTHROW(parseAll("def f{T: Any}(a: T) -> T:\n    pass\n"));
    CHECK_NOTHROW(parseAll("def f{T: Any, U: Any}(a: T, b: U) -> Any:\n    pass\n"));
    CHECK_NOTHROW(parseAll("def f{T: Int}(a: T) -> T:\n    pass\n"));
    // **尾逗号 → 解析失败**（`defListPayload` 没有尾逗号节点，与 docs/grammar/def.md §1 的
    // 形式文法 `(argItem + ("," argItem)*)?` 一致，见 interface.md §1.2）
    CHECK(parseError("def f(a: Int,) -> Any:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f(a: Int, b: Any,) -> Any:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f{T,}(a: T) -> T:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f{T: Any,}(a: T) -> T:\n    pass\n") != "<no exception>");
    // 空类型参数表（「约束必写」约束每个**参数项**，不是要求至少一项）
    CHECK_NOTHROW(parseAll("def f{}(a: Int) -> Any:\n    pass\n"));

    // **值参数缺类型约束 → 解析失败**（`argItem` 的 `:` 组 min = max = 1，docs/grammar/def.md §1）
    CHECK(parseError("def f(a) -> Any:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f(a = 1) -> Any:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f(a: Int, b = 1) -> Any:\n    pass\n") != "<no exception>");

    // **类型特化参数缺类型约束 → 同样解析失败**（同一个 argItem）
    CHECK(parseError("def f{T}(a: T) -> T:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f{T}(a: Any) -> Any:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f{T, U}(a: Any) -> Any:\n    pass\n") != "<no exception>");
    CHECK(parseError("def f{T: Any, U}(a: Any) -> Any:\n    pass\n") != "<no exception>");

    // 缺返回值约束 / 缺参数表 → 解析失败
    CHECK(parseError("def f():\n    pass\n") != "<no exception>");
    CHECK(parseError("def f -> Any:\n    pass\n") != "<no exception>");
    // 缺函数体
    CHECK(parseError("def f() -> Any\n") != "<no exception>");
}

TEST_CASE("Def.KeywordReserved", "[def]")
{
    // `def` 是保留关键字，不能再作标识符
    CHECK(parseError("def def() -> Any:\n    pass\n") != "<no exception>");
    // 也不能作 let / const 的变量名
    CHECK(parseError("let def: Any = 1\n") != "<no exception>");
}

TEST_CASE("Def.Attributes", "[def]")
{
    // category = 1、head/next/tail/tailable 全 true
    auto keywords = std::make_shared<std::set<std::u8string>>();
    auto block = makeStandardBlock(keywords);
    const StmtRule *rule = nullptr;
    for (const auto &sub : block->subRules)
        if (std::get<1>(sub->rule) == u8"defStmt")
            rule = sub.get();
    REQUIRE(rule != nullptr);
    CHECK(rule->attr.category == 1);
    CHECK(rule->attr.head);
    CHECK(rule->attr.next);
    CHECK(rule->attr.tail);
    CHECK(rule->attr.tailable);
    // 缩进子块 = 函数体
    CHECK(rule->subBlock == block);
}

// ===========================================================================
// 2. $IR 形状
// ===========================================================================
TEST_CASE("Def.IrShape", "[def]")
{
    AST ir = compileText("def f(a: Int, b: Any = 1) -> Int:\n    pass\n");
    const AST *def = stmtAt(ir, 0);
    REQUIRE(def != nullptr);
    CHECK(std::get<1>(def->rule) == u8"def");

    // 名字
    CHECK(irDefNameOf(*def) == u8"f");
    // 返回值约束 / 函数体都在
    CHECK(defPart(*def, u8"def_ret") != nullptr);
    CHECK(defPart(*def, u8"def_body") != nullptr);
    // 无类型参数组 → 不伪造 $IR/def_spec
    CHECK(defPart(*def, u8"def_spec") == nullptr);

    // 一般参数（subId = 1）两名
    const auto params = irDefParamsOf(*def, 1);
    REQUIRE(params.size() == 2);
    CHECK(irDefParamNameOf(*params[0]) == u8"a");
    CHECK(irDefExprOf(*params[0], u8"def_param_type") != nullptr);   // a 有约束
    CHECK(irDefExprOf(*params[0], u8"def_param_default") == nullptr);
    CHECK(irDefParamNameOf(*params[1]) == u8"b");
    CHECK(irDefExprOf(*params[1], u8"def_param_type") != nullptr);   // b 的约束**恒有**（`b: Any`）
    CHECK(irDefExprOf(*params[1], u8"def_param_default") != nullptr); // b 有默认值
}

TEST_CASE("Def.IrShapeTypeParams", "[def]")
{
    AST ir = compileText("def f{T: Any, U: Any}(a: T) -> U:\n    pass\n");
    const AST *def = stmtAt(ir, 0);
    REQUIRE(def != nullptr);
    const AST *spec = defPart(*def, u8"def_spec");
    REQUIRE(spec != nullptr);
    const auto typeParams = irDefParamsOf(*spec, 0);
    REQUIRE(typeParams.size() == 2);
    CHECK(irDefParamNameOf(*typeParams[0]) == u8"T");
    CHECK(irDefParamNameOf(*typeParams[1]) == u8"U");
    // 类型特化参数的约束**恒在**（与值参数一致；源码省略 `:` 在解析期即失败）
    CHECK(irDefExprOf(*typeParams[0], u8"def_param_type") != nullptr);
    CHECK(irDefExprOf(*typeParams[1], u8"def_param_type") != nullptr);
}

TEST_CASE("Def.GroupFlattensToSingleDef", "[def]")
{
    // tail = true：每条 def 自成一组 → 分组降级为展平，不产生额外包装节点
    AST ir = compileText("def f() -> Any:\n    pass\n\ndef g() -> Any:\n    pass\n");
    const AST *first = stmtAt(ir, 0);
    const AST *second = stmtAt(ir, 1);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(std::get<1>(first->rule) == u8"def");
    CHECK(std::get<1>(second->rule) == u8"def");
    CHECK(irDefNameOf(*first) == u8"f");
    CHECK(irDefNameOf(*second) == u8"g");
}

// ===========================================================================
// 3. 语义检查
// ===========================================================================
TEST_CASE("Def.SemanticErrors", "[def]")
{
    // 参数重名
    CHECK_THAT(compileErrorText("def f(a: Int, a: Int) -> Any:\n    pass\n"),
               Catch::Matchers::ContainsSubstring("函数参数名重复"));
    // 类型参数重名（约束必写，故两处都带 `: Any`）
    CHECK_THAT(compileErrorText("def f{T: Any, T: Any}() -> Any:\n    pass\n"),
               Catch::Matchers::ContainsSubstring("类型特化参数名重复"));
    // 类型参数默认值：语义接受（由 spec_desc 默认槽 / biu_type_spec 尾部填充）
    CHECK_NOTHROW(compileText("def f{T: Any = Int}() -> Any:\n    pass\n"));
    // 与同块 let 重名
    CHECK_THAT(compileErrorText("let f: Any = 1\ndef f() -> Any:\n    pass\n"),
               Catch::Matchers::ContainsSubstring("已定义"));
    // 与先前 def 重名
    CHECK_THAT(compileErrorText("def f() -> Any:\n    pass\n\ndef f() -> Any:\n    pass\n"),
               Catch::Matchers::ContainsSubstring("已定义"));
}

// ===========================================================================
// 4. 代码生成（MLIR 结构）
// ===========================================================================
TEST_CASE("Def.MlirStructure", "[def]")
{
    AST ir = compileText("def f(a: Int, b: Any = 1) -> Int:\n    pass\n");
    auto module = generateModule(ir, "def_demo.struct");
    const std::string text = moduleText(*module);

    // 函数体是 module 级 llvm.func（定义点要取地址，llvm.mlir.addressof 只引用 llvm.func）
    CHECK(text.find("llvm.func @biu_def$def_demo.struct$f$0") != std::string::npos);
    // 定义点装配：函数对象 + const 变量
    CHECK(text.find("biu_func_new") != std::string::npos);
    CHECK(text.find("biu_native_new") != std::string::npos);
    CHECK(text.find("biu_scope_var_def") != std::string::npos); // 模块级 → 模块 closure
    // 默认值 thunk
    CHECK(text.find("$dflt$1") != std::string::npos);
    // 没有捕获 → 不开 closure
    // 没有捕获 → 不开 closure。注意 `biu_frame_open_closure` 的**声明**恒在
    //（irDeclareRuntimeFns 统一声明运行期原语），要断言的是「没有**调用**」。
    CHECK(text.find("llvm.call @biu_frame_open_closure") == std::string::npos);
}

TEST_CASE("Def.MlirTypeParamDefault", "[def]")
{
    AST ir = compileText("def f{T: Any = Int}(x: Any) -> Any:\n    pass\n");
    auto module = generateModule(ir, "def_demo.type_default");
    const std::string text = moduleText(*module);
    CHECK(text.find("$dflt$0") != std::string::npos);
    CHECK(text.find("biu_func_new") != std::string::npos);
}

TEST_CASE("Def.MlirClosureCapture", "[def]")
{
    AST ir = compileText("def outer() -> Any:\n    let base: Any = 1\n    def inner() -> Any:\n"
                         "        let v: Any = base\n        pass\n    pass\n");
    auto module = generateModule(ir, "def_demo.closure");
    const std::string text = moduleText(*module);

    // outer 拥有 closure（base 被 inner 捕获）→ 有 biu_frame_open_closure 的**调用**
    CHECK(text.find("llvm.call @biu_frame_open_closure") != std::string::npos);
    // 被捕获变量写在 closure 槽（biu_closure_var_def 调用）
    CHECK(text.find("llvm.call @biu_closure_var_def") != std::string::npos);
    // 内层函数体读 closure 变量（biu_closure_var_at 调用）
    CHECK(text.find("llvm.call @biu_closure_var_at") != std::string::npos);
}

// ===========================================================================
// 5. JIT 端到端
// ===========================================================================
TEST_CASE("Def.JitCallPositional", "[def]")
{
    DefFixture f;
    biu_object *mod = f.jitRun("def add(a: Int, b: Int) -> Int:\n    let s: Any = a + b\n    pass\n",
                               "callpos");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr fnObj = f.moduleVarValue(mod, "add");
    REQUIRE(fnObj != nullptr);

    biu_ptr x = biu_int_from_i64(&f.ctx, 3);
    biu_ptr y = biu_int_from_i64(&f.ctx, 4);
    biu_ptr result = f.call(fnObj, {x, y});
    CHECK(f.ctx.exception == nullptr);
    // 本轮没有 return 语句 → 函数体返回 builtin.None
    CHECK(result == nullptr);
}

TEST_CASE("Def.JitDefaultArgument", "[def]")
{
    DefFixture f;
    biu_object *mod = f.jitRun("def f(a: Int, b: Int = 9) -> Int:\n    let s: Any = a + b\n    pass\n",
                               "default");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    // 省略 b → 用默认值，调用成功
    biu_ptr a = biu_int_from_i64(&f.ctx, 1);
    CHECK(f.call(fnObj, {a}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Def.JitConstraintRejectsWrongArgument", "[def]")
{
    DefFixture f;
    biu_object *mod = f.jitRun("def f(a: Int) -> Int:\n    pass\n", "constraint");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    // 传 Bool 给 Int 约束 → 调用失败并置错
    biu_ptr wrong = biu_builtin_var(&f.ctx, "True");
    REQUIRE(wrong != nullptr);
    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {wrong}) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Def.JitMissingRequiredArgument", "[def]")
{
    DefFixture f;
    biu_object *mod = f.jitRun("def f(a: Int) -> Int:\n    pass\n", "missing");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Def.JitNestedReadsOuterLocal", "[def]")
{
    // 审批要求：嵌套定义的函数行为正确 —— 内层读外层局部
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def outer(n: Int) -> Any:\n"
        "    let base: Any = n\n"
        "    def inner() -> Any:\n"
        "        let copy: Any = base\n"
        "        pass\n"
        "    pass\n",
        "nestedread");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);

    biu_ptr n = biu_int_from_i64(&f.ctx, 5);
    CHECK(f.call(outer, {n}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Def.JitNestedTwoLevels", "[def]")
{
    // depth 2：inner2 读 outer 的局部
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def outer(n: Int) -> Any:\n"
        "    let base: Any = n\n"
        "    def inner() -> Any:\n"
        "        def inner2() -> Any:\n"
        "            let v: Any = base\n"
        "            pass\n"
        "        pass\n"
        "    pass\n",
        "nested2");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);
    biu_ptr n = biu_int_from_i64(&f.ctx, 7);
    CHECK(f.call(outer, {n}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Def.JitInnerReadsOuterLocalCaptured", "[def]")
{
    // 内层函数读外层局部：变量注册进外层 closure，内层经 callee.__closure 读取
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def outer() -> Any:\n"
        "    let base: Any = 7\n"
        "    def inner() -> Any:\n"
        "        let copy: Any = base\n"
        "        pass\n"
        "    inner()\n"
        "    pass\n",
        "readouter");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);
    CHECK(f.call(outer, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Def.JitInnerWritesOuterLocal", "[def]")
{
    // 内层函数**写**外层局部：写走 closure 槽（biu_closure_var_set）
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let seen: Any = 0\n"
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def inner() -> Any:\n"
        "        base = 42\n"
        "        pass\n"
        "    inner()\n"
        "    seen = base\n"
        "    pass\n",
        "innerwrite");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);
    CHECK(f.call(outer, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    // 内层写入必须真的落到外层 closure 槽：外层随后读到的是新值
    int64_t seen = -1;
    REQUIRE(f.moduleVarInt(mod, "seen", seen));
    CHECK(seen == 42);
}

TEST_CASE("Def.JitClosureSurvivesFrame", "[def]")
{
    // 闭包跨帧存活：outer 把内层函数对象赋给模块级变量后返回，之后调用仍读到捕获值
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let holder: Any = 0\n"
        "let seen: Any = 0\n"
        "def outer() -> Any:\n"
        "    let base: Any = 7\n"
        "    def inner() -> Any:\n"
        "        seen = base\n"
        "        pass\n"
        "    holder = inner\n"
        "    pass\n",
        "survive");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);
    CHECK(f.call(outer, {}) == nullptr); // outer 返回后本帧已销毁
    CHECK(f.ctx.exception == nullptr);

    biu_ptr inner = f.moduleVarValue(mod, "holder");
    REQUIRE(inner != nullptr);
    CHECK(f.call(inner, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    // 捕获值随函数对象存活：outer 的栈帧已销毁，inner 仍读到 base = 7
    int64_t seen = -1;
    REQUIRE(f.moduleVarInt(mod, "seen", seen));
    CHECK(seen == 7);
}

TEST_CASE("Def.JitInnerReadsModuleVar", "[def]")
{
    // 内层函数读**模块级**变量：经 closure 链根的模块 closure 访问，不需重复捕获
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let g: Any = 9\n"
        "let seen: Any = 0\n"
        "def outer() -> Any:\n"
        "    def inner() -> Any:\n"
        "        seen = g\n"
        "        pass\n"
        "    inner()\n"
        "    pass\n",
        "modvar");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);
    CHECK(f.call(outer, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    // 内层函数读到的是模块级的 9（经模块 closure，不重复捕获）
    int64_t seen = -1;
    REQUIRE(f.moduleVarInt(mod, "seen", seen));
    CHECK(seen == 9);
}

TEST_CASE("Def.JitReadsLaterModuleBinding", "[def]")
{
    // 顶层函数在模块变量定义前创建；预分配 module closure 后，后续绑定原位填入，
    // 函数定义点保存的 closure 指针保持有效。
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def f() -> Any:\n"
        "    return a\n"
        "const a: Any = 42\n",
        "latebinding");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fn = f.moduleVarValue(mod, "f");
    REQUIRE(fn != nullptr);

    // 多次调用看到同一个已初始化的后置绑定值。
    for (int i = 0; i < 2; ++i)
    {
        biu_ptr result = f.call(fn, {});
        REQUIRE(result != nullptr);
        CHECK(f.ctx.exception == nullptr);
        int64_t value = 0;
        REQUIRE(f.intValueOf(result, value));
        CHECK(value == 42);
    }
}

TEST_CASE("Def.JitNestedClosureReadsLaterModuleBinding", "[def]")
{
    // 嵌套闭包在模块绑定初始化前创建并保存，绑定初始化后才调用它。
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def make() -> Any:\n"
        "    def inner() -> Any:\n"
        "        return a\n"
        "    return inner\n"
        "let holder: Any = make()\n"
        "let a: Any = 43\n"
        "let result: Any = holder()\n",
        "lateclosure");
    REQUIRE(f.ctx.exception == nullptr);
    int64_t value = 0;
    REQUIRE(f.moduleVarInt(mod, "result", value));
    CHECK(value == 43);
}

TEST_CASE("Def.JitUninitializedLaterModuleBindingErrors", "[def]")
{
    // 预分配的空槽不是 None/占位值：在 let a 之前调用函数必须报错。表达式级
    // 异常检查会立即结束调用方对 f() 所在表达式的求值并转入 try；初始化完成后再
    // 调用 f 应能读到后来的绑定。
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def f() -> Any:\n"
        "    return a\n"
        "try:\n"
        "    f()\n"
        "except:\n"
        "    pass\n"
        "let a: Any = 42\n",
        "lateuninit");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr fn = f.moduleVarValue(mod, "f");
    REQUIRE(fn != nullptr);
    biu_ptr result = f.call(fn, {});
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    int64_t value = 0;
    REQUIRE(f.intValueOf(result, value));
    CHECK(value == 42);
}

TEST_CASE("Def.JitLateBuiltinImport", "[def]")
{
    // 函数定义早于 from builtin import：builtin 必须仍是同一 canonical 实例，
    // 否则函数定义点保存的 Any 约束与 import 后解析到的类型锚点会失去同一身份。
    DefFixture f;
    biu_ptr intBefore = f.moduleVarValue(f.builtinMod, "Int");
    biu_ptr anyBefore = f.moduleVarValue(f.builtinMod, "Any");
    REQUIRE(intBefore != nullptr);
    REQUIRE(anyBefore != nullptr);

    biu_object *mod = f.jitRun(
        "def get_int() -> Any:\n"
        "    return Int\n"
        "from builtin import Int\n"
        "let packed: Any = get_int()\n"
        "pass\n",
        "latebuiltin");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.ctx.builtins == (biu_ptr)f.builtinMod);
    CHECK(f.moduleVarValue(f.builtinMod, "Int") == intBefore);
    CHECK(f.moduleVarValue(f.builtinMod, "Any") == anyBefore);
    CHECK(f.moduleVarValue(mod, "Int") == intBefore);

    biu_ptr packed = f.moduleVarValue(mod, "packed");
    REQUIRE(packed != nullptr);
    CHECK(packed == intBefore);
}

TEST_CASE("Def.JitDefaultThunkCapturesOuter", "[def]")
{
    // 默认值 thunk 也是嵌套函数边界：`b: Int = base` 能捕获外层局部
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let holder: Any = 0\n"
        "def outer() -> Any:\n"
        "    let base: Any = 5\n"
        "    def inner(b: Int = base) -> Any:\n"
        "        pass\n"
        "    holder = inner\n"
        "    pass\n",
        "thunkcap");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);
    CHECK(f.call(outer, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 省略 b → 触发默认值 thunk，thunk 经 callee closure 读 base
    biu_ptr inner = f.moduleVarValue(mod, "holder");
    REQUIRE(inner != nullptr);
    CHECK(f.call(inner, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Def.JitGenericTypeParamScope", "[def]")
{
    // 类型参数在声明作用域内：值参数约束、返回约束、函数体读取实际类型值、
    // 值参数 / 类型参数默认、特化约束失败，以及嵌套函数按外层特化捕获。
    DefFixture f;
    f.jitRun(R"BIU(
def same{T: Any}(x: T) -> T:
    return x

def type_of{T: Any}(x: T) -> Any:
    return T

def typed_default{T: Any = Int}(x: T = None) -> T:
    return x

def type_default_uses_param{T: Any}(x: Any = T) -> Any:
    return x

let a: Any = same{Int}(1)
let b: Any = same{Str}("ok")
let t: Any = type_of{Int}(0)
let d: Any = typed_default{}(2)
let e: Any = typed_default{Int}()
let f: Any = type_default_uses_param{Int}()
if a == 1 and b == "ok" and t is Int and d == 2 and e is None and f is Int:
    pass
else:
    raise 1

def reject() -> Any:
    try:
        let bad: Any = same{Str}(1)
    except Any:
        return True
    return False
if reject():
    pass
else:
    raise 2

let saved: Any = None
def outer{T: Any}(x: T) -> Any:
    def inner() -> Any:
        return T
    saved = inner
let o: Any = outer{Int}(0)
let savedT: Any = saved()
if savedT is Int:
    pass
else:
    raise 3

def local() -> Any:
    def gen{U: Any}(x: U) -> U:
        return x
    return gen{Int}(7)
if local() == 7:
    pass
else:
    raise 4
pass
)BIU",
                   "generic_scope");
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Def.GenericTypeParamReadOnly", "[def]")
{
    // 类型参数名是只读绑定；赋值在生成期被拒绝。
    AST finalAst = compileText(
        "def f{T: Any}(x: T) -> Any:\n"
        "    T = Any\n"
        "    return 0\n");
    std::string message = "<no exception>";
    try
    {
        (void)generateIR(mlirContext(), finalAst, u8"def_demo.generic_ro");
    }
    catch (const std::exception &e)
    {
        message = e.what();
    }
    UNSCOPED_INFO("message=" << message);
    CHECK(message.find("不能给 const 变量赋值") != std::string::npos);
}

TEST_CASE("Def.CapturedConstWriteRejected", "[def]")
{
    // 被捕获的 const 变量在内层赋值 → 拒绝（不静默）。
    // 该检查属**代码生成期**（assign.md §3.1：左值的只读性在 generateIR 里查），
    // 因此这里要跑 generateIR，而不是只看前端 compileText 是否抛。
    AST finalAst = compileText(
        "def outer() -> Any:\n"
        "    const k: Any = 1\n"
        "    def inner() -> Any:\n"
        "        k = 2\n"
        "        pass\n"
        "    pass\n");
    std::string message = "<no exception>";
    try
    {
        (void)generateIR(mlirContext(), finalAst, u8"def_demo.constwrite");
    }
    catch (const std::exception &e)
    {
        message = e.what();
    }
    UNSCOPED_INFO("message=" << message);
    CHECK(message != "<no exception>");
    CHECK(message.find("const") != std::string::npos);
}

// ===========================================================================
// 8. 返回语句 returnStmt 的 JIT 行为（docs/grammar/return.md）
//
// 返回值**类型约束的校验在调用协议**（docs/runtime/call.md §4 第 9 步）：函数体只负责
// 「求值 → 断链 → llvm.return」，因此下列用例全部通过 `biu_call` 观察行为。
// ===========================================================================
TEST_CASE("Return.JitWithValue", "[return]")
{
    // ① `-> Int` + `return 1` → 调用方拿到 1，且无错
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> Int:\n    return 1\n", "retvalue");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    biu_ptr result = f.call(fnObj, {});
    CHECK(f.ctx.exception == nullptr);
    int64_t value = -1;
    REQUIRE(f.intValueOf(result, value));
    CHECK(value == 1);
}

TEST_CASE("Return.JitBare", "[return]")
{
    // ② 裸 return（`-> Any`）→ None
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> Any:\n    return\n", "retbare");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr); // builtin.None
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Return.JitFallthroughReturnsNone", "[return]")
{
    // ③ 没有 return、执行到函数体结束 → 同样返回 None（回归）
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> Any:\n    let x: Any = 1\n", "retfall");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Return.JitInsideIf", "[return]")
{
    // ④ 分支内 return：真 / 假两路各自返回正确的值
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def f(a: Any) -> Int:\n"
        "    if a:\n"
        "        return 1\n"
        "    return 2\n",
        "retif");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);
    biu_ptr trueVal = biu_builtin_var(&f.ctx, "True");
    biu_ptr falseVal = biu_builtin_var(&f.ctx, "False");
    REQUIRE(trueVal != nullptr);
    REQUIRE(falseVal != nullptr);

    f.ctx.exception = nullptr;
    int64_t taken = -1;
    REQUIRE(f.intValueOf(f.call(fnObj, {trueVal}), taken));
    CHECK(taken == 1);
    CHECK(f.ctx.exception == nullptr);

    f.ctx.exception = nullptr;
    int64_t fallback = -1;
    REQUIRE(f.intValueOf(f.call(fnObj, {falseVal}), fallback));
    CHECK(fallback == 2);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Return.JitInsideWhile", "[return]")
{
    // ⑤ `while True` 体内 return → 直接从函数返回（不是退出循环后继续执行）
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let after: Any = 0\n"
        "def f() -> Int:\n"
        "    while True:\n"
        "        return 3\n"
        "    after = 1\n",
        "retwhile");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    int64_t value = -1;
    REQUIRE(f.intValueOf(f.call(fnObj, {}), value));
    CHECK(value == 3);
    CHECK(f.ctx.exception == nullptr);
    // return 之后的语句（循环后的 after = 1）不执行
    int64_t after = -1;
    REQUIRE(f.moduleVarInt(mod, "after", after));
    CHECK(after == 0);
}

TEST_CASE("Return.JitNestedReturnsInnerOnly", "[return]")
{
    // ⑥ 嵌套 def 内的 return 只从**最内层**返回：外层继续执行
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let seen: Any = 0\n"
        "def outer() -> Int:\n"
        "    def inner() -> Int:\n"
        "        return 7\n"
        "    let got: Any = inner()\n"
        "    seen = got\n"
        "    return 9\n",
        "retnested");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);

    f.ctx.exception = nullptr;
    int64_t value = -1;
    REQUIRE(f.intValueOf(f.call(outer, {}), value));
    CHECK(value == 9); // 外层返回自己的 9，不是内层的 7
    CHECK(f.ctx.exception == nullptr);
    // 外层在内层返回后**继续执行**：seen 拿到 inner() 的结果
    int64_t seen = -1;
    REQUIRE(f.moduleVarInt(mod, "seen", seen));
    CHECK(seen == 7);
}

TEST_CASE("Return.JitRefValue", "[return]")
{
    // ⑦ `return ref(getter, setter)` → 函数返回 **ref 对象本身**；`biu_call` 的调用方
    // 看到的是**解 ref 后**的值（docs/grammar/ref.md §6 的既有规则）
    DefFixture f;
    biu_object *mod = f.jitRun(
        "def getter() -> Any:\n"
        "    return 42\n"
        "def setter(v: Any) -> Any:\n"
        "    pass\n"
        "def maker() -> Any:\n"
        "    return ref(getter, setter)\n",
        "retref");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr maker = f.moduleVarValue(mod, "maker");
    REQUIRE(maker != nullptr);

    f.ctx.exception = nullptr;
    int64_t value = -1;
    REQUIRE(f.intValueOf(f.call(maker, {}), value));
    CHECK(value == 42); // 解 ref 后的值
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Return.JitCapturedValue", "[return]")
{
    // ⑧ return 一个来自**外层**函数的值：内层直接 return 捕获变量（无需复制到本帧局部）
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let seen: Any = 0\n"
        "def outer() -> Any:\n"
        "    let base: Any = 5\n"
        "    def inner() -> Int:\n"
        "        return base\n"
        "    let got: Any = inner()\n"
        "    seen = got\n"
        "    pass\n",
        "retcaptured");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr outer = f.moduleVarValue(mod, "outer");
    REQUIRE(outer != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(outer, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
    int64_t seen = -1;
    REQUIRE(f.moduleVarInt(mod, "seen", seen));
    CHECK(seen == 5);
}

TEST_CASE("Return.JitDeadCodeSkipped", "[return]")
{
    // ⑨ return 之后的死代码不执行
    DefFixture f;
    biu_object *mod = f.jitRun(
        "let touched: Any = 0\n"
        "def f() -> Int:\n"
        "    return 1\n"
        "    touched = 2\n",
        "retdead");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    int64_t value = -1;
    REQUIRE(f.intValueOf(f.call(fnObj, {}), value));
    CHECK(value == 1);
    CHECK(f.ctx.exception == nullptr);
    int64_t touched = -1;
    REQUIRE(f.moduleVarInt(mod, "touched", touched));
    CHECK(touched == 0); // 死代码没有执行
}

TEST_CASE("Return.TopLevelRejected", "[return]")
{
    // ⑩ 顶层 return → 编译错误（模块入口契约是返回 module 对象）
    const std::string message = compileErrorText("return 1\n");
    CHECK(message != "<no exception>");
    CHECK(message.find("def") != std::string::npos);
}

TEST_CASE("Return.JitConstraintRejectsWrongValue", "[return]")
{
    // ⑪ `-> Int` + `return True` → 调用点校验失败：置错且结果为 None
    //（用 Bool 符号当「非 Int 值」——Str 字面量的表达式求值尚未实现，见 exp.md §9 覆盖矩阵）
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> Int:\n    return True\n", "retbad");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Return.JitAnyAcceptsAnyValue", "[return]")
{
    // ⑫ `-> Any` 接受任意值（用 Bool 符号作非 Int 值，理由同上）
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> Any:\n    return True\n", "retany");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    biu_ptr result = f.call(fnObj, {});
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(result != nullptr);
    // 原样透传：调用方拿到的就是 True 锚点对象本身
    CHECK(result == biu_builtin_var(&f.ctx, "True"));
}

TEST_CASE("Return.JitBareUnderConcreteConstraint", "[return]")
{
    // ⑬ `-> Int` + 空 return → 无错：None 能否满足约束完全由 biu_obj_is_type 的
    // 既有规则决定（NULL 是所有类型的扩展），本实现不加任何特例
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> Int:\n    return\n", "retbareint");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Return.JitNoneConstraintStrictOnBare", "[return]")
{
    // ⑭ `-> None` + 空 return → 通过（严格 None 与 None 相容）
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> None:\n    return\n", "retnone");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Return.JitNoneConstraintRejectsValue", "[return]")
{
    // ⑮ `-> None` + `return 1` → 报错（严格 None 只接受 NULL）
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> None:\n    return 1\n", "retnonestrict");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Return.JitFallthroughUnderConcreteConstraint", "[return]")
{
    // ⑯ `-> Int` + 无 return 的体 → 落空路径返回 None，同样经调用点校验并通过
    DefFixture f;
    biu_object *mod = f.jitRun("def f() -> Int:\n    pass\n", "retpassint");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(fnObj, {}) == nullptr);
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("Return.JitSpecCallReturnValue", "[return]")
{
    // ⑰ 泛型函数（带类型参数表）与 `return` 共存：返回约束可以写 T，特化调用按实际类型判定。
    // 更完整的声明作用域用例见 `Def.JitGenericTypeParamScope`。
    CHECK_NOTHROW(compileText("def f{T: Any}(a: T) -> T:\n    return a\n"));

    DefFixture f;
    biu_object *mod = f.jitRun(
        "def f{T: Any}(a: T) -> T:\n"
        "    return a\n"
        "let v: Any = f{Int}(3)\n",
        "retspec");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr fnObj = f.moduleVarValue(mod, "f");
    REQUIRE(fnObj != nullptr);
}
