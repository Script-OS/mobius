// 单元测试：interface 定义语句 interfaceStmt 与 interface 专用 block
//（docs/grammar/interface.md）
//
// 覆盖：
//   1. 文法：`interfaceStmt` 根节点 = Keyword("interface") + Identifier() 的 SeqNode；
//      正文块 = interfaceBlock；`interface` 是保留关键字
//   2. **专用 block**：interfaceBlock 只装配 iVar / iFunc —— 任何非成员语句 →
//      block parse failed.
//   3. 成员文法：iVar = (let|const) 名 : 约束；iFunc = 名 : { 参数类型列表? -> 返回 }
//      （签名段与 commonExp 的 FuncType 原子同形；`{ -> R}` / `{A -> R}` / `{A, -> R}`）
//   4. 分组属性：category = 1、head/next/tail/tailable 全 true（每条 interface 自成一组）
//   5. $IR 形状：`$IR/interface` + `$IR/interface_name` + N × `$IR/interface_member`
//      （subId 0 = iVar / 1 = iFunc；iFunc 保留 arg… + ret；iVar 保留 tag + type）
//   6. 语义检查：成员重名（iVar / iFunc 共用命名空间）、与同块 let/def/enum/interface 重名
//   7. 代码生成：`biu_interface_new` + 描述表装配（2n 槽）+ const 绑定（模块 closure / 栈帧）
//   8. JIT：对象形状（type → builtin.Interface、extendType = BIU_INTERFACE_EXTEND_TYPE、
//      body[0] 名、body[1] 描述表、body[2] 方法签名表）、`let` / `const` / 方法三者的
//      可读写性 tag、duck-typing 判定（属性成员 / 方法完整签名 / 空接口）、嵌套落栈帧、
//      const 赋值报错
//
// 测试框架：Catch2 v3；MLIR 部分用 C++ API（libMLIR.so），JIT 走 convert-scf-to-cf +
// convert-to-llvm（与 enum_test.cpp / def_test.cpp 同一通路）。

