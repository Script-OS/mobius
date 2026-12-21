// 单元测试：enum 定义语句 enumStmt 与 enum 专用 block（docs/grammar/enum.md）
//
// 覆盖：
//   1. 文法：`enumStmt` 根节点 = Keyword("enum") + Identifier() 的 SeqNode；正文块 =
//      enumBlock；`enum` 是保留关键字
//   2. **专用 block**：enumBlock 只装配 enumItem —— 任何非枚举项语句 → block parse failed.
//   3. 分组属性：category = 1、head/next/tail/tailable 全 true（每条 enum 自成一组）
//   4. $IR 形状：`$IR/enum` + `$IR/enum_name` + N × `$IR/enum_item`（源码顺序）
//   5. 语义检查：同作用域重名（跨 let/const/def/enum）、枚举项重名
//   6. 代码生成：`biu_enum_new` + 符号表装配 + const 绑定（模块 closure / 栈帧）
//   7. JIT：对象形状（与 builtin.Bool 同构）、与 builtin.Enum 的**元类型实例**关系、
//      符号归属判定、跨 enum 不可互换、嵌套 enum 落栈帧、空 enum
//
// 测试框架：Catch2 v3；MLIR 部分用 C++ API（libMLIR.so），JIT 走 convert-scf-to-cf +
// convert-to-llvm（与 def_test.cpp / exp_lowering_test.cpp 同一通路）。

#include <catch2/catch_all.hpp>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../src/biuc/enum.hpp"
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
            TokenStream(Tokenizer("enum.biu", makeStream(text), false)));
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

    // 只取**唯一**的 `$IR/enum`（单条 enum 的用例）
    const AST *firstEnum(const AST &root)
    {
        for (size_t i = 0;; ++i)
        {
            const AST *stmt = stmtAt(root, i);
            if (stmt == nullptr)
                return nullptr;
            if (irIsEnumNode(*stmt))
                return stmt;
        }
    }

    // 文法环境（属性 / block 装配断言用）
    struct GrammarFixture
    {
        CompileContext ctx;
        explicit GrammarFixture(const std::string &text)
            : ctx(TokenStream(Tokenizer("enum.biu", makeStream(text), false))) {}

        StmtRule *stmtRule(const std::u8string &name)
        {
            for (const auto &rule : ctx.commonBlock->subRules)
                if (std::get<1>(rule->rule) == name)
                    return rule.get();
            return nullptr;
        }

        // 子块内的语句规则（enumItem 挂在 enumBlock 下，不在 commonBlock 里）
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

    biu_bytes *mkBytes(GCState *state, const char *text)
    {
        const size_t len = std::strlen(text);
        biu_bytes *b = createGCBytes(state, /*pin=*/true, len);
        std::memcpy(b->value, text, len);
        return b;
    }

    // JIT 与运行期夹具（模块级 enum / 嵌套 enum / 类型判定）
    struct EnumFixture
    {
        GCState *state;
        biu_tuple *bottom;
        runtime_ctx ctx;
        biu_object *builtinMod;
        std::unique_ptr<mlir::ExecutionEngine> engine; // 必须活到用例结束（机器码归它所有）

        EnumFixture() : state(createGCState())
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
        ~EnumFixture() { releaseGCState(state); }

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

        // 编译 + JIT + 执行 init 入口；返回模块对象
        biu_object *jitRun(const std::string &text, const std::string &name)
        {
            AST finalAst = compileText(text);
            auto module = generateModule(finalAst, "enum_demo." + name);
            engine = makeEngine(module.release());
            REQUIRE(engine != nullptr);

            const std::string symbol = "biu_module$init$enum_demo." + name;
            auto addr = engine->lookup(symbol);
            REQUIRE(static_cast<bool>(addr));
            auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());

            biu_object *mod = makeModuleShell("enum_demo." + name);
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
                // §14 enum 类型对象构造
                {"biu_enum_new", reinterpret_cast<void *>(&biu_enum_new)},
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
TEST_CASE("Enum.ParseShapes", "[enum]")
{
    // 基本形态：enum 名 + 缩进正文里的枚举项
    CHECK_NOTHROW(parseAll("enum Color:\n    Red\n    Green\n"));
    // 单条目 / 多项 / 与其它语句混排
    CHECK_NOTHROW(parseAll("enum One:\n    Only\n"));
    CHECK_NOTHROW(parseAll("enum Many:\n    A\n    B\n    C\n    D\n"));
    CHECK_NOTHROW(parseAll("enum Color:\n    Red\nlet x: Any = 1\n"));
    // 嵌套在 def 体内（词法作用域 = 该函数）
    CHECK_NOTHROW(parseAll("def host() -> Any:\n    enum Inner:\n        A\n    pass\n"));
    // 缺正文块（没有 `:` + 缩进）→ 解析失败
    CHECK(parseError("enum E\n") != "<no exception>");
}

TEST_CASE("Enum.BlockRejectsNonItems", "[enum]")
{
    // enumBlock **只装配 enumItem**（没有 expression 规则）→ 非枚举项语句一律
    // `block parse failed.`（docs/grammar/enum.md §1）
    CHECK(parseError("enum E:\n    let x: Any = 1\n") != "<no exception>");
    CHECK(parseError("enum E:\n    if True:\n        pass\n") != "<no exception>");
    CHECK(parseError("enum E:\n    1 + 2\n") != "<no exception>");
    CHECK(parseError("enum E:\n    pass\n") != "<no exception>");
    CHECK(parseError("enum E:\n    def f() -> Any:\n        pass\n") != "<no exception>");
    // 枚举项本身合法
    CHECK_NOTHROW(parseAll("enum E:\n    A\n    B\n    C\n"));
}

TEST_CASE("Enum.KeywordReserved", "[enum]")
{
    // `enum` 被登记为保留关键字 → 不能再作标识符
    CHECK(parseError("let enum: Any = 1\n") != "<no exception>");
    CHECK(parseError("enum = 1\n") != "<no exception>");
    // 前缀相同的标识符不受影响
    CHECK_NOTHROW(parseAll("let enums: Any = 1\n"));
    CHECK_NOTHROW(parseAll("let my_enum: Any = 1\n"));
}

TEST_CASE("Enum.Attributes", "[enum]")
{
    // category = 1，head / next / tail / tailable 全 true（每条 enum 自成一组）
    GrammarFixture f("enum E:\n    A\n");
    StmtRule *rule = f.stmtRule(u8"enumStmt");
    REQUIRE(rule != nullptr);
    CHECK(rule->attr.category == 1);
    CHECK(rule->attr.head);
    CHECK(rule->attr.next);
    CHECK(rule->attr.tail);
    CHECK(rule->attr.tailable);

    // enumItem：category = 0，无子块（它挂在 enumBlock->subRules 下）
    StmtRule *item = GrammarFixture::subRule(rule, u8"enumItem");
    REQUIRE(item != nullptr);
    CHECK(item->attr.category == 0);
    CHECK(item->subBlock == nullptr);

    // enumStmt 的子块 = enumBlock
    REQUIRE(rule->subBlock != nullptr);
    CHECK(std::get<1>(rule->subBlock->rule) == u8"enumBlock");
    // enumBlock 里**只有** enumItem（没有 expression-stmt）
    REQUIRE(rule->subBlock->subRules.size() == 1);
    CHECK(std::get<1>(rule->subBlock->subRules[0]->rule) == u8"enumItem");
}

TEST_CASE("Enum.StmtInfo", "[enum]")
{
    // enumInfoOf：名字 + 枚举项（源码顺序）
    const AST root = parseAll("enum Color:\n    Red\n    Green\n    Blue\n");
    const AST *stmt = subAst(root, 0);
    REQUIRE(stmt != nullptr);
    REQUIRE(std::get<1>(stmt->rule) == u8"enumStmt");

    auto info = enumInfoOf(*stmt);
    REQUIRE(info.has_value());
    CHECK(info->name == u8"Color");
    REQUIRE(info->items.size() == 3);
    CHECK(info->items[0] == u8"Red");
    CHECK(info->items[1] == u8"Green");
    CHECK(info->items[2] == u8"Blue");

    // 根节点 = Keyword("enum") + Identifier() 的 SeqNode（两个裸 token，无包裹层）
    const AST *seq = subAst(*stmt, 0);
    REQUIRE(seq != nullptr);
    REQUIRE(seq->subNodes.size() == 2);
    REQUIRE(subToken(*seq, 0) != nullptr);
    REQUIRE(subToken(*seq, 1) != nullptr);
    CHECK(subToken(*seq, 0)->data == u8"enum");
    CHECK(subToken(*seq, 0)->subtype == KeywordTokenId);
    CHECK(subToken(*seq, 1)->data == u8"Color");
    CHECK(subToken(*seq, 1)->subtype == IdentifierTokenId);
}

// ===========================================================================
// 2. $IR 形状与分组
// ===========================================================================
TEST_CASE("Enum.IrShapes", "[enum]")
{
    const AST root = compileText("enum Color:\n    Red\n    Green\n");
    const AST *ir = firstEnum(root);
    REQUIRE(ir != nullptr);
    CHECK(irIsEnumNode(*ir));
    CHECK(irEnumNameOf(*ir) == u8"Color");
    const std::vector<std::u8string> items = irEnumItemsOf(*ir);
    REQUIRE(items.size() == 2);
    CHECK(items[0] == u8"Red");
    CHECK(items[1] == u8"Green");

    // 子节点顺序：enum_name 在最前，其后按源码顺序是 enum_item
    const std::vector<const AST *> parts = astParts(*ir);
    REQUIRE(parts.size() == 3);
    CHECK(std::get<1>(parts[0]->rule) == u8"enum_name");
    CHECK(std::get<1>(parts[1]->rule) == u8"enum_item");
    CHECK(std::get<1>(parts[2]->rule) == u8"enum_item");

    // enumBlock 包裹层**不保留**（与 $IR/def 丢掉分组 block 同理）
    for (const AST *part : parts)
        CHECK(std::get<1>(part->rule) != u8"enumBlock");

    // 名字 / 项名都是**裸 token**（与 $IR/def_name 同款，不另设表达式子节点）
    for (const AST *part : parts)
    {
        REQUIRE(part->subNodes.size() == 1);
        CHECK(std::holds_alternative<TokenStream::Token>(part->subNodes[0]));
    }
}

TEST_CASE("Enum.Grouping", "[enum]")
{
    // 两条 enum：各自成组（category 1 + tail）→ 顶层两个 $IR/enum
    {
        const AST root = compileText("enum A:\n    X\nenum B:\n    Y\n");
        CHECK(irIsEnumNode(*stmtAt(root, 0)));
        CHECK(irIsEnumNode(*stmtAt(root, 1)));
        CHECK(stmtAt(root, 2) == nullptr);
        CHECK(irEnumNameOf(*stmtAt(root, 0)) == u8"A");
        CHECK(irEnumNameOf(*stmtAt(root, 1)) == u8"B");
    }
    // enum 与 def 相邻：同组号（1）但靠 tail 各自收尾 → 互不合并
    {
        const AST root = compileText("enum A:\n    X\ndef f() -> Any:\n    pass\n");
        CHECK(irIsEnumNode(*stmtAt(root, 0)));
        CHECK(std::get<1>(stmtAt(root, 1)->rule) == u8"def");
        CHECK(stmtAt(root, 2) == nullptr);
    }
    // def 在前、enum 在后同样各自成组
    {
        const AST root = compileText("def f() -> Any:\n    pass\nenum A:\n    X\n");
        CHECK(std::get<1>(stmtAt(root, 0)->rule) == u8"def");
        CHECK(irIsEnumNode(*stmtAt(root, 1)));
    }
}

// ===========================================================================
// 3. 语义检查
// ===========================================================================
TEST_CASE("Enum.SemanticErrors", "[enum]")
{
    // 同作用域重名：enum vs enum / let / const / def
    CHECK(compileErrorText("enum E:\n    A\nenum E:\n    B\n").find("已定义") != std::string::npos);
    CHECK(compileErrorText("let E: Any = 1\nenum E:\n    A\n").find("已定义") != std::string::npos);
    CHECK(compileErrorText("const E: Any = 1\nenum E:\n    A\n").find("已定义") != std::string::npos);
    CHECK(compileErrorText("def E() -> Any:\n    pass\nenum E:\n    A\n").find("已定义") != std::string::npos);

    // 枚举项重名（同一 enum 内）
    CHECK(compileErrorText("enum E:\n    A\n    A\n").find("枚举项重复") != std::string::npos);

    // 合法：不同作用域 / 不同名字
    CHECK_NOTHROW(compileText("enum A:\n    X\nenum B:\n    X\n"));
}

// ===========================================================================
// 4. 代码生成（MLIR 结构）
// ===========================================================================
TEST_CASE("Enum.MlirStructure", "[enum]")
{
    const AST root = compileText("enum Color:\n    Red\n    Green\n");
    auto module = generateModule(root, "enum_demo.struct");
    const std::string text = moduleText(*module);

    // 一次 enum 构造：1 个 biu_enum_new
    CHECK(countOf(text, "llvm.call @biu_enum_new") == 1);
    // 名字 1 + 每项 "E.A" 1 → biu_bytes_new 共 1 + N 次
    CHECK(countOf(text, "llvm.call @biu_bytes_new") == 3);
    // 符号表：1 个 biu_tuple_new + N 次 biu_tuple_set
    CHECK(countOf(text, "llvm.call @biu_tuple_new") == 1);
    CHECK(countOf(text, "llvm.call @biu_tuple_set") == 2);
    // 模块级 enum → 模块 closure 的 const 变量（biu_scope_var_def，isConst = true）
    CHECK(countOf(text, "llvm.call @biu_scope_var_def") == 1);
    CHECK(countOf(text, "llvm.call @biu_var_def") == 0);
    // isConst 实参恒为 true（MLIR 打印为 llvm.mlir.constant(true) : i1）
    CHECK(text.find("llvm.mlir.constant(true) : i1") != std::string::npos);
    // 符号全名（"<enum>.<item>"）作为字符串全局量落盘
    CHECK(text.find("__biu_str_0(\"Color") != std::string::npos);
    CHECK(text.find("Color.Red") != std::string::npos);
    CHECK(text.find("Color.Green") != std::string::npos);
}

// ===========================================================================
// 5. JIT：对象形状与类型判定
// ===========================================================================
TEST_CASE("Enum.JitModuleLevel", "[enum]")
{
    EnumFixture f;
    biu_object *mod = f.jitRun("enum Color:\n    Red\n    Green\n", "modulelevel");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr value = f.moduleVarValue(mod, "Color");
    REQUIRE(value != nullptr);
    REQUIRE(((biu_object *)value)->head.type == GC_TYPE_OBJECT);
    biu_object *enumObj = (biu_object *)value;

    // 与 builtin.Bool 同构：type → builtin.Enum、extendType = BIU_ENUM_EXTEND_TYPE
    CHECK(enumObj->type == biu_builtin_var(&f.ctx, "Enum"));
    CHECK(enumObj->extendType == BIU_ENUM_EXTEND_TYPE);
    CHECK(enumObj->size == 2);

    // body[0] = 名
    biu_ptr namePtr = biu_slot_ptr(enumObj->body[BIU_ENUM_NAME_FIELD]);
    REQUIRE(namePtr != nullptr);
    CHECK(((biu_object *)namePtr)->head.type == GC_TYPE_BYTES);
    CHECK(std::string(((biu_bytes *)namePtr)->value,
                      ((biu_bytes *)namePtr)->value + ((biu_bytes *)namePtr)->size) == "Color");

    // body[1] = 符号表，2 项，逐项检查
    biu_ptr symsPtr = biu_slot_ptr(enumObj->body[BIU_ENUM_SYMBOLS_FIELD]);
    REQUIRE(symsPtr != nullptr);
    REQUIRE(((biu_object *)symsPtr)->head.type == GC_TYPE_TUPLE);
    biu_tuple *syms = (biu_tuple *)symsPtr;
    REQUIRE(syms->size == 2);
    const char *expected[2] = {"Color.Red", "Color.Green"};
    for (size_t i = 0; i < 2; ++i)
    {
        biu_ptr symPtr = syms->value[i];
        REQUIRE(symPtr != nullptr);
        REQUIRE(((biu_object *)symPtr)->head.type == GC_TYPE_OBJECT);
        biu_object *sym = (biu_object *)symPtr;
        CHECK(sym->type == biu_builtin_var(&f.ctx, "Symbol"));
        CHECK(sym->extendType == BIU_SYMBOL_EXTEND_TYPE);
        CHECK(sym->size == 2);
        // body[0] = 全名 "<enum>.<item>"
        biu_ptr nm = biu_slot_ptr(sym->body[BIU_SYMBOL_NAME_FIELD]);
        REQUIRE(nm != nullptr);
        REQUIRE(((biu_object *)nm)->head.type == GC_TYPE_BYTES);
        CHECK(std::string(((biu_bytes *)nm)->value,
                          ((biu_bytes *)nm)->value + ((biu_bytes *)nm)->size) == expected[i]);
        // body[1] = 所属枚举（指针恒等）
        CHECK(biu_slot_ptr(sym->body[BIU_SYMBOL_ENUM_FIELD]) == (biu_ptr)enumObj);
    }
}

TEST_CASE("Enum.JitItemAccess", "[enum]")
{
    EnumFixture f;
    biu_object *mod = f.jitRun(R"BIU(
enum Color:
    Red
    Green

let r: Any = Color.Red
if r is Color:
    pass
else:
    raise 1

let g: Any = Color.Green
if g is Color:
    pass
else:
    raise 2

let bt: Any = Bool.True
if bt is Bool:
    pass
else:
    raise 3

let op: Any = Operator.Add
if op is Operator:
    pass
else:
    raise 4

let n: Any = Color.__name
let s: Any = Color.__symbols
)BIU",
                            "itemaccess");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr color = f.moduleVarValue(mod, "Color");
    REQUIRE(color != nullptr);
    biu_ptr symsPtr = biu_slot_ptr(((biu_object *)color)->body[BIU_ENUM_SYMBOLS_FIELD]);
    REQUIRE(symsPtr != nullptr);
    biu_tuple *syms = (biu_tuple *)symsPtr;
    REQUIRE(syms->size == 2);
    CHECK(f.moduleVarValue(mod, "r") == biu_slot_ptr(syms->value[0]));
    CHECK(f.moduleVarValue(mod, "g") == biu_slot_ptr(syms->value[1]));
    CHECK(f.moduleVarValue(mod, "bt") == biu_builtin_var(&f.ctx, "True"));
    biu_ptr opSymsPtr = biu_slot_ptr(((biu_object *)biu_builtin_var(&f.ctx, "Operator"))
                                         ->body[BIU_ENUM_SYMBOLS_FIELD]);
    REQUIRE(opSymsPtr != nullptr);
    CHECK(f.moduleVarValue(mod, "op") ==
          biu_slot_ptr(((biu_tuple *)opSymsPtr)->value[7])); // Add 的枚举序
}

TEST_CASE("Enum.TypeRelations", "[enum]")
{
    // docs/grammar/enum.md §5 的推论表：全部沿用既有类型规则，零特例
    EnumFixture f;
    biu_object *mod = f.jitRun("enum Color:\n    Red\n    Green\nenum Size:\n    Small\n", "relations");
    REQUIRE(f.ctx.exception == nullptr);

    biu_object *color = (biu_object *)f.moduleVarValue(mod, "Color");
    biu_object *size = (biu_object *)f.moduleVarValue(mod, "Size");
    REQUIRE(color != nullptr);
    REQUIRE(size != nullptr);
    biu_ptr red = ((biu_tuple *)biu_slot_ptr(color->body[BIU_ENUM_SYMBOLS_FIELD]))->value[0];
    REQUIRE(red != nullptr);

    biu_ptr enumAnchor = biu_builtin_var(&f.ctx, "Enum");
    biu_ptr symbolAnchor = biu_builtin_var(&f.ctx, "Symbol");
    biu_ptr anyAnchor = biu_builtin_var(&f.ctx, "Any");
    biu_ptr boolEnum = biu_builtin_var(&f.ctx, "Bool");
    REQUIRE(enumAnchor != nullptr);
    REQUIRE(symbolAnchor != nullptr);
    REQUIRE(anyAnchor != nullptr);
    REQUIRE(boolEnum != nullptr);

    // 1. 用户 enum 是 builtin.Enum 的实例（biu_type_is_type 步骤 5b）
    CHECK(biu_type_is_type(&f.ctx, (biu_ptr)color, enumAnchor));
    // 2. 经 biu_obj_is_type 同样成立（第 7 步 → 上一条）
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)color, enumAnchor));
    // 3. 符号量属于其枚举（biu_type_is_type 第 10 条）
    CHECK(biu_obj_is_type(&f.ctx, red, (biu_ptr)color));
    // 4. 符号量是 builtin.Symbol 的实例
    CHECK(biu_obj_is_type(&f.ctx, red, symbolAnchor));
    // 5. 跨枚举不可互换：Color.Red 不是 builtin.Bool 的符号量
    CHECK_FALSE(biu_type_is_type(&f.ctx, red, boolEnum));
    CHECK_FALSE(biu_obj_is_type(&f.ctx, red, (biu_ptr)size));
    // 6. 所有的类型都是 Any 的扩展 / None 是所有类型的扩展
    CHECK(biu_obj_is_type(&f.ctx, (biu_ptr)color, anyAnchor));
    CHECK(biu_obj_is_type(&f.ctx, NULL, (biu_ptr)color));
    // 7. builtin.Bool 自身仍是 builtin.Enum 的实例（新增内容不改变既有行为）
    CHECK(biu_type_is_type(&f.ctx, boolEnum, enumAnchor));
}