#include <catch2/catch_all.hpp>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../src/biuc/interface.hpp"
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

    // 解析 + 语义检查 + transform → 最终 $IR 树
    AST compileText(const std::string &text)
    {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("interface.biu", makeStream(text), false)));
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

    // 只取**唯一**的 `$IR/interface`（单条 interface 的用例）
    const AST *firstInterface(const AST &root)
    {
        for (size_t i = 0;; ++i)
        {
            const AST *stmt = stmtAt(root, i);
            if (stmt == nullptr)
                return nullptr;
            if (irIsInterfaceNode(*stmt))
                return stmt;
        }
    }

    // 文法环境（属性 / block 装配断言用）
    struct GrammarFixture
    {
        CompileContext ctx;
        explicit GrammarFixture(const std::string &text)
            : ctx(TokenStream(Tokenizer("interface.biu", makeStream(text), false))) {}

        StmtRule *stmtRule(const std::u8string &name)
        {
            for (const auto &rule : ctx.commonBlock->subRules)
                if (std::get<1>(rule->rule) == name)
                    return rule.get();
            return nullptr;
        }

        // 子块内的语句规则（iVar / iFunc 挂在 interfaceBlock 下，不在 commonBlock 里）
        static StmtRule *subRule(const StmtRule *parent, const std::u8string &name)
        {
            if (parent == nullptr || parent->subBlock == nullptr)
                return nullptr;
            for (const auto &rule : parent->subBlock->subRules)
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

    // compileText + generateIR，捕获生成期错误（const 赋值等）
    std::string generateErrorText(const std::string &text)
    {
        try
        {
            const AST finalAst = compileText(text);
            (void)generateModule(finalAst, "interface_demo.err");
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

    // JIT 与运行期夹具（模块级 interface / 嵌套 interface / duck-typing）
    struct InterfaceFixture
    {
        GCState *state;
        biu_tuple *bottom;
        runtime_ctx ctx;
        biu_object *builtinMod;
        std::unique_ptr<mlir::ExecutionEngine> engine; // 必须活到用例结束（机器码归它所有）

        InterfaceFixture() : state(createGCState())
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
        ~InterfaceFixture() { releaseGCState(state); }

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
            auto module = generateModule(finalAst, "interface_demo." + name);
            engine = makeEngine(module.release());
            REQUIRE(engine != nullptr);

            const std::string symbol = "biu_module$init$interface_demo." + name;
            auto addr = engine->lookup(symbol);
            REQUIRE(static_cast<bool>(addr));
            auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
            biu_object *mod = makeModuleShell("interface_demo." + name);
            biu_ptr returned = fn(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            CHECK(returned == (biu_ptr)mod);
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
                // §15 interface 类型对象构造
                {"biu_interface_new", reinterpret_cast<void *>(&biu_interface_new)},
                // class 定义 / 成员（接口实例判定测试需要定义类与实例）
                {"biu_class_new", reinterpret_cast<void *>(&biu_class_new)},
                {"biu_member_def", reinterpret_cast<void *>(&biu_member_def)},
                {"biu_func_obj_bind_self", reinterpret_cast<void *>(&biu_func_obj_bind_self)},
                {"biu_func_obj_bind_self_type", reinterpret_cast<void *>(&biu_func_obj_bind_self_type)},
                {"biu_op_impl_add", reinterpret_cast<void *>(&biu_op_impl_add)},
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

    // 描述表里第 i 个成员的可读写性 tag（FIELD_TAG_CONST = 只读）
    uintptr_t descTagAt(biu_tuple *desc, size_t i)
    {
        return biu_field_get_tag((biu_field)(uintptr_t)desc->value[i * 2 + 1]);
    }

    // 描述表里第 i 个成员的名字（biu_bytes → std::string）
    std::string descNameAt(biu_tuple *desc, size_t i)
    {
        biu_ptr namePtr = desc->value[i * 2];
        if (namePtr == nullptr || ((biu_object *)namePtr)->head.type != GC_TYPE_BYTES)
            return {};
        biu_bytes *b = (biu_bytes *)namePtr;
        return std::string((const char *)b->value, b->size);
    }
} // namespace

// ===========================================================================
// 1. 文法
// ===========================================================================
TEST_CASE("Interface.ParseShapes", "[interface]")
{
    // 只含属性成员：`let` / `const` × 类型约束
    CHECK_NOTHROW(parseAll("interface I:\n    let a: Int\n"));
    CHECK_NOTHROW(parseAll("interface I:\n    const a: Int\n"));
    CHECK_NOTHROW(parseAll("interface I:\n    let a: Int\n    const b: Any\n"));

    // 只含方法成员：`def 名 (参数列表) -> 返回约束`（**无类型特化参数、无尾逗号、无函数体**）
    CHECK_NOTHROW(parseAll("interface I:\n    def m() -> Any\n"));          // 空参数表
    CHECK_NOTHROW(parseAll("interface I:\n    def m(a: Int) -> Bool\n"));   // 单参数
    CHECK_NOTHROW(parseAll("interface I:\n    def m(a: Int, b: Any) -> Bool\n")); // 多参数
    CHECK(parseError("interface I:\n    def m(a: Int,) -> Bool\n") != "<no exception>"); // 尾逗号 ✗
    CHECK_NOTHROW(parseAll("interface I:\n    def m() -> {Int -> Bool}\n")); // 返回 FuncType
    // **类型特化参数不被接受**（iFunc 没有 typeArgList；名字之后必须是 `(`）
    CHECK(parseError("interface I:\n    def m{T: Any}() -> Any\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m{}() -> Any\n") != "<no exception>");

    // 混合；属性成员的约束也可为 FuncType（与 iFunc 首 token `def` 不同，无歧义）
    CHECK_NOTHROW(parseAll("interface I:\n    const a: Int\n    def m(a: Int) -> Bool\n    let b: Any\n"));
    CHECK_NOTHROW(parseAll("interface I:\n    let f: {Int -> Bool}\n"));

    // `interface` 也可以写成空壳名以外的标识符；与其它语句混排
    CHECK_NOTHROW(parseAll("interface I:\n    let a: Int\nlet x: Any = 1\n"));

    // 嵌套在 def 体内（词法作用域 = 该函数）
    CHECK_NOTHROW(parseAll("def host() -> Any:\n    interface Inner:\n        let a: Int\n    pass\n"));

    // 缺正文块（没有 `:` + 缩进）→ 解析失败
    CHECK(parseError("interface I\n") != "<no exception>");
}

TEST_CASE("Interface.BlockRejectsNonMembers", "[interface]")
{
    // interfaceBlock **只装配 iVar / iFunc**（没有 expression 规则）→ 非成员语句一律
    // `block parse failed.`（docs/grammar/interface.md §1）
    CHECK(parseError("interface I:\n    pass\n") != "<no exception>");
    CHECK(parseError("interface I:\n    1 + 2\n") != "<no exception>");
    CHECK(parseError("interface I:\n    if True:\n        pass\n") != "<no exception>");
    CHECK(parseError("interface I:\n    enum E:\n        A\n") != "<no exception>");
    // 带初始化的变量定义**不是** iVar（iVar 没有 `=` 尾部）→ 解析失败
    CHECK(parseError("interface I:\n    let a: Int = 1\n") != "<no exception>");
    CHECK(parseError("interface I:\n    const a: Int = 1\n") != "<no exception>");
    // `def` 在 interface 块里是 iFunc（接口方法）——但它**没有函数体**，故带缩进体必失败
    CHECK(parseError("interface I:\n    def m() -> Any:\n        pass\n") != "<no exception>");

    // 成员本身合法
    CHECK_NOTHROW(parseAll("interface I:\n    let a: Int\n    def m() -> Any\n"));
}

TEST_CASE("Interface.MemberShapesMalformed", "[interface]")
{
    // iVar：缺类型约束（`:` 之后必须有 commonExp）
    CHECK(parseError("interface I:\n    let a\n") != "<no exception>");
    CHECK(parseError("interface I:\n    const a\n") != "<no exception>");
    CHECK(parseError("interface I:\n    let a:\n") != "<no exception>");
    // iFunc：结构不完整 —— 缺 `()` / 缺 `->` / 缺返回
    CHECK(parseError("interface I:\n    def m -> Any\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m()\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m() ->\n") != "<no exception>");
    // 参数缺类型约束（argItem 的 `:` 组 min = max = 1，与 def 同一份文法）
    CHECK(parseError("interface I:\n    def m(a) -> Any\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m(a = 1) -> Any\n") != "<no exception>");
    // 类型特化参数**不被接受**（iFunc 没有 typeArgList）—— 约束写全也一样
    CHECK(parseError("interface I:\n    def m{T}() -> T\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m{T: Any}() -> Any\n") != "<no exception>");

    // 参数默认值：**文法层即拒绝**（iFunc 的参数表用 allowDefault = false 装配）
    // —— 与「语义检查拒绝」不同，这里根本解析不出成员，故只能断言 parseError
    CHECK(parseError("interface I:\n    def m(a: Int = 1) -> Any\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m(a: Int = 1,) -> Any\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m(a: Int, b: Any = 2) -> Any\n") != "<no exception>");

    // 尾逗号：**文法层即拒绝**（defListPayload 没有尾逗号节点，与 defStmt 一致）
    CHECK(parseError("interface I:\n    def m(a: Int,) -> Any\n") != "<no exception>");
    CHECK(parseError("interface I:\n    def m(a: Int, b: Any,) -> Any\n") != "<no exception>");

    // 合法形态（注意：不带尾逗号）
    CHECK_NOTHROW(parseAll("interface I:\n    def m() -> Any\n"));
    CHECK_NOTHROW(parseAll("interface I:\n    def m(a: Int) -> Any\n"));
    CHECK_NOTHROW(parseAll("interface I:\n    def m(a: Int, b: Any) -> Any\n"));
}

TEST_CASE("Interface.KeywordReserved", "[interface]")
{
    // `interface` 被登记为保留关键字 → 不能再作标识符
    CHECK(parseError("let interface: Any = 1\n") != "<no exception>");
    CHECK(parseError("interface = 1\n") != "<no exception>");
    // 前缀相同的标识符不受影响
    CHECK_NOTHROW(parseAll("let interfaces: Any = 1\n"));
    CHECK_NOTHROW(parseAll("let my_interface: Any = 1\n"));
}

TEST_CASE("Interface.Attributes", "[interface]")
{
    // category = 1，head / next / tail / tailable 全 true（每条 interface 自成一组）
    GrammarFixture f("interface I:\n    let a: Int\n");
    StmtRule *rule = f.stmtRule(u8"interfaceStmt");
    REQUIRE(rule != nullptr);
    CHECK(rule->attr.category == 1);
    CHECK(rule->attr.head);
    CHECK(rule->attr.next);
    CHECK(rule->attr.tail);
    CHECK(rule->attr.tailable);

    // iVar / iFunc：category = 0，无子块（它们挂在 interfaceBlock->subRules 下）
    StmtRule *ivar = GrammarFixture::subRule(rule, u8"iVar");
    REQUIRE(ivar != nullptr);
    CHECK(ivar->attr.category == 0);
    CHECK(ivar->subBlock == nullptr);
    StmtRule *ifunc = GrammarFixture::subRule(rule, u8"iFunc");
    REQUIRE(ifunc != nullptr);
    CHECK(ifunc->attr.category == 0);
    CHECK(ifunc->subBlock == nullptr);

    // interfaceStmt 的子块 = interfaceBlock
    REQUIRE(rule->subBlock != nullptr);
    CHECK(std::get<1>(rule->subBlock->rule) == u8"interfaceBlock");
    // interfaceBlock 里**只有** iVar / iFunc（没有 expression-stmt）
    REQUIRE(rule->subBlock->subRules.size() == 2);
    CHECK(std::get<1>(rule->subBlock->subRules[0]->rule) == u8"iVar");
    CHECK(std::get<1>(rule->subBlock->subRules[1]->rule) == u8"iFunc");
}

TEST_CASE("Interface.StmtInfo", "[interface]")
{
    // interfaceInfoOf：名字 + 成员（源码顺序、种类、可读写性、约束表达式）
    const AST root = parseAll(
        "interface I:\n    const a: Int\n    let b: Any\n    def m(x: Any, y: Any) -> Bool\n");
    const AST *stmt = subAst(root, 0);
    REQUIRE(stmt != nullptr);
    REQUIRE(std::get<1>(stmt->rule) == u8"interfaceStmt");

    auto info = interfaceInfoOf(*stmt);
    REQUIRE(info.has_value());
    CHECK(info->name == u8"I");
    REQUIRE(info->members.size() == 3);

    CHECK_FALSE(info->members[0].isFunc);
    CHECK(info->members[0].isConst);
    CHECK(info->members[0].name == u8"a");
    CHECK(info->members[0].constraint != nullptr);
    CHECK(info->members[0].params.empty());

    CHECK_FALSE(info->members[1].isFunc);
    CHECK_FALSE(info->members[1].isConst); // `let` → 可写
    CHECK(info->members[1].name == u8"b");

    CHECK(info->members[2].isFunc);
    CHECK(info->members[2].isConst); // 方法恒只读
    CHECK(info->members[2].name == u8"m");
    CHECK(info->members[2].constraint != nullptr); // 返回约束
    // 值参数 2 个（名字 + 约束；无默认值）—— iFunc 没有类型特化参数
    REQUIRE(info->members[2].params.size() == 2);
    CHECK(info->members[2].params[0].name == u8"x");
    CHECK(info->members[2].params[0].typeExpr != nullptr);
    CHECK(info->members[2].params[1].name == u8"y");
    CHECK(info->members[2].params[1].defaultExpr == nullptr);

    // 空参数表 → 列表为空
    const AST root2 = parseAll("interface I:\n    def m() -> Any\n");
    auto info2 = interfaceInfoOf(*subAst(root2, 0));
    REQUIRE(info2.has_value());
    REQUIRE(info2->members.size() == 1);
    CHECK(info2->members[0].params.empty());
}

TEST_CASE("Interface.SemanticErrors", "[interface]")
{
    // 成员重名：iVar 与 iVar 同名
    CHECK_THAT(compileErrorText("interface I:\n    let a: Int\n    const a: Any\n"),
               Catch::Matchers::ContainsSubstring("接口成员重复"));
    // 成员重名：iVar 与 iFunc 同名（共用同一命名空间）
    CHECK_THAT(compileErrorText("interface I:\n    let a: Int\n    def a() -> Any\n"),
               Catch::Matchers::ContainsSubstring("接口成员重复"));
    // 成员重名：iFunc 与 iFunc 同名
    CHECK_THAT(compileErrorText("interface I:\n    def m() -> Any\n    def m(a: Int) -> Any\n"),
               Catch::Matchers::ContainsSubstring("接口成员重复"));

    // 接口名唯一性：与同块 let / def / enum / interface 重名
    const std::string dup = "变量名在当前词法作用域中已定义";
    CHECK_THAT(compileErrorText("let I: Any = 1\ninterface I:\n    let a: Int\n"),
               Catch::Matchers::ContainsSubstring(dup));
    CHECK_THAT(compileErrorText("def I() -> Any:\n    pass\ninterface I:\n    let a: Int\n"),
               Catch::Matchers::ContainsSubstring(dup));
    CHECK_THAT(compileErrorText("enum I:\n    A\ninterface I:\n    let a: Int\n"),
               Catch::Matchers::ContainsSubstring(dup));
    CHECK_THAT(compileErrorText("interface I:\n    let a: Int\ninterface I:\n    let b: Int\n"),
               Catch::Matchers::ContainsSubstring(dup));

    // 参数默认值**不再**是本阶段的检查：文法层已拒绝（见 MemberShapesMalformed），
    // 到不了 SemanticCheck，故这里没有对应断言。

    // 合法：不同名
    CHECK_NOTHROW(compileText("interface I:\n    let a: Int\ninterface J:\n    let a: Int\n"));
}

// ===========================================================================
// 2. $IR 形状
// ===========================================================================
TEST_CASE("Interface.IrShapes", "[interface]")
{
    AST ir = compileText(
        "interface I:\n    const a: Int\n    let b: Any\n    def m(x: Any, y: Any) -> Bool\n");
    const AST *node = firstInterface(ir);
    REQUIRE(node != nullptr);
    CHECK(std::get<1>(node->rule) == u8"interface");

    // 名字载荷
    CHECK(irInterfaceNameOf(*node) == u8"I");
    CHECK(irInterfacePartOf(*node, u8"interface_name") != nullptr);

    // 成员（源码顺序；subId 0 = iVar / 1 = iFunc）
    const std::vector<const AST *> members = irInterfaceMembersOf(*node);
    REQUIRE(members.size() == 3);

    // ① const a: Int
    CHECK_FALSE(irInterfaceMemberIsFunc(*members[0]));
    CHECK(irInterfaceMemberIsConst(*members[0]));
    CHECK(irInterfaceMemberNameOf(*members[0]) == u8"a");
    CHECK(irInterfacePartOf(*members[0], u8"interface_member_tag") != nullptr);
    CHECK(irInterfaceMemberConstraintOf(*members[0]) != nullptr);
    CHECK(irDefParamsOf(*members[0], 0).empty());
    CHECK(irDefParamsOf(*members[0], 1).empty());

    // ② let b: Any（可读写性 tag 不同）
    CHECK_FALSE(irInterfaceMemberIsFunc(*members[1]));
    CHECK_FALSE(irInterfaceMemberIsConst(*members[1]));
    CHECK(irInterfaceMemberNameOf(*members[1]) == u8"b");

    // ③ def m(x: Any, y: Any) -> Bool —— 参数与 $IR/def 的载荷完全同形
    //   （$IR/def_param，**只有 subId 1 = 值参数**；iFunc 没有类型特化参数），ret 只 1 个
    CHECK(irInterfaceMemberIsFunc(*members[2]));
    CHECK(irInterfaceMemberIsConst(*members[2])); // 方法恒只读
    CHECK(irInterfaceMemberNameOf(*members[2]) == u8"m");
    CHECK(irDefParamsOf(*members[2], 0).empty());       // 无类型特化参数
    REQUIRE(irDefParamsOf(*members[2], 1).size() == 2); // 值参数
    CHECK(irDefParamNameOf(*irDefParamsOf(*members[2], 1)[0]) == u8"x");
    CHECK(irDefParamNameOf(*irDefParamsOf(*members[2], 1)[1]) == u8"y");
    CHECK(irInterfaceMemberConstraintOf(*members[2]) != nullptr);
    // 不再有 $IR/interface_member_arg（改用 $IR/def_param）
    for (const auto &sub : members[2]->subNodes)
        if (std::holds_alternative<AST>(sub))
            CHECK_FALSE(defIsRule(std::get<AST>(sub), IR_RULE_SET, u8"interface_member_arg"));
    size_t retCount = 0;
    for (const auto &sub : members[2]->subNodes)
        if (std::holds_alternative<AST>(sub) &&
            defIsRule(std::get<AST>(sub), IR_RULE_SET, u8"interface_member_ret"))
            ++retCount;
    CHECK(retCount == 1);

    // 空参数表 → 不伪造 def_param 节点
    AST ir2 = compileText("interface I:\n    def m() -> Any\n");
    const AST *node2 = firstInterface(ir2);
    REQUIRE(node2 != nullptr);
    const std::vector<const AST *> members2 = irInterfaceMembersOf(*node2);
    REQUIRE(members2.size() == 1);
    CHECK(irDefParamsOf(*members2[0], 0).empty());
    CHECK(irDefParamsOf(*members2[0], 1).empty());
    CHECK(irInterfaceMemberConstraintOf(*members2[0]) != nullptr);
}

TEST_CASE("Interface.Grouping", "[interface]")
{
    // category = 1 + tail → 每条 interface 自成一组；分组出口展平为单个 $IR/interface，
    // 与 let 的先后次序保持不变（docs/grammar/interface.md §4）
    AST ir = compileText(
        "interface A:\n    let a: Int\n"
        "interface B:\n    let b: Int\n"
        "let x: Any = 1\n");
    REQUIRE(ir.subNodes.size() >= 1);
    CHECK(irIsInterfaceNode(*stmtAt(ir, 0)));
    CHECK(irInterfaceNameOf(*stmtAt(ir, 0)) == u8"A");
    CHECK(irIsInterfaceNode(*stmtAt(ir, 1)));
    CHECK(irInterfaceNameOf(*stmtAt(ir, 1)) == u8"B");
    const AST *third = stmtAt(ir, 2);
    REQUIRE(third != nullptr);
    CHECK(std::get<1>(third->rule) == u8"var_def"); // let 仍是普通语句
    // 两条 interface 未被合并成一个 $IR/interface
    CHECK(irInterfaceMembersOf(*stmtAt(ir, 0)).size() == 1);
    CHECK(irInterfaceMembersOf(*stmtAt(ir, 1)).size() == 1);
}

// ===========================================================================
// 3. 代码生成
// ===========================================================================
TEST_CASE("Interface.MlirStructure", "[interface]")
{
    const AST finalAst = compileText(
        "interface I:\n    const a: Int\n    let b: Any\n    def m(a: Int) -> Bool\n");
    const std::string text = moduleText(*generateModule(finalAst, "interface_demo.mlir"));

    // 构造原语只调用一次
    CHECK(countOf(text, "llvm.call @biu_interface_new") == 1);
    // 描述表 = 3 成员 × 2 槽（6）；方法签名表 = 3 项（3）；方法参数表 = 1 参数 × 3 槽（3）
    CHECK(countOf(text, "llvm.call @biu_tuple_set") == 12);
    // 模块级 → 走 biu_scope_var_def（不是 biu_var_def）
    CHECK(countOf(text, "llvm.call @biu_scope_var_def") == 1);
    CHECK(countOf(text, "llvm.call @biu_var_def") == 0);
    // 类型实参走 builtin.Any（const 变量的类型约束）
    CHECK(countOf(text, "llvm.call @biu_builtin_var_at") >= 1);

    // 嵌套在 def 内 → 接口名落**栈帧**（biu_var_def）；唯一的 biu_scope_var_def 来自
    // 外层 `def host` 自身的模块级 const 绑定（docs/grammar/def.md §3）
    const AST nestedAst = compileText(
        "def host() -> Any:\n    interface Inner:\n        const only: Int\n    pass\n");
    const std::string nested = moduleText(*generateModule(nestedAst, "interface_demo.nested"));
    CHECK(countOf(nested, "llvm.call @biu_interface_new") == 1);
    CHECK(countOf(nested, "llvm.call @biu_var_def") == 1);          // interface Inner
    CHECK(countOf(nested, "llvm.call @biu_scope_var_def") == 1);    // 仅 def host 自身
}

TEST_CASE("Interface.ConstWriteRejected", "[interface]")
{
    // 接口变量恒为 const → 赋值在生成期报错（docs/grammar/assign.md §3.1）
    CHECK_THAT(generateErrorText("interface I:\n    const a: Int\nI = 1\n"),
               Catch::Matchers::ContainsSubstring("不能给 const 变量赋值"));
    // 嵌套在 def 内同样如此
    CHECK_THAT(generateErrorText(
                   "def host() -> Any:\n    interface Inner:\n        let a: Int\n    Inner = 1\n"),
               Catch::Matchers::ContainsSubstring("不能给 const 变量赋值"));
}

// ===========================================================================
// 4. JIT：对象形状 / duck-typing / 落点
// ===========================================================================
TEST_CASE("Interface.JitObjectShape", "[interface]")
{
    InterfaceFixture f;
    const std::string src =
        "interface Named:\n"
        "    const name: Any\n"
        "    let count: Int\n"
        "    def greet(x: Any) -> Bool\n";
    biu_object *mod = f.jitRun(src, "shape");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr v = f.moduleVarValue(mod, "Named");
    REQUIRE(v != nullptr);
    biu_object *itf = (biu_object *)v;

    // 对象形状：type → builtin.Interface、extendType = BIU_INTERFACE_EXTEND_TYPE
    CHECK(itf->extendType == BIU_INTERFACE_EXTEND_TYPE);
    CHECK(biu_slot_ptr((biu_ptr)itf->type) == biu_builtin_var(&f.ctx, "Interface"));
    CHECK(itf->size == 3);

    // body[0] = 接口名
    biu_ptr namePtr = biu_slot_ptr(itf->body[BIU_INTERFACE_NAME_FIELD]);
    REQUIRE(namePtr != nullptr);
    REQUIRE(((biu_object *)namePtr)->head.type == GC_TYPE_BYTES);
    CHECK(std::string((const char *)((biu_bytes *)namePtr)->value,
                      ((biu_bytes *)namePtr)->size) == "Named");

    // body[1] = 描述表（3 成员 → 6 槽）
    biu_ptr descPtr = biu_slot_ptr(itf->body[BIU_INTERFACE_DESC_FIELD]);
    REQUIRE(descPtr != nullptr);
    REQUIRE(((biu_object *)descPtr)->head.type == GC_TYPE_TUPLE);
    biu_tuple *desc = (biu_tuple *)descPtr;
    CHECK(desc->size == 6);
    CHECK(descNameAt(desc, 0) == "name");
    CHECK(descNameAt(desc, 1) == "count");
    CHECK(descNameAt(desc, 2) == "greet");

    // body[2] = 方法参数签名表（3 成员 → 3 项；属性 NULL、方法 greet 一个参数）
    biu_ptr sigsPtr = biu_slot_ptr(itf->body[BIU_INTERFACE_METHOD_SIGS_FIELD]);
    REQUIRE(sigsPtr != nullptr);
    REQUIRE(((biu_object *)sigsPtr)->head.type == GC_TYPE_TUPLE);
    biu_tuple *sigs = (biu_tuple *)sigsPtr;
    CHECK(sigs->size == 3);
    CHECK(sigs->value[0] == nullptr);
    CHECK(sigs->value[1] == nullptr);
    biu_ptr greetSigPtr = sigs->value[2];
    REQUIRE(greetSigPtr != nullptr);
    REQUIRE(((biu_object *)greetSigPtr)->head.type == GC_TYPE_TUPLE);
    biu_tuple *greetSig = (biu_tuple *)greetSigPtr;
    CHECK(greetSig->size == BIU_PARAM_STRIDE);
    biu_ptr paramNamePtr = greetSig->value[BIU_PARAM_NAME_OFF];
    REQUIRE(paramNamePtr != nullptr);
    REQUIRE(((biu_object *)paramNamePtr)->head.type == GC_TYPE_BYTES);
    CHECK(std::string((const char *)((biu_bytes *)paramNamePtr)->value,
                      ((biu_bytes *)paramNamePtr)->size) == "x");
    CHECK(biu_slot_ptr(greetSig->value[BIU_PARAM_TYPE_OFF]) ==
          biu_builtin_var(&f.ctx, "Any"));
    CHECK(biu_slot_ptr(greetSig->value[BIU_PARAM_DEFAULT_OFF]) == nullptr);

    // 可读写性 tag：`const` → CONST / `let` → COMMON / 方法 → CONST
    CHECK(descTagAt(desc, 0) == FIELD_TAG_CONST);
    CHECK(descTagAt(desc, 1) == FIELD_TAG_COMMON);
    CHECK(descTagAt(desc, 2) == FIELD_TAG_CONST);

    // 成员约束槽：iVar 取类型约束、iFunc 取**返回**约束
    CHECK(biu_slot_ptr(desc->value[1]) != nullptr); // name: Any
    CHECK(biu_slot_ptr(desc->value[3]) == biu_builtin_var(&f.ctx, "Int")); // count: Int
    CHECK(biu_slot_ptr(desc->value[5]) == biu_builtin_var(&f.ctx, "Bool")); // greet -> Bool

    // 接口对象是 builtin.Interface 的**实例**（metatype 规则）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)itf, biu_builtin_var(&f.ctx, "Interface")));
    // 且接口类型是 builtin.Interface 的扩展
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)itf, (biu_ptr)itf));

    // 接口变量在模块 closure 里是 **const**
    biu_tuple *vd = f.moduleVarDesc(mod, "Named");
    REQUIRE(vd != nullptr);
    CHECK(biu_field_get_tag((biu_field)(uintptr_t)vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    CHECK(biu_slot_ptr(vd->value[BIU_VAR_TYPE_FIELD]) == biu_builtin_var(&f.ctx, "Any"));
}

TEST_CASE("Interface.JitModuleLevel", "[interface]")
{
    InterfaceFixture f;
    // 模块级 interface 的变量在 init 返回后仍可读（模块 closure 保活）
    biu_object *mod = f.jitRun(
        "interface I:\n    const a: Int\n    def m() -> Int\n", "module");
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr v = f.moduleVarValue(mod, "I");
    REQUIRE(v != nullptr);
    CHECK(((biu_object *)v)->extendType == BIU_INTERFACE_EXTEND_TYPE);

    // 多个接口互不干扰
    biu_object *mod2 = f.jitRun(
        "interface A:\n    let a: Int\n"
        "interface B:\n    let b: Any\n"
        "interface C:\n    def m() -> Any\n",
        "module3");
    REQUIRE(f.ctx.exception == nullptr);
    REQUIRE(f.moduleVarValue(mod2, "A") != nullptr);
    REQUIRE(f.moduleVarValue(mod2, "B") != nullptr);
    REQUIRE(f.moduleVarValue(mod2, "C") != nullptr);
    CHECK(((biu_object *)f.moduleVarValue(mod2, "A"))->extendType == BIU_INTERFACE_EXTEND_TYPE);
    CHECK(((biu_object *)f.moduleVarValue(mod2, "C"))->extendType == BIU_INTERFACE_EXTEND_TYPE);
}

TEST_CASE("Interface.RuntimeDuckTyping", "[interface]")
{
    InterfaceFixture f;
    runtime_ctx &ctx = f.ctx;
    biu_ptr interfaceMeta = biu_builtin_var(&ctx, "Interface");
    biu_ptr classMeta = biu_builtin_var(&ctx, "Class");
    biu_ptr intType = biu_builtin_var(&ctx, "Int");
    biu_ptr boolType = biu_builtin_var(&ctx, "Bool");
    REQUIRE(interfaceMeta != nullptr);
    REQUIRE(classMeta != nullptr);
    REQUIRE(intType != nullptr);
    REQUIRE(boolType != nullptr);

    // 手工构造 class「C」：成员索引表 = (名, 槽号) → 一个成员 x 落在槽 0
    auto makeClass = [&](const char *memberName) -> biu_object * {
        biu_object *cls = createGCObject(f.state, /*pin=*/true, classMeta, nullptr, 4);
        REQUIRE(cls != nullptr);
        cls->extendType = BIU_CLASS_EXTEND_TYPE;
        biu_tuple *index = createGCTuple(f.state, /*pin=*/true, 2);
        index->value[0] = (biu_ptr)mkBytes(f.state, memberName);
        index->value[1] = nullptr;
        object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD, (biu_ptr)index, FIELD_TAG_COMMON);
        return cls;
    };
    // 实例：type = cls，body[0] = 成员值
    auto makeInstance = [&](biu_object *cls, biu_ptr value) -> biu_object * {
        biu_object *inst = createGCObject(f.state, /*pin=*/true, (biu_ptr)cls, nullptr, 1);
        REQUIRE(inst != nullptr);
        object_set_field(inst, 0, value, FIELD_TAG_COMMON);
        return inst;
    };

    // 接口「HasX」：一个成员 x，约束 = Int；constMask = 0（`let x: Int`）
    auto makeInterface = [&](size_t memberCount, const char *memberName, biu_ptr constraint,
                             int64_t constMask) -> biu_object * {
        biu_tuple *desc = createGCTuple(f.state, /*pin=*/true, memberCount * 2);
        if (memberCount > 0)
        {
            desc->value[0] = (biu_ptr)mkBytes(f.state, memberName);
            desc->value[1] = constraint;
        }
        // 这些用例都是属性接口：签名表与成员索引对齐，每项为 NULL。
        biu_tuple *sigs = createGCTuple(f.state, /*pin=*/true, memberCount);
        for (size_t i = 0; i < memberCount; i++)
            sigs->value[i] = nullptr;
        biu_ptr itf = biu_interface_new(&ctx, (biu_ptr)mkBytes(f.state, "HasX"), (biu_ptr)desc,
                                        (biu_ptr)sigs, constMask);
        REQUIRE(itf != nullptr);
        CHECK(ctx.exception == nullptr);
        return (biu_object *)itf;
    };

    // ① 成员齐全且类型匹配 → 真
    {
        biu_object *itf = makeInterface(1, "x", intType, 0);
        biu_object *inst = makeInstance(makeClass("x"), intType);
        CHECK(biu_obj_is_type(&ctx, (biu_ptr)inst, (biu_ptr)itf));
    }
    // ② 缺成员（class 索引表里没有 x）→ 假
    {
        biu_object *itf = makeInterface(1, "x", intType, 0);
        biu_object *inst = makeInstance(makeClass("y"), intType);
        CHECK_FALSE(biu_obj_is_type(&ctx, (biu_ptr)inst, (biu_ptr)itf));
    }
    // ③ 类型不符（成员值是 Bool，约束是 Int）→ 假
    {
        biu_object *itf = makeInterface(1, "x", intType, 0);
        biu_object *inst = makeInstance(makeClass("x"), boolType);
        CHECK_FALSE(biu_obj_is_type(&ctx, (biu_ptr)inst, (biu_ptr)itf));
    }
    // ④ 空接口（0 成员）→ 恒真
    {
        biu_object *itf = makeInterface(0, "", nullptr, 0);
        biu_object *inst = makeInstance(makeClass("x"), intType);
        CHECK(biu_obj_is_type(&ctx, (biu_ptr)inst, (biu_ptr)itf));
    }
    // ⑤ 约束为 Any → 任意成员值都满足
    {
        biu_object *itf = makeInterface(1, "x", biu_builtin_var(&ctx, "Any"), 0);
        biu_object *inst = makeInstance(makeClass("x"), boolType);
        CHECK(biu_obj_is_type(&ctx, (biu_ptr)inst, (biu_ptr)itf));
    }
    // ⑥ 可读写性 tag 已写入（constMask = 1 → CONST）
    {
        biu_object *itf = makeInterface(1, "x", intType, 1);
        biu_tuple *desc = (biu_tuple *)biu_slot_ptr(itf->body[BIU_INTERFACE_DESC_FIELD]);
        REQUIRE(desc != nullptr);
        CHECK(descTagAt(desc, 0) == FIELD_TAG_CONST);
    }
    {
        biu_object *itf = makeInterface(1, "x", intType, 0);
        biu_tuple *desc = (biu_tuple *)biu_slot_ptr(itf->body[BIU_INTERFACE_DESC_FIELD]);
        REQUIRE(desc != nullptr);
        CHECK(descTagAt(desc, 0) == FIELD_TAG_COMMON);
    }
}

TEST_CASE("Interface.RuntimeRejectsBadDesc", "[interface]")
{
    InterfaceFixture f;
    runtime_ctx &ctx = f.ctx;
    biu_bytes *name = mkBytes(f.state, "Bad");
    biu_tuple *emptySigs = createGCTuple(f.state, /*pin=*/true, 0);

    // 描述表长度必须是偶数
    biu_tuple *odd = createGCTuple(f.state, /*pin=*/true, 1);
    odd->value[0] = (biu_ptr)mkBytes(f.state, "x");
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)odd, (biu_ptr)emptySigs, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 成员名必须是非空 biu_bytes
    biu_tuple *badName = createGCTuple(f.state, /*pin=*/true, 2);
    badName->value[0] = nullptr;
    badName->value[1] = nullptr;
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)badName, (biu_ptr)emptySigs, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 接口名不能为空
    biu_bytes *emptyName = createGCBytes(f.state, /*pin=*/true, 0);
    biu_tuple *empty = createGCTuple(f.state, /*pin=*/true, 0);
    CHECK(biu_interface_new(&ctx, (biu_ptr)emptyName, (biu_ptr)empty, (biu_ptr)emptySigs, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 非元组描述表 → NULL
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, nullptr, (biu_ptr)emptySigs, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 合法：0 成员的接口可以构造（空接口）
    ctx.exception = nullptr;
    biu_ptr ok = biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)empty, (biu_ptr)emptySigs, 0);
    REQUIRE(ok != nullptr);
    CHECK(ctx.exception == nullptr);
    CHECK(((biu_object *)ok)->extendType == BIU_INTERFACE_EXTEND_TYPE);
}

TEST_CASE("Interface.RuntimeRejectsBadSigs", "[interface]")
{
    InterfaceFixture f;
    runtime_ctx &ctx = f.ctx;
    biu_bytes *name = mkBytes(f.state, "BadSigs");
    biu_ptr anyType = biu_builtin_var_at(&ctx, BIU_BUILTIN_ANY);
    biu_ptr paramName = (biu_ptr)mkBytes(f.state, "x");

    // 一个方法成员的合法描述表；签名表按成员索引对齐。
    biu_tuple *desc = createGCTuple(f.state, /*pin=*/true, 2);
    desc->value[0] = (biu_ptr)mkBytes(f.state, "f");
    desc->value[1] = anyType;
    biu_tuple *emptySig = createGCTuple(f.state, /*pin=*/true, 0);
    biu_tuple *validSigs = createGCTuple(f.state, /*pin=*/true, 1);
    validSigs->value[0] = (biu_ptr)emptySig;

    // 签名表本身必须是非空元组
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)name, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 签名表项数必须与成员数对齐
    biu_tuple *wrongLen = createGCTuple(f.state, /*pin=*/true, 2);
    wrongLen->value[0] = (biu_ptr)emptySig;
    wrongLen->value[1] = nullptr;
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)wrongLen, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 方法签名项必须是元组（NULL 才表示属性）
    biu_tuple *notTuple = createGCTuple(f.state, /*pin=*/true, 1);
    notTuple->value[0] = paramName;
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)notTuple, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 参数描述表长度必须是 BIU_PARAM_STRIDE 的倍数
    biu_tuple *badShape = createGCTuple(f.state, /*pin=*/true, 1);
    biu_tuple *oneItemSigSigs = createGCTuple(f.state, /*pin=*/true, 1);
    oneItemSigSigs->value[0] = (biu_ptr)badShape;
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)oneItemSigSigs, 0) == nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 参数名必须是非空 biu_bytes
    biu_tuple *badParamName = createGCTuple(f.state, /*pin=*/true, 3);
    badParamName->value[BIU_PARAM_NAME_OFF] = nullptr;
    badParamName->value[BIU_PARAM_TYPE_OFF] = anyType;
    badParamName->value[BIU_PARAM_DEFAULT_OFF] = nullptr;
    biu_tuple *badParamNameSigs = createGCTuple(f.state, /*pin=*/true, 1);
    badParamNameSigs->value[0] = (biu_ptr)badParamName;
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)badParamNameSigs, 0) ==
          nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 参数约束不是类型对象
    biu_tuple *badParamType = createGCTuple(f.state, /*pin=*/true, 3);
    badParamType->value[BIU_PARAM_NAME_OFF] = paramName;
    badParamType->value[BIU_PARAM_TYPE_OFF] = paramName;
    badParamType->value[BIU_PARAM_DEFAULT_OFF] = nullptr;
    biu_tuple *badParamTypeSigs = createGCTuple(f.state, /*pin=*/true, 1);
    badParamTypeSigs->value[0] = (biu_ptr)badParamType;
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)badParamTypeSigs, 0) ==
          nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 接口方法参数不允许默认值
    biu_tuple *badDefault = createGCTuple(f.state, /*pin=*/true, 3);
    badDefault->value[BIU_PARAM_NAME_OFF] = paramName;
    badDefault->value[BIU_PARAM_TYPE_OFF] = anyType;
    badDefault->value[BIU_PARAM_DEFAULT_OFF] = anyType;
    biu_tuple *badDefaultSigs = createGCTuple(f.state, /*pin=*/true, 1);
    badDefaultSigs->value[0] = (biu_ptr)badDefault;
    CHECK(biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)badDefaultSigs, 0) ==
          nullptr);
    CHECK(ctx.exception != nullptr);
    ctx.exception = nullptr;

    // 合法：一个无参数方法
    biu_ptr ok = biu_interface_new(&ctx, (biu_ptr)name, (biu_ptr)desc, (biu_ptr)validSigs, 0);
    REQUIRE(ok != nullptr);
    CHECK(ctx.exception == nullptr);
    CHECK(((biu_object *)ok)->size == 3);
}

TEST_CASE("Interface.JitNestedInDef", "[interface]")
{
    InterfaceFixture f;
    // 嵌套 interface 落栈帧；函数返回该接口对象（证明内层可见且构造成功）
    biu_object *mod = f.jitRun(
        "def host() -> Any:\n"
        "    interface Inner:\n"
        "        const only: Int\n"
        "        def run(x: Int) -> Bool\n"
        "    return Inner\n",
        "nested");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr hostFn = f.moduleVarValue(mod, "host");
    REQUIRE(hostFn != nullptr);
    biu_ptr returned = f.call(hostFn);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(returned != nullptr);
    biu_object *itf = (biu_object *)returned;
    CHECK(itf->extendType == BIU_INTERFACE_EXTEND_TYPE);
    biu_ptr descPtr = biu_slot_ptr(itf->body[BIU_INTERFACE_DESC_FIELD]);
    REQUIRE(descPtr != nullptr);
    biu_tuple *desc = (biu_tuple *)descPtr;
    CHECK(desc->size == 4);
    CHECK(descNameAt(desc, 0) == "only");
    CHECK(descNameAt(desc, 1) == "run");
    CHECK(descTagAt(desc, 0) == FIELD_TAG_CONST);
    CHECK(descTagAt(desc, 1) == FIELD_TAG_CONST);
}