TEST_CASE("Enum.RuntimeEmptySymbolTable", "[enum]")
{
    // 运行期原语容忍 0 符号（`biu_enum_new` 的 `symbol_names` 允许空元组）。
    // 注：**源码层写不出空 enum 体** —— enumBlock 只装配 enumItem，`:` 之后必须至少
    // 一个枚举项（docs/grammar/enum.md §6 已记录）。故本用例直接驱动 §14 原语。
    EnumFixture f;
    biu_bytes *name = mkBytes(f.state, "Empty");
    biu_ptr enumPtr = biu_enum_new(&f.ctx, (biu_ptr)name, (biu_ptr)f.state->emptyTuple);
    REQUIRE(f.ctx.exception == nullptr);
    REQUIRE(enumPtr != nullptr);
    biu_object *enumObj = (biu_object *)enumPtr;
    CHECK(enumObj->extendType == BIU_ENUM_EXTEND_TYPE);
    biu_ptr symsPtr = biu_slot_ptr(enumObj->body[BIU_ENUM_SYMBOLS_FIELD]);
    REQUIRE(symsPtr != nullptr);
    CHECK(((biu_tuple *)symsPtr)->size == 0);
    // 非法入参被拒：NULL 名 / 非元组的符号表 / 锚点缺失之外的错误路径
    f.ctx.exception = nullptr;
    CHECK(biu_enum_new(&f.ctx, NULL, (biu_ptr)f.state->emptyTuple) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_enum_new(&f.ctx, (biu_ptr)name, NULL) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("Enum.JitNestedInDef", "[enum]")
{
    // 嵌套在 def 体内的 enum：落**栈帧**（biu_var_def），函数可正常调用
    EnumFixture f;
    biu_object *mod = f.jitRun(
        "def host() -> Any:\n"
        "    enum Inner:\n"
        "        A\n"
        "        B\n"
        "    pass\n",
        "nested");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr host = f.moduleVarValue(mod, "host");
    REQUIRE(host != nullptr);

    f.ctx.exception = nullptr;
    CHECK(f.call(host) == nullptr); // 返回 None
    CHECK(f.ctx.exception == nullptr);  // 帧槽规划正确（否则 biu_var_def 会因越界置错）
}

TEST_CASE("Enum.ConstWriteRejected", "[enum]")
{
    // enum 名是 **const** 变量：赋值 → 编译期报错（assign.md §3.1 既有通路）。
    // 该检查在 generateIR（irGenerateAssign），故必须走到 MLIR 生成才报错。
    auto ctx = std::make_unique<CompileContext>(
        TokenStream(Tokenizer("enum.biu", makeStream("enum Color:\n    Red\nColor = 1\n"), false)));
    auto root = ctx->parseTopLevel();
    REQUIRE(root.has_value());
    ctx->semanticCheck(*root);
    ctx->resolveImportBindings({});
    const AST finalAst = ctx->runTransforms(*root);

    bool threw = false;
    std::string message;
    try
    {
        auto module = generateIR(mlirContext(), finalAst, u8"enum_demo.constwrite");
        (void)module;
    }
    catch (const std::runtime_error &e)
    {
        threw = true;
        message = e.what();
    }
    CHECK(threw);
    CHECK(message.find("const") != std::string::npos);
}