TEST_CASE("Interface.JitMethodReturnCovariance", "[interface]")
{
    InterfaceFixture f;
    biu_object *mod = f.jitRun(
        "interface IAnyRet:\n"
        "    def describe_int() -> Any\n"
        "interface IIntRet:\n"
        "    def describe_any() -> Int\n"
        "class CInt:\n"
        "    def describe_int() -> Int:\n"
        "        return 1\n"
        "class CAny:\n"
        "    def describe_any() -> Any:\n"
        "        return 1\n"
        "let c_int: Any = CInt()\n"
        "let c_any: Any = CAny()\n"
        "let ok_any: Any = c_int is IAnyRet\n"
        "let ok_int: Any = c_any is IIntRet\n",
        "sig_return");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.moduleVarValue(mod, "ok_any") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(f.moduleVarValue(mod, "ok_int") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
}

TEST_CASE("Interface.JitMethodParameterContravariance", "[interface]")
{
    InterfaceFixture f;
    biu_object *mod = f.jitRun(
        "interface IIntParam:\n"
        "    def consume_wide(x: Int) -> Bool\n"
        "interface IAnyParam:\n"
        "    def consume_narrow(x: Any) -> Bool\n"
        "class Wide:\n"
        "    def consume_wide(x: Any) -> Bool:\n"
        "        return True\n"
        "class Narrow:\n"
        "    def consume_narrow(x: Int) -> Bool:\n"
        "        return True\n"
        "let w: Any = Wide()\n"
        "let n: Any = Narrow()\n"
        "let ok_wide: Any = w is IIntParam\n"
        "let ok_narrow: Any = n is IAnyParam\n",
        "sig_param");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.moduleVarValue(mod, "ok_wide") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(f.moduleVarValue(mod, "ok_narrow") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
}

TEST_CASE("Interface.JitMethodParameterNamesAndDefaults", "[interface]")
{
    InterfaceFixture f;
    biu_object *mod = f.jitRun(
        "interface INamed:\n"
        "    def m_name(x: Int) -> Any\n"
        "interface IDefault:\n"
        "    def m_default(x: Int) -> Any\n"
        "interface IMethod:\n"
        "    def f(x: Int) -> Any\n"
        "interface ICount:\n"
        "    def two(x: Int, y: Int) -> Any\n"
        "class Renamed:\n"
        "    def m_name(y: Int) -> Any:\n"
        "        return 1\n"
        "class Defaulted:\n"
        "    def m_default(x: Int = 1) -> Any:\n"
        "        return 1\n"
        "class NotFunc:\n"
        "    let f: Int = 1\n"
        "class One:\n"
        "    def two(x: Int) -> Any:\n"
        "        return 1\n"
        "let r: Any = Renamed()\n"
        "let d: Any = Defaulted()\n"
        "let nf: Any = NotFunc()\n"
        "let o: Any = One()\n"
        "let ok_name: Any = r is INamed\n"
        "let ok_default: Any = d is IDefault\n"
        "let ok_nonfunc: Any = nf is IMethod\n"
        "let ok_count: Any = o is ICount\n",
        "sig_names");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.moduleVarValue(mod, "ok_name") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
    CHECK(f.moduleVarValue(mod, "ok_default") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
    CHECK(f.moduleVarValue(mod, "ok_nonfunc") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
    CHECK(f.moduleVarValue(mod, "ok_count") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
}

TEST_CASE("Interface.JitMethodSelfAndTypeSpec", "[interface]")
{
    InterfaceFixture f;
    biu_object *mod = f.jitRun(
        "interface ICopy:\n"
        "    def copy(other: Self) -> Self\n"
        "class C:\n"
        "    def copy(other: Self) -> Self:\n"
        "        return other\n"
        "interface ILists:\n"
        "    def merge(xs: List{Int}) -> List{Int}\n"
        "interface IListStr:\n"
        "    def merge_str(xs: List{Str}) -> List{Str}\n"
        "class Lists:\n"
        "    def merge(xs: List{Int}) -> List{Int}:\n"
        "        return xs\n"
        "class ListsMismatch:\n"
        "    def merge_str(xs: List{Int}) -> List{Int}:\n"
        "        return xs\n"
        "let c: Any = C()\n"
        "let l: Any = Lists()\n"
        "let lm: Any = ListsMismatch()\n"
        "let ok_copy: Any = c is ICopy\n"
        "let ok_spec: Any = l is ILists\n"
        "let ok_spec_mismatch: Any = lm is IListStr\n",
        "sig_self_spec");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.moduleVarValue(mod, "ok_copy") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(f.moduleVarValue(mod, "ok_spec") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(f.moduleVarValue(mod, "ok_spec_mismatch") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
}

TEST_CASE("Interface.JitMethodSelfResolution", "[interface]")
{
    InterfaceFixture f;
    biu_object *mod = f.jitRun(
        "class CSelf:\n"
        "    def clone(other: Self) -> Self:\n"
        "        return other\n"
        "interface IConcrete:\n"
        "    def clone(other: CSelf) -> CSelf\n"
        "class CConcrete:\n"
        "    def clone2(other: CConcrete) -> CConcrete:\n"
        "        return other\n"
        "interface ISelf:\n"
        "    def clone2(other: Self) -> Self\n"
        "let cs: Any = CSelf()\n"
        "let cc: Any = CConcrete()\n"
        "let ok_self_to_concrete: Any = cs is IConcrete\n"
        "let ok_concrete_to_self: Any = cc is ISelf\n",
        "sig_self_resolution");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.moduleVarValue(mod, "ok_self_to_concrete") ==
          biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(f.moduleVarValue(mod, "ok_concrete_to_self") ==
          biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
}

TEST_CASE("Interface.JitPropertyStillDuckTyped", "[interface]")
{
    InterfaceFixture f;
    biu_object *mod = f.jitRun(
        "interface IX:\n"
        "    let x: Int\n"
        "class CX:\n"
        "    let x: Int = 1\n"
        "let cx: Any = CX()\n"
        "let ok: Any = cx is IX\n",
        "duck_property");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.moduleVarValue(mod, "ok") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
}

TEST_CASE("Interface.JitBuiltinIterableSignatures", "[interface]")
{
    InterfaceFixture f;
    biu_object *mod = f.jitRun(
        "let l: Any = List{Int}()\n"
        "let s: Any = Str.char(97)\n"
        "let it: Any = l.iter()\n"
        "let ok_list: Any = l is Iterable\n"
        "let ok_str: Any = s is Iterable\n"
        "let ok_iter: Any = it is Iterator\n",
        "builtin_iter_sigs");
    REQUIRE(f.ctx.exception == nullptr);
    CHECK(f.moduleVarValue(mod, "ok_list") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(f.moduleVarValue(mod, "ok_str") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(f.moduleVarValue(mod, "ok_iter") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
}
