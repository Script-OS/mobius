// 单元测试：类定义特性的**执行级**验证（docs/grammar/class.md）
//
// 与本目录的 class_test.cpp 互补：
//   class_test.cpp      —— 编译期 / MLIR 产物级断言（tag `[class]`）
//   class_runtime_test  —— **真的跑起来**：C 层原语行为 + JIT 端到端（tag `[class-runtime]`）
//
// 覆盖：
//   1. `biu_class_new` 的对象形状（type / extendType / 容量 / body[0..7]）与全部错误路径
//   2. `biu_member_def` 的两条定位路径（实例 → 成员序数槽；class 对象 → 8 + 序数槽）
//   3. **运行期 const 只读**：成员定义期打 FIELD_TAG_CONST → 用户 biu_set 被拒
//   4. **`builtin.classmethod` 是对象不是函数**：符号量 + 不可实例化/不可调用
//   5. JIT 端到端：实例成员预填充、无 __init__、mixin（成员合并 / 后根序 / 同名覆盖 / 菱形去重）、
//      类方法落点、嵌套类型、const 写被拒
//
// 夹具说明：`ClassRuntimeFixture` 复刻 test/enum_test.cpp 的 EnumFixture（同一套
// createGCState → biu_runtime_ctx_init → builtin 模块 init → JIT 符号表 → registerSymbols
// 通路），并**额外补齐**该特性新增的两个运行期原语（biu_class_new / biu_member_def）
// 以及 biu_interface_new（嵌套 interface 用例需要）。为不触碰既有测试文件，此处自带一份。
//
// 已知限制（不在本文件断言）：
//   * **bound-method 调用语义**：实例方法的函数对象在填充时已挂上 self（`body[0]` = 实例，
//     §6），但 `p.method()` 仍**不**把实例作为隐式实参传给方法体——调用约定未改。
//     因此只断言「self 槽指向正确实例」与「biu_call 能调用它」。
//   * **类成员部分（body[7]）不随 mixin 继承**：类方法 / 嵌套 enum / interface / class 只属于
//     声明它的类（本轮只合并实例成员索引表 body[3]）。

#include <catch2/catch_all.hpp>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../src/biuc/class.hpp"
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
#include "../src/biu_rt/layout.h" // BIU_FUNC_OBJ_SELF_FIELD（方法函数对象 self 槽）
#include "../src/biu_rt/op_enum.h"
#include "../src/biu_rt/ops.h"
#include "../src/biu_rt/type_sys.h"

extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    using namespace biuc;

    // BIU_FN 桩：C 层用例只需要一个可包装成 biu_native 的函数指针（从不真正被调用）
    biu_ptr crtNoopFn(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        (void)callee;
        (void)args;
        return nullptr;
    }

    // BIU_FN 桩：原样返回第 0 个实参（super 用例观察实参转发与返回值）
    biu_ptr crtEchoArg(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)ctx;
        (void)callee;
        if (args == nullptr || ((biu_object *)args)->head.type != GC_TYPE_TUPLE)
            return nullptr;
        biu_tuple *t = (biu_tuple *)args;
        return t->size > 0 ? t->value[0] : nullptr;
    }

    // ------------------------------------------------------------------
    // 1. 编译 / MLIR 辅助
    // ------------------------------------------------------------------

    AST compileText(const std::string &text)
    {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("class_runtime.biu", makeStream(text), false)));
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        ctx->resolveImportBindings({});
        return ctx->runTransforms(*ast);
    }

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

    // ------------------------------------------------------------------
    // 2. 运行时 / JIT 夹具
    // ------------------------------------------------------------------

    biu_bytes *mkBytes(GCState *state, const char *text)
    {
        const size_t len = std::strlen(text);
        biu_bytes *b = createGCBytes(state, /*pin=*/true, len);
        std::memcpy(b->value, text, len);
        return b;
    }

    struct ClassRuntimeFixture
    {
        GCState *state;
        biu_tuple *bottom; // 虚拟栈帧（biu_frame_create 的返回值）
        runtime_ctx ctx;
        biu_object *builtinMod;
        std::unique_ptr<mlir::ExecutionEngine> engine; // 必须活到用例结束（机器码归它所有）

        ClassRuntimeFixture() : state(createGCState())
        {
            bottom = biu_frame_create(state, /*pin=*/true, 8);
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = bottom;

            // builtin 模块：类对象 / Symbol / classmethod 等锚点都从这里取
            biu_object *mod = createGCObject(state, /*pin=*/true, nullptr, nullptr, 2);
            REQUIRE(mod != nullptr);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD,
                             (biu_ptr)mkBytes(state, "builtin"), FIELD_TAG_COMMON);
            biu_ptr r = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            REQUIRE(r == (biu_ptr)mod);
            REQUIRE(ctx.exception == nullptr);
            builtinMod = mod;
        }
        ~ClassRuntimeFixture() { releaseGCState(state); }

        // 成员索引表（stride = 2：名 + 约束；约束可 NULL）
        biu_tuple *mkMemberIndex(const std::vector<std::pair<const char *, biu_ptr>> &members)
        {
            biu_tuple *idx = createGCTuple(state, /*pin=*/true,
                                           members.size() * BIU_MEMBER_INDEX_STRIDE);
            for (size_t i = 0; i < members.size(); ++i)
            {
                idx->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
                    (biu_ptr)mkBytes(state, members[i].first);
                idx->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] =
                    members[i].second;
            }
            return idx;
        }

        // 造一个 class 对象（正常路径的最小封装）
        biu_object *mkClass(const char *name,
                            const std::vector<std::pair<const char *, biu_ptr>> &instanceMembers,
                            const std::vector<std::pair<const char *, biu_ptr>> &classMembers = {})
        {
            biu_ptr clsIndex = (biu_ptr)mkMemberIndex(instanceMembers);
            biu_ptr cmi = nullptr;
            if (!classMembers.empty())
                cmi = (biu_ptr)mkMemberIndex(classMembers);
            biu_ptr r = biu_class_new(&ctx, (biu_ptr)mkBytes(state, name), nullptr, nullptr,
                                      clsIndex, nullptr, nullptr, nullptr, cmi);
            REQUIRE(r != nullptr);
            REQUIRE(ctx.exception == nullptr);
            return (biu_object *)r;
        }

        // 实例化（biu_new 直调）
        biu_object *instantiate(biu_object *cls)
        {
            biu_ptr inst = biu_new(&ctx, (biu_ptr)cls, (biu_ptr)state->emptyTuple, nullptr);
            return (biu_object *)inst;
        }

        // 整数取值断言：直接读 builtin.Int 的 $impl 载荷（小值：|size| <= 1），
        // 不经运行期比较协议 —— 避免把「比较协议是否可用」混进类特性的断言里。
        bool intEquals(biu_ptr value, int64_t expected)
        {
            if (value == nullptr)
                return false;
            const biu_int_impl *impl = biu_int_impl_of(&ctx, value);
            if (impl == nullptr)
            {
                ctx.exception = nullptr; // 非 Int 实例：断言失败，但不污染后续检查
                return false;
            }
            if (expected == 0)
                return impl->size == 0;
            if (impl->size != 1)
                return false;
            return (int64_t)impl->limbs[0] == expected;
        }

        // 模块对象壳（走 JIT 的模块）
        biu_object *makeModuleShell(const std::string &name)
        {
            biu_object *mod = createGCObject(state, /*pin=*/true, nullptr, nullptr, 2);
            REQUIRE(mod != nullptr);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD,
                             (biu_ptr)mkBytes(state, name.c_str()), FIELD_TAG_COMMON);
            biu_tuple *closure = createGCTuple(state, /*pin=*/true, 1); // 只有父槽
            object_set_field(mod, BIU_MODULE_VARS_FIELD, (biu_ptr)closure, FIELD_TAG_COMMON);
            return mod;
        }

        // 模块 closure 里按名取变量的**裸值**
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

        // 模块 closure 里按名取变量描述符（检查 const 标记）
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

        // 统计 cls 成员索引表（body[3]）里名为 name 的项数 —— 用于验证「不出现同名字段」
        size_t countMemberName(const biu_object *cls, const char *name)
        {
            biu_ptr idxPtr = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
            if (idxPtr == nullptr || ((biu_object *)idxPtr)->head.type != GC_TYPE_TUPLE)
                return 0;
            biu_tuple *idx = (biu_tuple *)idxPtr;
            const size_t len = std::strlen(name);
            size_t count = 0;
            for (size_t i = 0; i + 1 < idx->size; i += BIU_MEMBER_INDEX_STRIDE)
            {
                biu_ptr n = biu_slot_ptr(idx->value[i + BIU_MEMBER_INDEX_NAME_OFF]);
                if (n == nullptr || ((biu_object *)n)->head.type != GC_TYPE_BYTES)
                    continue;
                biu_bytes *b = (biu_bytes *)n;
                if (b->size == len && std::memcmp(b->value, name, len) == 0)
                    ++count;
            }
            return count;
        }

        // 成员索引表里第 pos 项的名字（按内容比对用；越界 → nullptr）
        const biu_bytes *memberNameAt(const biu_object *cls, size_t pos)
        {
            biu_ptr idxPtr = biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
            if (idxPtr == nullptr || ((biu_object *)idxPtr)->head.type != GC_TYPE_TUPLE)
                return nullptr;
            biu_tuple *idx = (biu_tuple *)idxPtr;
            const size_t off = pos * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF;
            if (off >= idx->size)
                return nullptr;
            biu_ptr n = biu_slot_ptr(idx->value[off]);
            if (n == nullptr || ((biu_object *)n)->head.type != GC_TYPE_BYTES)
                return nullptr;
            return (const biu_bytes *)n;
        }

        // 实例的类对象（实例的 type 即其 class）
        biu_object *classOfInstance(biu_ptr instPtr)
        {
            return (biu_object *)((biu_object *)instPtr)->type;
        }

        // 编译 + JIT + 执行 init 入口；返回模块对象
        biu_object *jitRun(const std::string &text, const std::string &name)
        {
            AST finalAst = compileText(text);
            auto module = generateIR(mlirContext(), finalAst,
                                     std::u8string(name.begin(), name.end()));
            REQUIRE(module);
            engine = makeEngine(module.release());
            REQUIRE(engine != nullptr);

            const std::string symbol = "biu_module$init$" + name;
            auto addr = engine->lookup(symbol);
            REQUIRE(static_cast<bool>(addr));
            auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());

            biu_object *mod = makeModuleShell(name);
            biu_ptr returned = fn(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            CHECK(returned == (biu_ptr)mod);
            return mod;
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
                {"biu_callee_self", reinterpret_cast<void *>(&biu_callee_self)},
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
                // ---- 本特性新增的原语（docs/grammar/class.md §4 / §6）----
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

    // ------------------------------------------------------------------
    // 3. C 层原语
    // ------------------------------------------------------------------

    TEST_CASE("ClassRuntime.ClassNewShape", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_tuple *clsIndex = f.mkMemberIndex({{"__init__", nullptr}, {"x", nullptr}});
        biu_tuple *cmi = f.mkMemberIndex({{"m", nullptr}});

        biu_object *closure = (biu_object *)f.state->emptyTuple; // 任意非空指针即可
        biu_ptr r = biu_class_new(&f.ctx, (biu_ptr)mkBytes(f.state, "C"), (biu_ptr)closure,
                                  nullptr, (biu_ptr)clsIndex, nullptr, nullptr, nullptr,
                                  (biu_ptr)cmi);
        REQUIRE(r != nullptr);
        CHECK(f.ctx.exception == nullptr);

        biu_object *cls = (biu_object *)r;
        // type → builtin.Class（class 对象的元类型）
        CHECK((biu_ptr)cls->type == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_CLASS));
        CHECK(cls->extendType == BIU_CLASS_EXTEND_TYPE);
        // 容量 = 核心 8 槽 + 1 个类成员
        CHECK(cls->size == BIU_CLASS_MEMBERS_BASE + 1);
        // body[0..7] 逐槽（名字是新建的 bytes，按内容比对）
        {
            biu_bytes *n = (biu_bytes *)biu_slot_ptr(cls->body[BIU_CLASS_NAME_FIELD]);
            REQUIRE(n != nullptr);
            CHECK(n->size == 1);
            CHECK(std::memcmp(n->value, "C", 1) == 0);
        }
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_CLOSURE_FIELD]) == (biu_ptr)closure);
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_SPEC_DESC_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]) == (biu_ptr)clsIndex);
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_MIXINS_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_AST_FIELD]) == nullptr); // 无预填充函数
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_OP_TABLE_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_CLASS_MEMBER_INDEX_FIELD]) == (biu_ptr)cmi);

        // 它是 class：biu_class_of 返回自身
        CHECK(biu_class_of((biu_ptr)cls) == cls);
    }

    TEST_CASE("ClassRuntime.ClassNewRejects", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_ptr goodIndex = (biu_ptr)f.mkMemberIndex({{"__init__", nullptr}});
        biu_ptr name = (biu_ptr)mkBytes(f.state, "C");

        // 空名（size == 0 的 biu_bytes）
        biu_ptr emptyName = (biu_ptr)createGCBytes(f.state, /*pin=*/true, 0);
        CHECK(biu_class_new(&f.ctx, emptyName, nullptr, nullptr, goodIndex, nullptr, nullptr,
                            nullptr, nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 名不是 biu_bytes
        CHECK(biu_class_new(&f.ctx, (biu_ptr)f.state->emptyTuple, nullptr, nullptr, goodIndex,
                            nullptr, nullptr, nullptr, nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 成员索引表缺失
        CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                            nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 成员索引表非 tuple（用 biu_bytes 顶替）
        CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, (biu_ptr)mkBytes(f.state, "idx"),
                            nullptr, nullptr, nullptr, nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 注意：**空元组是合法的空成员索引表**（长度 0 是偶数）—— 原语不拒绝它；
        // 生成端总是至少放入 `__init__`，故这里只记录该行为，不当作错误路径。
        {
            f.ctx.exception = nullptr;
            biu_tuple *empty = createGCTuple(f.state, /*pin=*/true, 0);
            CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, (biu_ptr)empty, nullptr, nullptr,
                                nullptr, nullptr) != nullptr);
            CHECK(f.ctx.exception == nullptr);
        }

        // 成员索引表奇数长
        biu_tuple *odd = createGCTuple(f.state, /*pin=*/true, 1);
        odd->value[0] = (biu_ptr)mkBytes(f.state, "x");
        CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, (biu_ptr)odd, nullptr, nullptr,
                            nullptr, nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 类成员索引表奇数长
        CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, goodIndex, nullptr, nullptr, nullptr,
                            (biu_ptr)odd) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // mixins 非 tuple
        CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, goodIndex, (biu_ptr)mkBytes(f.state, "m"),
                            nullptr, nullptr, nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // prefill 非对象（bytes）
        CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, goodIndex, nullptr,
                            (biu_ptr)mkBytes(f.state, "p"), nullptr, nullptr) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 正常路径仍可用（确认上面的失败不是环境问题）；先清掉前面残留的错误
        f.ctx.exception = nullptr;
        CHECK(biu_class_new(&f.ctx, name, nullptr, nullptr, goodIndex, nullptr, nullptr, nullptr,
                            nullptr) != nullptr);
        CHECK(f.ctx.exception == nullptr);
    }

    TEST_CASE("ClassRuntime.MemberDefLocates", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        // 成员索引表：__init__ / x / y；类成员索引表：m
        biu_object *cls = f.mkClass("C", {{"__init__", nullptr}, {"x", nullptr}, {"y", nullptr}},
                                    {{"m", nullptr}});
        biu_object *inst = f.instantiate(cls);
        REQUIRE(inst != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        CHECK(inst->size == 3); // 实例容量 = 成员索引表长度

        // 实例：按成员序数定位（x = 1、y = 2）
        biu_ptr one = biu_int_from_i64(&f.ctx, 1);
        REQUIRE(biu_member_def(&f.ctx, (biu_ptr)inst, (biu_ptr)mkBytes(f.state, "x"), one, false));
        CHECK(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(inst->body[1]) == one);

        biu_ptr two = biu_int_from_i64(&f.ctx, 2);
        REQUIRE(biu_member_def(&f.ctx, (biu_ptr)inst, (biu_ptr)mkBytes(f.state, "y"), two, true));
        CHECK(biu_slot_ptr(inst->body[2]) == two);

        // 未知成员名 → 失败
        CHECK(!biu_member_def(&f.ctx, (biu_ptr)inst, (biu_ptr)mkBytes(f.state, "nope"), one, false));
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;

        // class 对象：按 8 + 序数定位（m = 8）
        biu_ptr fnish = biu_int_from_i64(&f.ctx, 7);
        REQUIRE(biu_member_def(&f.ctx, (biu_ptr)cls, (biu_ptr)mkBytes(f.state, "m"), fnish, true));
        CHECK(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(cls->body[BIU_CLASS_MEMBERS_BASE]) == fnish);

        // 非实例 / 非 class 的内部类型对象（enum 对象）→ 拒绝
        biu_tuple *names = createGCTuple(f.state, /*pin=*/true, 1);
        names->value[0] = (biu_ptr)mkBytes(f.state, "A");
        biu_ptr enumObj = biu_enum_new(&f.ctx, (biu_ptr)mkBytes(f.state, "E"), (biu_ptr)names);
        REQUIRE(enumObj != nullptr);
        CHECK(!biu_member_def(&f.ctx, enumObj, (biu_ptr)mkBytes(f.state, "x"), one, false));
        CHECK(f.ctx.exception != nullptr);
    }

    TEST_CASE("ClassRuntime.ConstMemberReadOnly", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *cls = f.mkClass("C", {{"__init__", nullptr}, {"ro", nullptr}, {"rw", nullptr}});
        biu_object *inst = f.instantiate(cls);
        REQUIRE(inst != nullptr);

        biu_ptr one = biu_int_from_i64(&f.ctx, 1);
        biu_ptr nine = biu_int_from_i64(&f.ctx, 9);

        // const 成员：定义期打 FIELD_TAG_CONST
        REQUIRE(biu_member_def(&f.ctx, (biu_ptr)inst, (biu_ptr)mkBytes(f.state, "ro"), one, true));
        CHECK(f.ctx.exception == nullptr);
        // 用户写入被拒（运行期 const 只读的唯一证据）
        biu_set(&f.ctx, (biu_ptr)inst, mkBytes(f.state, "ro"), nine);
        CHECK(f.ctx.exception != nullptr);
        CHECK(biu_slot_ptr(inst->body[1]) == one); // 值未变
        f.ctx.exception = nullptr;

        // 同一 CONST 槽再次定义也被拒
        CHECK(!biu_member_def(&f.ctx, (biu_ptr)inst, (biu_ptr)mkBytes(f.state, "ro"), nine, true));
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;

        // 可写成员：定义后仍能被 biu_set 改写
        REQUIRE(biu_member_def(&f.ctx, (biu_ptr)inst, (biu_ptr)mkBytes(f.state, "rw"), one, false));
        CHECK(f.ctx.exception == nullptr);
        biu_set(&f.ctx, (biu_ptr)inst, mkBytes(f.state, "rw"), nine);
        CHECK(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(inst->body[2]) == nine);
    }

    TEST_CASE("ClassRuntime.ClassNewMergesMixins", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        // 基类：__init__ / a / s（s 带约束标记 11）
        biu_ptr baseS = biu_int_from_i64(&f.ctx, 11);
        biu_object *base = f.mkClass("Base", {{"__init__", nullptr}, {"a", nullptr}, {"s", baseS}});
        // 派生类自身：__init__ / s（同名，约束标记 22）/ b
        biu_ptr ownS = biu_int_from_i64(&f.ctx, 22);
        biu_ptr own = (biu_ptr)f.mkMemberIndex({{"__init__", nullptr}, {"s", ownS}, {"b", nullptr}});

        biu_tuple *mixins = createGCTuple(f.state, /*pin=*/true, 1);
        mixins->value[0] = (biu_ptr)base;
        biu_ptr r = biu_class_new(&f.ctx, (biu_ptr)mkBytes(f.state, "D"), nullptr, nullptr, own,
                                  (biu_ptr)mixins, nullptr, nullptr, nullptr);
        REQUIRE(r != nullptr);
        REQUIRE(f.ctx.exception == nullptr);

        biu_object *cls = (biu_object *)r;
        // 合并 = 基类(__init__, a, s) + 自身(__init__, s, b)，按名去重 → __init__ / a / s / b
        biu_tuple *idx = (biu_tuple *)biu_slot_ptr(cls->body[BIU_CLASS_MEMBER_INDEX_FIELD]);
        REQUIRE(idx != nullptr);
        CHECK(idx->size == 4 * BIU_MEMBER_INDEX_STRIDE);
        // 顺序 = 后根序：基类项在前，自身新增项在后；同名只有一项
        for (size_t i = 0; i < 4; ++i)
            CHECK(f.countMemberName(cls, i == 0 ? "__init__" : (i == 1 ? "a" : (i == 2 ? "s" : "b"))) == 1);
        {
            const biu_bytes *n1 = f.memberNameAt(cls, 1);
            REQUIRE(n1 != nullptr);
            CHECK(n1->size == 1);
            CHECK(std::memcmp(n1->value, "a", 1) == 0);
            const biu_bytes *n3 = f.memberNameAt(cls, 3);
            REQUIRE(n3 != nullptr);
            CHECK(std::memcmp(n3->value, "b", 1) == 0);
        }
        // 同名项的**约束信息**由后增加者（自身）覆盖
        CHECK(biu_slot_ptr(idx->value[2 * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF]) == ownS);

        // 实例容量 = 合并表长度
        biu_object *inst = f.instantiate(cls);
        REQUIRE(inst != nullptr);
        CHECK(inst->size == 4);

        // 无 mixin：body[3] 与传入表**指针同一**（既有行为逐字不变）
        biu_ptr soloIdx = (biu_ptr)f.mkMemberIndex({{"__init__", nullptr}, {"z", nullptr}});
        biu_ptr solo = biu_class_new(&f.ctx, (biu_ptr)mkBytes(f.state, "S"), nullptr, nullptr,
                                     soloIdx, nullptr, nullptr, nullptr, nullptr);
        REQUIRE(solo != nullptr);
        CHECK(biu_slot_ptr(((biu_object *)solo)->body[BIU_CLASS_MEMBER_INDEX_FIELD]) == soloIdx);
    }

    TEST_CASE("ClassRuntime.ClassmethodIsObjectNotFunc", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        // builtin.classmethod 是 builtin 导出的**符号量对象**，不是函数
        biu_ptr marker = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_CLASSMETHOD);
        REQUIRE(marker != nullptr);

        biu_object *obj = (biu_object *)marker;
        CHECK(obj->extendType == BIU_SYMBOL_EXTEND_TYPE);
        CHECK((biu_ptr)obj->type == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_SYMBOL));
        // 不可当构造器调用：biu_class_of 为 NULL
        CHECK(biu_class_of(marker) == nullptr);

        // 对照：builtin.Int 是 class（可实例化）
        CHECK(biu_class_of(biu_builtin_var_at(&f.ctx, BIU_BUILTIN_INT)) != nullptr);
    }

    // ------------------------------------------------------------------
    // 4. JIT 端到端
    // ------------------------------------------------------------------

    TEST_CASE("ClassRuntime.JitGenericClassTypeParams", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        f.jitRun(R"BIU(
class Box{T: Any = Int}:
    let value: T
    def __init__(v: T) -> Any:
        self.value = v
    def get() -> T:
        return self.value
    def kind() -> Any:
        return T
    def nested_kind() -> Any:
        def inner() -> Any:
            return T
        return inner()
    @classmethod
    def echo(v: T) -> T:
        return v
    @classmethod
    def class_kind() -> Any:
        return T
let b: Any = Box{}(1)
let c: Any = Box{Int}(2)
if b.value == 1 and b.get() == 1 and b.kind() is Int and b.nested_kind() is Int:
    pass
else:
    raise 1
if c.value == 2 and Box{Int}.echo(5) == 5 and Box{Int}.class_kind() is Int:
    pass
else:
    raise 2
pass
)BIU",
                "crt_generic_scope");
        CHECK(f.ctx.exception == nullptr);
    }

    TEST_CASE("ClassRuntime.JitGenericInterfaceAndOperator", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        f.jitRun(R"BIU(
interface I:
    const v: Int
class C:
    let v: Int = 1
class Box{T: Any}:
    let item: T
    def __init__(v: T) -> Any:
        self.item = v
    def get() -> T:
        return self.item
    def set(v: T) -> Any:
        self.item = v
    @op(Operator.Add)
    def add(o: Self, other: Self) -> Self:
        return Box{T}(o.item)
let b: Any = Box{I}(C())
if b.item.v == 1 and b.get().v == 1:
    pass
else:
    raise 1
try:
    b.get().v = 2
except:
    pass
if b.get().v == 1:
    pass
else:
    raise 2
b.set(C())
def reject_set() -> Any:
    try:
        b.set(3)
    except Any:
        return True
    return False
if reject_set():
    pass
else:
    raise 3
let s: Any = b + Box{I}(C())
if s.item.v == 1:
    pass
else:
    raise 4
pass
)BIU",
                "crt_generic_iface_op");
        CHECK(f.ctx.exception == nullptr);
    }

    TEST_CASE("ClassRuntime.JitInstanceMembers", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Int = 1\n"
            "    const y: Int = 2\n"
            "let p: Any = C()\n",
            "crt_members");
        REQUIRE(f.ctx.exception == nullptr);

        // 类名绑为模块级 const 变量
        biu_ptr cls = f.moduleVarValue(mod, "C");
        REQUIRE(cls != nullptr);
        CHECK(biu_class_of(cls) != nullptr);

        // 实例化成功，且 type 指向该类
        biu_ptr instPtr = f.moduleVarValue(mod, "p");
        REQUIRE(instPtr != nullptr);
        CHECK(((biu_object *)instPtr)->type == (biu_ptr)cls);

        // **成员预填充真的执行了**：成员值就是初值
        biu_ptr x = biu_get(&f.ctx, instPtr, mkBytes(f.state, "x"));
        REQUIRE(x != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        CHECK(f.intEquals(x, 1));

        biu_ptr y = biu_get(&f.ctx, instPtr, mkBytes(f.state, "y"));
        REQUIRE(y != nullptr);
        CHECK(f.intEquals(y, 2));
    }

    TEST_CASE("ClassRuntime.JitLateModuleBinding", "[class-runtime]")
    {
        // class 在模块变量 base 之前定义：class metadata/prefill closure 必须持有稳定模块
        // 环境，实例化时的字段预填充和方法调用才能读到后置的 base。
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Any = base\n"
            "    def get() -> Any:\n"
            "        return base\n"
            "let base: Any = 42\n"
            "let p: Any = C()\n"
            "let r: Any = p.get()\n",
            "crt_late_module");
        REQUIRE(f.ctx.exception == nullptr);

        biu_ptr p = f.moduleVarValue(mod, "p");
        REQUIRE(p != nullptr);
        biu_ptr x = biu_get(&f.ctx, p, mkBytes(f.state, "x"));
        REQUIRE(x != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        CHECK(f.intEquals(x, 42));

        biu_ptr r = f.moduleVarValue(mod, "r");
        REQUIRE(r != nullptr);
        CHECK(f.intEquals(r, 42));
    }

    TEST_CASE("ClassRuntime.JitNoInit", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let only: Int = 5\n"
            "let p: Any = C()\n",
            "crt_noinit");
        // 未定义 __init__ 也能实例化（成员索引表第 0 项留空 → biu_new 跳过）
        CHECK(f.ctx.exception == nullptr);
        biu_ptr instPtr = f.moduleVarValue(mod, "p");
        REQUIRE(instPtr != nullptr);
        biu_ptr only = biu_get(&f.ctx, instPtr, mkBytes(f.state, "only"));
        REQUIRE(only != nullptr);
        CHECK(f.intEquals(only, 5));
    }

    TEST_CASE("ClassRuntime.JitMixinPrefill", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class Base:\n"
            "    let a: Int = 1\n"
            "class D:\n"
            "    mixin(Base)\n"
            "    let b: Int = 2\n"
            "let d: Any = D()\n",
            "crt_mixin");
        biu_ptr dPtr = f.moduleVarValue(mod, "d");
        REQUIRE(dPtr != nullptr);
        // 派生类自己的成员
        biu_ptr b = biu_get(&f.ctx, dPtr, mkBytes(f.state, "b"));
        REQUIRE(b != nullptr);
        CHECK(f.intEquals(b, 2));
        // **基类成员已合并**（docs/grammar/class.md §3）：实例上可取到，且预填充真的写了值
        biu_ptr a = biu_get(&f.ctx, dPtr, mkBytes(f.state, "a"));
        REQUIRE(a != nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(f.intEquals(a, 1));
        CHECK(f.countMemberName(f.classOfInstance(dPtr), "a") == 1);
    }

    TEST_CASE("ClassRuntime.MixinNameOverride", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class Base:\n"
            "    let x: Int = 1\n"
            "class D:\n"
            "    mixin(Base)\n"
            "    let x: Int = 2\n"
            "let d: Any = D()\n",
            "crt_override");
        biu_ptr dPtr = f.moduleVarValue(mod, "d");
        REQUIRE(dPtr != nullptr);
        // 后增加的字段信息覆盖原有的：值是派生类的 2（不是基类的 1）
        biu_ptr x = biu_get(&f.ctx, dPtr, mkBytes(f.state, "x"));
        REQUIRE(x != nullptr);
        CHECK(f.intEquals(x, 2));
        // 且不出现多个同名字段
        CHECK(f.countMemberName(f.classOfInstance(dPtr), "x") == 1);
    }

    TEST_CASE("ClassRuntime.MixinPostOrder", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class A:\n"
            "    let a: Int = 1\n"
            "class B:\n"
            "    mixin(A)\n"
            "    let b: Int = 2\n"
            "class D:\n"
            "    mixin(B)\n"
            "    let d: Int = 3\n"
            "let obj: Any = D()\n",
            "crt_postorder");
        biu_ptr ptr = f.moduleVarValue(mod, "obj");
        REQUIRE(ptr != nullptr);
        // 后根序递归：间接基类 A 的预填充也必须执行过（否则 a 无值）
        biu_ptr a = biu_get(&f.ctx, ptr, mkBytes(f.state, "a"));
        REQUIRE(a != nullptr);
        CHECK(f.intEquals(a, 1));
        biu_ptr b = biu_get(&f.ctx, ptr, mkBytes(f.state, "b"));
        REQUIRE(b != nullptr);
        CHECK(f.intEquals(b, 2));
        biu_ptr d = biu_get(&f.ctx, ptr, mkBytes(f.state, "d"));
        REQUIRE(d != nullptr);
        CHECK(f.intEquals(d, 3));
        CHECK(f.ctx.exception == nullptr);
    }

    TEST_CASE("ClassRuntime.MixinDiamondOnce", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        // 菱形：X 是 A、B 的共同基类；A 覆盖了 X 的 n
        biu_object *mod = f.jitRun(
            "class X:\n"
            "    let n: Int = 1\n"
            "class A:\n"
            "    mixin(X)\n"
            "    let n: Int = 2\n"
            "class B:\n"
            "    mixin(X)\n"
            "class D:\n"
            "    mixin(A, B)\n"
            "let d: Any = D()\n",
            "crt_diamond");
        biu_ptr dPtr = f.moduleVarValue(mod, "d");
        REQUIRE(dPtr != nullptr);
        // X 的预填充只跑一次（visited 去重）。若跑两次，第二次会把 A 覆盖的 n 盖回 1。
        biu_ptr n = biu_get(&f.ctx, dPtr, mkBytes(f.state, "n"));
        REQUIRE(n != nullptr);
        CHECK(f.intEquals(n, 2));
        // 共同基类的字段只有一份
        CHECK(f.countMemberName(f.classOfInstance(dPtr), "n") == 1);
        CHECK(f.ctx.exception == nullptr);
    }

    TEST_CASE("ClassRuntime.MixinManyBasesGrow", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        // 10 个基类 > visited 初值容量 8 ⇒ 覆盖 GC 元组的**扩容路径**
        std::string src;
        for (int i = 0; i < 10; ++i)
            src += "class B" + std::to_string(i) + ":\n    let f" + std::to_string(i) +
                   ": Int = " + std::to_string(i) + "\n";
        src += "class D:\n    mixin(B0, B1, B2, B3, B4, B5, B6, B7, B8, B9)\nlet obj: Any = D()\n";

        biu_object *mod = f.jitRun(src, "crt_manybases");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr ptr = f.moduleVarValue(mod, "obj");
        REQUIRE(ptr != nullptr);

        // 每个基类的预填充都执行过（扩容后不丢项、不重复执行）
        for (int i = 0; i < 10; ++i)
        {
            const std::string field = "f" + std::to_string(i);
            INFO("field " << field);
            biu_ptr v = biu_get(&f.ctx, ptr, mkBytes(f.state, field.c_str()));
            REQUIRE(v != nullptr);
            CHECK(f.intEquals(v, i));
        }

        // 每类的 __init__ 名在合并表中只留一项；各字段也各只有一项
        biu_object *cls = f.classOfInstance(ptr);
        CHECK(f.countMemberName(cls, "__init__") == 1);
        for (int i = 0; i < 10; ++i)
        {
            const std::string field = "f" + std::to_string(i);
            CHECK(f.countMemberName(cls, field.c_str()) == 1);
        }
        CHECK(f.ctx.exception == nullptr);
    }

    // ---- §6 方法函数对象的 self 绑定（docs/grammar/class.md §6）----

    TEST_CASE("ClassRuntime.MethodSelfBound", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    def m() -> Any:\n"
            "        return 1\n"
            "let p: Any = C()\n",
            "crt_self_bound");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr pPtr = f.moduleVarValue(mod, "p");
        REQUIRE(pPtr != nullptr);
        biu_ptr m = biu_get(&f.ctx, pPtr, mkBytes(f.state, "m"));
        REQUIRE(m != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *mObj = (biu_object *)m;
        REQUIRE(mObj->head.type == GC_TYPE_OBJECT);
        REQUIRE(mObj->size >= BIU_FUNC_OBJ_SIZE);
        // 填充阶段已把 self 挂到**这个实例**上；Self 上下文保持 NULL（从实例推导）
        CHECK(biu_slot_ptr(mObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == pPtr);
        CHECK(biu_slot_ptr(mObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);
    }

    TEST_CASE("ClassRuntime.JitSelfReceiver", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Int = 1\n"
            "    def __init__() -> Any:\n"
            "        self.x = 9\n"
            "    def get() -> Int:\n"
            "        return self.x\n"
            "    def me() -> Any:\n"
            "        return self\n"
            "let p: Any = C()\n"
            "let v: Any = p.get()\n"
            "let q: Any = p.me()\n",
            "crt_self_receiver");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr pPtr = f.moduleVarValue(mod, "p");
        biu_ptr v = f.moduleVarValue(mod, "v");
        biu_ptr q = f.moduleVarValue(mod, "q");
        REQUIRE(pPtr != nullptr);
        REQUIRE(v != nullptr);
        CHECK(f.intEquals(v, 9));
        CHECK(q == pPtr);
    }

    TEST_CASE("ClassRuntime.JitBodyPass", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class Empty:\n"
            "    pass\n"
            "class C:\n"
            "    pass\n"
            "    let x: Int = 1\n"
            "    pass\n"
            "    def get() -> Int:\n"
            "        return self.x\n"
            "let e: Any = Empty()\n"
            "let c: Any = C()\n"
            "let v: Any = c.get()\n",
            "crt_body_pass");
        REQUIRE(f.ctx.exception == nullptr);
        CHECK(f.moduleVarValue(mod, "e") != nullptr);
        CHECK(f.moduleVarValue(mod, "c") != nullptr);
        CHECK(f.intEquals(f.moduleVarValue(mod, "v"), 1));
    }

    TEST_CASE("ClassRuntime.ClassMethodHasNoSelf", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Int = 1\n"
            "    @classmethod\n"
            "    def m() -> Any:\n"
            "        return 1\n"
            "let p: Any = C()\n",
            "crt_self_classmethod");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr cls = f.moduleVarValue(mod, "C");
        REQUIRE(cls != nullptr);
        biu_ptr m = biu_get(&f.ctx, cls, mkBytes(f.state, "m"));
        REQUIRE(m != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *mObj = (biu_object *)m;
        REQUIRE(mObj->head.type == GC_TYPE_OBJECT);
        REQUIRE(mObj->size >= BIU_FUNC_OBJ_SIZE);
        // 类方法没有实例可绑 → self 保持 NULL；Self 上下文槽 = 所属 class
        CHECK(biu_slot_ptr(mObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(mObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == cls);
    }

    TEST_CASE("ClassRuntime.ValueMemberHasNoSelf", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "def g() -> Any:\n"
            "    return 7\n"
            "class C:\n"
            "    let f: Any = g\n"
            "let p: Any = C()\n",
            "crt_self_value");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr pPtr = f.moduleVarValue(mod, "p");
        REQUIRE(pPtr != nullptr);
        biu_ptr fv = biu_get(&f.ctx, pPtr, mkBytes(f.state, "f"));
        REQUIRE(fv != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *fObj = (biu_object *)fv;
        REQUIRE(fObj->head.type == GC_TYPE_OBJECT);
        REQUIRE(fObj->size >= BIU_FUNC_OBJ_SIZE);
        // 函数**值**成员不是方法：两槽均保持 NULL（未被污染成方法）
        CHECK(biu_slot_ptr(fObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(fObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);
    }

    TEST_CASE("ClassRuntime.DecoratedMethodSelfBound", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "def deco(fn: Any) -> Any:\n"
            "    return fn\n"
            "class C:\n"
            "    @deco\n"
            "    def m() -> Any:\n"
            "        return 1\n"
            "let p: Any = C()\n",
            "crt_self_decorated");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr pPtr = f.moduleVarValue(mod, "p");
        REQUIRE(pPtr != nullptr);
        biu_ptr m = biu_get(&f.ctx, pPtr, mkBytes(f.state, "m"));
        REQUIRE(m != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *mObj = (biu_object *)m;
        REQUIRE(mObj->head.type == GC_TYPE_OBJECT);
        REQUIRE(mObj->size >= BIU_FUNC_OBJ_SIZE);
        // 装饰链末端写成员槽（place == 3 + bindSelf）时同样绑定 self；Self 上下文仍空
        CHECK(biu_slot_ptr(mObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == pPtr);
        CHECK(biu_slot_ptr(mObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);
    }

    // ---- 成员预填充函数必须携带定义处 closure（类体可引用外层名字）----

    TEST_CASE("ClassRuntime.PrefillClosureOuterNames", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "let MOD: Int = 5\n"
            "class C:\n"
            "    let x: Int = MOD\n"
            "let p: Any = C()\n",
            "crt_prefill_closure");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr pPtr = f.moduleVarValue(mod, "p");
        REQUIRE(pPtr != nullptr);
        // 模块级名字：预填充函数的定义处 closure = 模块 closure
        biu_ptr x = biu_get(&f.ctx, pPtr, mkBytes(f.state, "x"));
        REQUIRE(x != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        CHECK(f.intEquals(x, 5));
    }

    TEST_CASE("ClassRuntime.PrefillClosureLocalNames", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        // 函数内定义类 → 预填充 closure 需再经 biu_closure_parent 跳一级（binding.depth >= 1）
        biu_object *mod = f.jitRun(
            "def outer() -> Any:\n"
            "    let k: Int = 9\n"
            "    class D:\n"
            "        let y: Int = k\n"
            "    return D()\n"
            "let q: Any = outer()\n",
            "crt_prefill_closure_local");
        REQUIRE(f.ctx.exception == nullptr);
        biu_ptr qPtr = f.moduleVarValue(mod, "q");
        REQUIRE(qPtr != nullptr);
        biu_ptr y = biu_get(&f.ctx, qPtr, mkBytes(f.state, "y"));
        REQUIRE(y != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        CHECK(f.intEquals(y, 9));
    }

    TEST_CASE("ClassRuntime.BindSelfValidates", "[class-runtime]")
    {
        ClassRuntimeFixture f;

        // 1) fn 非 biu_object → 置错
        f.ctx.exception = nullptr;
        biu_func_obj_bind_self(&f.ctx, (biu_ptr)mkBytes(f.state, "notAnObject"), nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 2) fn 为 NULL → 置错
        f.ctx.exception = nullptr;
        biu_func_obj_bind_self(&f.ctx, nullptr, nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 3) 正常函数对象 → 写入 self，tag = COMMON
        f.ctx.exception = nullptr; // 前两步故意置错：biu_class_new 不清错，先复位
        biu_object *cls = f.mkClass("C", {{"__init__", nullptr}});
        biu_object *inst = f.instantiate(cls);
        REQUIRE(inst != nullptr);
        biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&crtNoopFn);
        REQUIRE(native != nullptr);
        biu_ptr fnObj = biu_func_new(&f.ctx, (biu_ptr)mkBytes(f.state, "m"), nullptr, nullptr,
                                     native, nullptr, nullptr);
        REQUIRE(fnObj != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)fnObj)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);

        biu_func_obj_bind_self(&f.ctx, fnObj, (biu_ptr)inst);
        CHECK(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)fnObj)->body[BIU_FUNC_OBJ_SELF_FIELD]) == (biu_ptr)inst);
        CHECK(biu_field_get_tag(((biu_object *)fnObj)->body[BIU_FUNC_OBJ_SELF_FIELD]) ==
              FIELD_TAG_COMMON);

        // 4) 显式解绑（self = NULL）合法
        biu_func_obj_bind_self(&f.ctx, fnObj, nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)fnObj)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
    }

    TEST_CASE("ClassRuntime.BindSelfTypeValidates", "[class-runtime]")
    {
        ClassRuntimeFixture f;

        // 1) fn 非 biu_object → 置错
        f.ctx.exception = nullptr;
        biu_func_obj_bind_self_type(&f.ctx, (biu_ptr)mkBytes(f.state, "notAnObject"), nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 2) fn 为 NULL → 置错
        f.ctx.exception = nullptr;
        biu_func_obj_bind_self_type(&f.ctx, nullptr, nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 3) 容量不足（仅 1 槽）→ 置错
        f.ctx.exception = nullptr; // 前两步故意置错；biu_native_new / biu_func_new 不清错
        biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&crtNoopFn);
        REQUIRE(native != nullptr);
        biu_ptr full = biu_func_new(&f.ctx, (biu_ptr)mkBytes(f.state, "m"), nullptr, nullptr,
                                    native, nullptr, nullptr);
        REQUIRE(full != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *oneSlot = createGCObject(f.state, /*pin=*/true,
                                             ((biu_object *)full)->type, nullptr, 1);
        REQUIRE(oneSlot != nullptr);
        f.ctx.exception = nullptr;
        biu_func_obj_bind_self_type(&f.ctx, (biu_ptr)oneSlot, nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 4) 正常函数对象 → 写 Self 上下文槽，tag = COMMON，self 槽不受影响
        f.ctx.exception = nullptr; // 上一步故意置错；mkClass 要求无错误
        biu_object *cls = f.mkClass("C", {{"__init__", nullptr}});
        f.ctx.exception = nullptr;
        CHECK(biu_slot_ptr(((biu_object *)full)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)full)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);
        biu_func_obj_bind_self_type(&f.ctx, full, (biu_ptr)cls);
        CHECK(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)full)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == (biu_ptr)cls);
        CHECK(biu_field_get_tag(((biu_object *)full)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) ==
              FIELD_TAG_COMMON);
        CHECK(biu_slot_ptr(((biu_object *)full)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);

        // 5) 显式解绑（self_source = NULL）合法
        biu_func_obj_bind_self_type(&f.ctx, full, nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)full)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);
    }

    TEST_CASE("ClassRuntime.JitClassMethodPlacement", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Int = 1\n"
            "    @classmethod\n"
            "    def m() -> Any:\n"
            "        return 1\n"
            "let p: Any = C()\n",
            "crt_classmethod");
        REQUIRE(f.ctx.exception == nullptr);

        biu_ptr cls = f.moduleVarValue(mod, "C");
        REQUIRE(cls != nullptr);
        biu_ptr instPtr = f.moduleVarValue(mod, "p");
        REQUIRE(instPtr != nullptr);

        // 类方法在**类成员**部分：经类对象可取到，且是函数对象
        biu_ptr m = biu_get(&f.ctx, cls, mkBytes(f.state, "m"));
        REQUIRE(m != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *mObj = (biu_object *)m;
        CHECK(mObj->head.type == GC_TYPE_OBJECT);
        // 函数对象：type 指向函数描述对象（extendType = BIU_FUNC_EXTEND_TYPE）
        biu_ptr descPtr = biu_slot_ptr((biu_ptr)mObj->type);
        REQUIRE(descPtr != nullptr);
        CHECK(((biu_object *)descPtr)->extendType == BIU_FUNC_EXTEND_TYPE);

        // 实例上取不到（类方法不进实例成员索引表）
        f.ctx.exception = nullptr;
        CHECK(biu_get(&f.ctx, instPtr, mkBytes(f.state, "m")) == nullptr);
    }

    // 类方法的 Self 解析：self 仍为 NULL，但 Self 上下文槽 = 所属 class；
    // 参数 / 返回约束中的 Self 端到端解析（调用装配 + 函数体入口 + 返回值校验）。
    TEST_CASE("ClassRuntime.JitClassMethodSelf", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Int = 1\n"
            "    @classmethod\n"
            "    def echo(v: Self) -> Self:\n"
            "        return v\n"
            "let p: Any = C()\n"
            "let r: Any = C.echo(p)\n",
            "crt_classmethod_self");
        REQUIRE(f.ctx.exception == nullptr);

        biu_ptr cls = f.moduleVarValue(mod, "C");
        REQUIRE(cls != nullptr);
        biu_ptr p = f.moduleVarValue(mod, "p");
        biu_ptr r = f.moduleVarValue(mod, "r");
        REQUIRE(p != nullptr);
        REQUIRE(r != nullptr);

        // echo(v: Self) -> Self 的参数 / 返回值均解析为 C，原样返回同一实例
        CHECK(r == p);

        // 类方法函数对象：self 仍为 NULL，Self 上下文 = C
        biu_ptr echo = biu_get(&f.ctx, cls, mkBytes(f.state, "echo"));
        REQUIRE(echo != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *echoObj = (biu_object *)echo;
        REQUIRE(echoObj->size >= BIU_FUNC_OBJ_SIZE);
        CHECK(biu_slot_ptr(echoObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(echoObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == cls);
    }

    // `@op(Operator.<名>)` 端到端（docs/grammar/class.md §6.3）：装饰器在编译期定位槽位，
    // 生成代码把实现登记进 __op_table；`a + b` / `-a` / `a < b` 经既有分派链路调用它。
    TEST_CASE("ClassRuntime.JitOpDecorator", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Int = 1\n"
            "    @op(Operator.Add)\n"
            "    def add(o: Self, other: Self) -> Self:\n"
            "        return o\n"
            "    @op(Operator.Neg)\n"
            "    def neg(o: Self) -> Self:\n"
            "        return o\n"
            "    @op(Operator.Compare)\n"
            "    def cmp(o: Self, other: Self) -> Int:\n"
            "        return 0\n"
            "let c: Any = C()\n"
            "let d: Any = c + c\n"
            "let e: Any = -c\n"
            "let b: Any = c < c\n"
            "let le: Any = c <= c\n",
            "crt_op_decorator");
        REQUIRE(f.ctx.exception == nullptr);

        biu_ptr cls = f.moduleVarValue(mod, "C");
        biu_ptr c = f.moduleVarValue(mod, "c");
        biu_ptr d = f.moduleVarValue(mod, "d");
        biu_ptr e = f.moduleVarValue(mod, "e");
        biu_ptr b = f.moduleVarValue(mod, "b");
        REQUIRE(cls != nullptr);
        REQUIRE(c != nullptr);

        // __op_table：三个槽位各一条实现，结构通过 §5.2.1 校验
        biu_ptr table = biu_slot_ptr(((biu_object *)cls)->body[BIU_CLASS_OP_TABLE_FIELD]);
        REQUIRE(table != nullptr);
        CHECK(biu_op_table_check(&f.ctx, table));
        REQUIRE(f.ctx.exception == nullptr);
        for (int index : {BIU_OP_IDX_ADD, BIU_OP_IDX_NEG, BIU_OP_IDX_COMPARE})
        {
            biu_ptr listPtr = biu_op_impl_list(cls, index);
            REQUIRE(listPtr != nullptr);
            biu_tuple *list = (biu_tuple *)listPtr;
            REQUIRE(list->size == BIU_OP_IMPL_STRIDE);
            // 承载侧约束 = Self（未命名 type_var）
            CHECK(biu_is_self_type(biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF])));
            // 一元运算符右槽 = None（NULL）
            if (index == BIU_OP_IDX_NEG)
                CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF]) == nullptr);
            else
                CHECK(biu_is_self_type(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF])));
        }

        REQUIRE(d != nullptr);
        REQUIRE(e != nullptr);
        REQUIRE(b != nullptr);

        // 二元 / 一元：实现原样返回承载侧操作数
        CHECK(((biu_object *)d)->type == cls);
        CHECK(d == c);
        CHECK(((biu_object *)e)->type == cls);
        CHECK(e == c);
        // 比较：Compare 返回 builtin.Int 0 → `c < c`（LT，符号 0）→ False
        CHECK(b == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
        // 换个方向：`c <= c`（LE，符号 0）→ True（六比较符共用一套 Compare 结果推导）
        biu_ptr le = f.moduleVarValue(mod, "le");
        REQUIRE(le != nullptr);
        CHECK(le == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));

        // 实现函数对象仍是**类方法**形态：self 槽 NULL、Self 上下文 = 所属 class
        biu_ptr add = biu_get(&f.ctx, cls, mkBytes(f.state, "add"));
        REQUIRE(add != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *addObj = (biu_object *)add;
        REQUIRE(addObj->size >= BIU_FUNC_OBJ_SIZE);
        CHECK(biu_slot_ptr(addObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(addObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == cls);
    }

    // 原型派生（docs/grammar/class.md §7）：共享描述对象、写 self 槽、不改原型
    TEST_CASE("ClassRuntime.FuncObjDerive", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        f.ctx.exception = nullptr;
        biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&crtNoopFn);
        REQUIRE(native != nullptr);
        biu_ptr proto = biu_func_new(&f.ctx, (biu_ptr)mkBytes(f.state, "proto"), nullptr, nullptr,
                                     native, nullptr, nullptr);
        REQUIRE(proto != nullptr);
        REQUIRE(f.ctx.exception == nullptr);

        biu_object *cls = f.mkClass("C", {{"x", nullptr}});
        biu_object *inst = f.instantiate(cls);
        REQUIRE(inst != nullptr);

        f.ctx.exception = nullptr;
        biu_ptr derived = biu_func_obj_derive(&f.ctx, proto, (biu_ptr)inst, /*pin=*/false);
        REQUIRE(derived != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        // 描述对象**共享**（不复制），self = 实例、Self 上下文留空（由 self 推导）
        CHECK(((biu_object *)derived)->type == ((biu_object *)proto)->type);
        CHECK(biu_slot_ptr(((biu_object *)derived)->body[BIU_FUNC_OBJ_SELF_FIELD]) == (biu_ptr)inst);
        CHECK(biu_field_get_tag(((biu_object *)derived)->body[BIU_FUNC_OBJ_SELF_FIELD]) ==
              FIELD_TAG_COMMON);
        CHECK(biu_slot_ptr(((biu_object *)derived)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);
        // 原型未被改写
        CHECK(biu_slot_ptr(((biu_object *)proto)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)proto)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);

        // 错误路径：proto 非函数对象（实例）/ NULL / 容量不足
        f.ctx.exception = nullptr;
        CHECK(biu_func_obj_derive(&f.ctx, (biu_ptr)inst, nullptr, false) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_func_obj_derive(&f.ctx, nullptr, nullptr, false) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;
        biu_object *oneSlot = createGCObject(f.state, /*pin=*/true,
                                             ((biu_object *)proto)->type, nullptr, 1);
        REQUIRE(oneSlot != nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_func_obj_derive(&f.ctx, (biu_ptr)oneSlot, nullptr, false) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        // self 允许为 NULL（派生「无 self」副本）
        f.ctx.exception = nullptr;
        biu_ptr noSelf = biu_func_obj_derive(&f.ctx, proto, nullptr, /*pin=*/false);
        REQUIRE(noSelf != nullptr);
        CHECK(biu_slot_ptr(((biu_object *)noSelf)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
    }


    // super：编译器特殊函数（docs/grammar/class.md §7.1）—— C 层原语语义
    TEST_CASE("ClassRuntime.Super", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        // Base.__init__：1 个 **Self** 约束参数、返回 Any；原生体原样返回第 0 个实参
        f.ctx.exception = nullptr;
        biu_ptr native = biu_native_new(&f.ctx, (biu_ptr)&crtEchoArg);
        REQUIRE(native != nullptr);
        biu_ptr selfVar = biu_self_type_var(&f.ctx);
        REQUIRE(selfVar != nullptr);
        biu_tuple *argDesc = createGCTuple(f.state, /*pin=*/true, BIU_PARAM_STRIDE);
        argDesc->value[BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "p");
        argDesc->value[BIU_PARAM_TYPE_OFF] = selfVar;
        argDesc->value[BIU_PARAM_DEFAULT_OFF] = nullptr;
        biu_ptr anyType = biu_builtin_var_at(&f.ctx, BIU_BUILTIN_ANY);
        REQUIRE(anyType != nullptr);
        f.ctx.exception = nullptr;
        biu_ptr proto = biu_func_new(&f.ctx, (biu_ptr)mkBytes(f.state, "Base.__init__"), nullptr,
                                     (biu_ptr)argDesc, native, anyType, nullptr);
        REQUIRE(proto != nullptr);
        REQUIRE(f.ctx.exception == nullptr);

        // Base：实例成员表 + 类成员表都有 __init__；**原型**写进类成员槽（const）
        biu_object *base = f.mkClass("Base", {{"__init__", nullptr}}, {{"__init__", nullptr}});
        REQUIRE(biu_member_def(&f.ctx, (biu_ptr)base, (biu_ptr)mkBytes(f.state, "__init__"), proto,
                               /*isConst=*/true));
        REQUIRE(f.ctx.exception == nullptr);

        // 派生类实例：作为「当前方法」的 self
        biu_object *derived = f.mkClass("Derived", {{"__init__", nullptr}});
        biu_object *inst = f.instantiate(derived);
        REQUIRE(inst != nullptr);

        // 外层方法函数对象（callee）：self = 派生类实例
        f.ctx.exception = nullptr;
        biu_ptr callee = biu_func_new(&f.ctx, (biu_ptr)mkBytes(f.state, "Derived.__init__"), nullptr,
                                      nullptr, native, anyType, nullptr);
        REQUIRE(callee != nullptr);
        biu_func_obj_bind_self(&f.ctx, callee, (biu_ptr)inst);
        REQUIRE(f.ctx.exception == nullptr);

        biu_tuple *args = createGCTuple(f.state, /*pin=*/true, 1);
        args->value[0] = (biu_ptr)inst;

        // 成功路径：临时派生对象 self = 当前实例 ⇒ Self 约束解析为 Derived（inst 通过）
        biu_ptr result = biu_super(&f.ctx, callee, (biu_ptr)base, (biu_ptr)args);
        CHECK(result == (biu_ptr)inst);
        CHECK(f.ctx.exception == nullptr);
        // 原型不被改写（每次调用都派生新对象）
        CHECK(biu_slot_ptr(((biu_object *)proto)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(((biu_object *)proto)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == nullptr);

        // 错误路径 1：callee 为 NULL / 非函数对象 / 无 self
        f.ctx.exception = nullptr;
        CHECK(biu_super(&f.ctx, nullptr, (biu_ptr)base, (biu_ptr)args) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_super(&f.ctx, (biu_ptr)inst, (biu_ptr)base, (biu_ptr)args) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;
        CHECK(biu_super(&f.ctx, proto, (biu_ptr)base, (biu_ptr)args) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 错误路径 2：目标不是 class（实例）
        f.ctx.exception = nullptr;
        CHECK(biu_super(&f.ctx, callee, (biu_ptr)inst, (biu_ptr)args) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        // 错误路径 3：目标类没有类成员 __init__（类成员索引不随 mixin 合并）
        f.ctx.exception = nullptr;
        CHECK(biu_super(&f.ctx, callee, (biu_ptr)derived, (biu_ptr)args) == nullptr);
        CHECK(f.ctx.exception != nullptr);
        // 错误路径 4：args 不是元组
        f.ctx.exception = nullptr;
        CHECK(biu_super(&f.ctx, callee, (biu_ptr)base, (biu_ptr)inst) == nullptr);
        CHECK(f.ctx.exception != nullptr);

        // 错误路径 5：Self 约束不满足（另一个类的实例）
        f.ctx.exception = nullptr; // 上一步故意置错：mkClass 要求无错误
        biu_object *other = f.mkClass("Other", {{"z", nullptr}});
        biu_object *otherInst = f.instantiate(other);
        REQUIRE(otherInst != nullptr);
        biu_tuple *badArgs = createGCTuple(f.state, /*pin=*/true, 1);
        badArgs->value[0] = (biu_ptr)otherInst;
        f.ctx.exception = nullptr;
        CHECK(biu_super(&f.ctx, callee, (biu_ptr)base, (biu_ptr)badArgs) == nullptr);
        CHECK(f.ctx.exception != nullptr);
    }

    // 示例程序 oracle（grammar_test/README.md 约定）：以 grammar_test/class/demo_super.biu 为输入，
    // 覆盖「解析 → $IR → MLIR → JIT 执行」全链路（docs/grammar/class.md §7.1）。
    TEST_CASE("ClassRuntime.JitSuperDemo", "[class-runtime]")
    {
        const std::filesystem::path demo =
            std::filesystem::path(MOBIUS_SOURCE_DIR) / "grammar_test" / "class" / "demo_super.biu";
        std::ifstream in(demo);
        if (!in)
            FAIL("无法打开示例程序：" << demo.string());
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());

        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(text, "class_demo.demo_super");
        REQUIRE(f.ctx.exception == nullptr);

        // 对照：**与 super 无关**的基线 —— 方法体内写模块级变量（闭包写）是否生效

        biu_ptr base = f.moduleVarValue(mod, "Base");
        biu_ptr derived = f.moduleVarValue(mod, "Derived");
        biu_ptr payload = f.moduleVarValue(mod, "payload");
        biu_ptr seen = f.moduleVarValue(mod, "seen");
        biu_ptr d = f.moduleVarValue(mod, "d");
        REQUIRE(base != nullptr);
        REQUIRE(derived != nullptr);
        REQUIRE(payload != nullptr);
        REQUIRE(seen != nullptr);
        REQUIRE(d != nullptr);

        // super 分派到 Base.__init__ 且实参原样转发：seen 就是 payload（同一对象）
        CHECK(seen == payload);
        // 构造出的实例属于 Derived
        CHECK(((biu_object *)d)->type == derived);
        // Base 的类成员 __init__ 是**类方法形态**的原型（self NULL / Self 上下文 = Base）
        biu_ptr proto = biu_get(&f.ctx, base, mkBytes(f.state, "__init__"));
        REQUIRE(proto != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *protoObj = (biu_object *)proto;
        REQUIRE(protoObj->size >= BIU_FUNC_OBJ_SIZE);
        CHECK(biu_slot_ptr(protoObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(protoObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == base);
    }

    // 示例程序 oracle（grammar_test/README.md 约定）：以 grammar_test/op/demo_op.biu 为输入，
    // 覆盖「解析 → $IR → MLIR → JIT 执行」全链路（docs/grammar/class.md §6.3）。
    TEST_CASE("ClassRuntime.JitOpDemo", "[class-runtime]")
    {
        const std::filesystem::path demo =
            std::filesystem::path(MOBIUS_SOURCE_DIR) / "grammar_test" / "op" / "demo_op.biu";
        std::ifstream in(demo);
        if (!in)
            FAIL("无法打开示例程序：" << demo.string());
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());

        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(text, "op_demo.demo_op");
        REQUIRE(f.ctx.exception == nullptr);

        biu_ptr cls = f.moduleVarValue(mod, "Number");
        biu_ptr a = f.moduleVarValue(mod, "a");
        biu_ptr sum = f.moduleVarValue(mod, "sum");
        biu_ptr negated = f.moduleVarValue(mod, "negated");
        biu_ptr less = f.moduleVarValue(mod, "less");
        biu_ptr lessEq = f.moduleVarValue(mod, "lessEq");
        REQUIRE(cls != nullptr);
        REQUIRE(a != nullptr);
        REQUIRE(sum != nullptr);
        REQUIRE(negated != nullptr);
        REQUIRE(less != nullptr);
        REQUIRE(lessEq != nullptr);

        // 二元 / 一元：实现原样返回承载侧操作数
        CHECK(sum == a);
        CHECK(negated == a);
        // Compare 返回 builtin.Int 0：LT → False、LE → True（六比较符共用一套推导）
        CHECK(less == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
        CHECK(lessEq == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));

        // __op_table：三个运算符各一条实现，结构通过 §5.2.1 校验
        biu_ptr table = biu_slot_ptr(((biu_object *)cls)->body[BIU_CLASS_OP_TABLE_FIELD]);
        REQUIRE(table != nullptr);
        CHECK(biu_op_table_check(&f.ctx, table));
        REQUIRE(f.ctx.exception == nullptr);
        for (int index : {BIU_OP_IDX_ADD, BIU_OP_IDX_NEG, BIU_OP_IDX_COMPARE})
        {
            biu_ptr listPtr = biu_op_impl_list(cls, index);
            REQUIRE(listPtr != nullptr);
            biu_tuple *list = (biu_tuple *)listPtr;
            REQUIRE(list->size == BIU_OP_IMPL_STRIDE);
            // 承载侧约束 = Self；一元运算符右槽 = None（NULL）
            CHECK(biu_is_self_type(biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF])));
            if (index == BIU_OP_IDX_NEG)
                CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF]) == nullptr);
            else
                CHECK(biu_is_self_type(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF])));
        }

        // 实现函数对象仍是类方法形态（抽查 Add）：self 槽 NULL、Self 上下文 = 所属 class
        biu_ptr add = biu_get(&f.ctx, cls, mkBytes(f.state, "add"));
        REQUIRE(add != nullptr);
        REQUIRE(f.ctx.exception == nullptr);
        biu_object *addObj = (biu_object *)add;
        REQUIRE(addObj->size >= BIU_FUNC_OBJ_SIZE);
        CHECK(biu_slot_ptr(addObj->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
        CHECK(biu_slot_ptr(addObj->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == cls);
    }

    TEST_CASE("ClassRuntime.JitNestedTypes", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    let x: Int = 0\n"
            "    enum Kind:\n"
            "        Small\n"
            "    class Inner:\n"
            "        let z: Int = 3\n",
            "crt_nested");
        REQUIRE(f.ctx.exception == nullptr);

        biu_ptr cls = f.moduleVarValue(mod, "C");
        REQUIRE(cls != nullptr);

        // 嵌套 enum / class 都在类成员部分
        biu_ptr kind = biu_get(&f.ctx, cls, mkBytes(f.state, "Kind"));
        REQUIRE(kind != nullptr);
        biu_ptr inner = biu_get(&f.ctx, cls, mkBytes(f.state, "Inner"));
        REQUIRE(inner != nullptr);
        CHECK(f.ctx.exception == nullptr);

        // 嵌套类可再实例化，且其成员被预填充
        biu_ptr innerInst = biu_new(&f.ctx, inner, (biu_ptr)f.state->emptyTuple, nullptr);
        REQUIRE(innerInst != nullptr);
        CHECK(f.ctx.exception == nullptr);
        biu_ptr z = biu_get(&f.ctx, innerInst, mkBytes(f.state, "z"));
        REQUIRE(z != nullptr);
        CHECK(f.intEquals(z, 3));
    }

    TEST_CASE("ClassRuntime.JitConstMemberWriteRejected", "[class-runtime]")
    {
        ClassRuntimeFixture f;
        biu_object *mod = f.jitRun(
            "class C:\n"
            "    const y: Int = 2\n"
            "let p: Any = C()\n",
            "crt_constwrite");
        REQUIRE(f.ctx.exception == nullptr);

        biu_ptr instPtr = f.moduleVarValue(mod, "p");
        REQUIRE(instPtr != nullptr);

        // 运行期写入 const 成员被拒（tag 已由成员预填充打上）
        biu_ptr nine = biu_int_from_i64(&f.ctx, 9);
        biu_set(&f.ctx, instPtr, mkBytes(f.state, "y"), nine);
        CHECK(f.ctx.exception != nullptr);
        f.ctx.exception = nullptr;

        // 值仍是原值
        biu_ptr y = biu_get(&f.ctx, instPtr, mkBytes(f.state, "y"));
        REQUIRE(y != nullptr);
        CHECK(f.intEquals(y, 2));
    }
} // namespace

TEST_CASE("ClassRuntime.OpConvertRegistration", "[class-runtime]")
{
    // @op(Operator.Convert) 端到端：源类 A 声明 -> B / -> C，convert(a, B/C) 按目标类型分派，
    // 返回对应目标类型的实例（docs/type_sys.md §5.2.3 / docs/grammar/exp.md §5.3）。
    ClassRuntimeFixture f;
    biu_object *mod = f.jitRun(
        "class B:\n"
        "    let tag: Int = 1\n"
        "class C:\n"
        "    let tag: Int = 2\n"
        "class A:\n"
        "    let x: Int = 0\n"
        "    @op(Operator.Convert)\n"
        "    def to_b(o: Self) -> B:\n"
        "        return B()\n"
        "    @op(Operator.Convert)\n"
        "    def to_c(o: Self) -> C:\n"
        "        return C()\n"
        "let a: Any = A()\n"
        "let b: Any = convert(a, B)\n"
        "let c: Any = convert(a, C)\n",
        "crt_op_convert");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr clsA = f.moduleVarValue(mod, "A");
    biu_ptr clsB = f.moduleVarValue(mod, "B");
    biu_ptr clsC = f.moduleVarValue(mod, "C");
    biu_ptr a = f.moduleVarValue(mod, "a");
    biu_ptr b = f.moduleVarValue(mod, "b");
    biu_ptr c = f.moduleVarValue(mod, "c");
    REQUIRE(clsA != nullptr);
    REQUIRE(clsB != nullptr);
    REQUIRE(clsC != nullptr);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(c != nullptr);

    CHECK(((biu_object *)b)->type == clsB);
    CHECK(((biu_object *)c)->type == clsC);

    // __op_table[Convert]：两个条目，左槽 = 目标类型、右槽 = NULL
    biu_ptr table = biu_slot_ptr(((biu_object *)clsA)->body[BIU_CLASS_OP_TABLE_FIELD]);
    REQUIRE(table != nullptr);
    CHECK(biu_op_table_check(&f.ctx, table));
    REQUIRE(f.ctx.exception == nullptr);
    biu_ptr listPtr = biu_op_impl_list(clsA, BIU_OP_IDX_CONVERT);
    REQUIRE(listPtr != nullptr);
    biu_tuple *list = (biu_tuple *)listPtr;
    REQUIRE(list->size == 2 * BIU_OP_IMPL_STRIDE);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_LEFT_OFF]) == clsB);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_RIGHT_OFF]) == nullptr);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_STRIDE + BIU_OP_IMPL_LEFT_OFF]) == clsC);
    CHECK(biu_slot_ptr(list->value[BIU_OP_IMPL_STRIDE + BIU_OP_IMPL_RIGHT_OFF]) == nullptr);

    // 无隐式恒等：A 没有 -> A 的实现，convert(a, A) 失败
    f.ctx.exception = nullptr;
    CHECK(biu_call_convert(&f.ctx, a, clsA) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("ClassRuntime.JitStrIteration", "[class-runtime]")
{
    // Str 的只读 Unicode 迭代器端到端：Str.char 构造三个码点，for 逐字符迭代。
    ClassRuntimeFixture f;
    biu_object *mod = f.jitRun(
        "let s: Any = Str.char(97) + Str.char(233) + Str.char(128512)\n"
        "let count: Any = 0\n"
        "let last: Any = None\n"
        "for c in s:\n"
        "    count = count + 1\n"
        "    last = c\n",
        "crt_str_iterator");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr s = f.moduleVarValue(mod, "s");
    biu_ptr count = f.moduleVarValue(mod, "count");
    biu_ptr last = f.moduleVarValue(mod, "last");
    REQUIRE(s != nullptr);
    REQUIRE(count != nullptr);
    REQUIRE(last != nullptr);
    CHECK(biu_str_is(&f.ctx, s));
    CHECK(f.intEquals(count, 3));
    CHECK(biu_str_is(&f.ctx, last));
    biu_ptr order = biu_str_order(&f.ctx, last);
    REQUIRE(order != nullptr);
    CHECK(f.intEquals(order, 0x1F600));
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("ClassRuntime.JitDecoratedClassAndMembers", "[class-runtime]")
{
    ClassRuntimeFixture f;
    biu_object *mod = f.jitRun(
        "def identity(x: Any) -> Any:\n"
        "    return x\n"
        "@identity\n"
        "@identity\n"
        "class C:\n"
        "    @identity\n"
        "    @identity\n"
        "    def m() -> Any:\n"
        "        return 5\n"
        "    @classmethod\n"
        "    @identity\n"
        "    def cm(v: Self) -> Self:\n"
        "        return v\n"
        "    @identity\n"
        "    @classmethod\n"
        "    def cm2(v: Self) -> Self:\n"
        "        return v\n"
        "    @classmethod\n"
        "    def plain() -> Any:\n"
        "        return 7\n"
        "    let x: Int = 1\n"
        "let p: Any = C()\n"
        "let a: Any = p.m()\n"
        "let r: Any = C.cm(p)\n"
        "let r2: Any = C.cm2(p)\n"
        "let z: Any = C.plain()\n",
        "crt_decor_class_members");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr cls = f.moduleVarValue(mod, "C");
    REQUIRE(cls != nullptr);
    CHECK(biu_class_of(cls) != nullptr);
    biu_tuple *desc = f.moduleVarDesc(mod, "C");
    REQUIRE(desc != nullptr);
    CHECK(biu_field_get_tag(desc->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);

    biu_ptr p = f.moduleVarValue(mod, "p");
    REQUIRE(p != nullptr);
    biu_ptr x = biu_get(&f.ctx, p, mkBytes(f.state, "x"));
    REQUIRE(x != nullptr);
    CHECK(f.intEquals(x, 1));
    biu_ptr a = f.moduleVarValue(mod, "a");
    REQUIRE(a != nullptr);
    CHECK(f.intEquals(a, 5));
    biu_ptr r = f.moduleVarValue(mod, "r");
    REQUIRE(r != nullptr);
    CHECK(r == p);
    biu_ptr r2 = f.moduleVarValue(mod, "r2");
    REQUIRE(r2 != nullptr);
    CHECK(r2 == p);
    biu_ptr z = f.moduleVarValue(mod, "z");
    REQUIRE(z != nullptr);
    CHECK(f.intEquals(z, 7));

    // 普通实例方法经装饰后仍绑定实例；类方法仍是类成员、Self 上下文 = 所属类。
    biu_ptr m = biu_get(&f.ctx, p, mkBytes(f.state, "m"));
    REQUIRE(m != nullptr);
    CHECK(biu_slot_ptr(((biu_object *)m)->body[BIU_FUNC_OBJ_SELF_FIELD]) == p);
    biu_ptr cm = biu_get(&f.ctx, cls, mkBytes(f.state, "cm"));
    REQUIRE(cm != nullptr);
    CHECK(biu_slot_ptr(((biu_object *)cm)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
    CHECK(biu_slot_ptr(((biu_object *)cm)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == cls);

    // 类方法不进实例成员索引表，实例上取不到。
    f.ctx.exception = nullptr;
    CHECK(biu_get(&f.ctx, p, mkBytes(f.state, "cm")) == nullptr);
}

TEST_CASE("ClassRuntime.JitClassDecoratorReplacement", "[class-runtime]")
{
    ClassRuntimeFixture f;
    biu_object *mod = f.jitRun(
        "def replace(cls: Any) -> Any:\n"
        "    def g() -> Any:\n"
        "        return 42\n"
        "    return g\n"
        "@replace\n"
        "class C:\n"
        "    let x: Int = 1\n"
        "let v: Any = C()\n",
        "crt_decor_class_replace");
    REQUIRE(f.ctx.exception == nullptr);

    // 类名绑定到装饰器返回的替换值（普通函数对象），而不是类对象。
    biu_ptr replacement = f.moduleVarValue(mod, "C");
    REQUIRE(replacement != nullptr);
    CHECK(biu_class_of(replacement) == nullptr);
    biu_ptr v = f.moduleVarValue(mod, "v");
    REQUIRE(v != nullptr);
    CHECK(f.intEquals(v, 42));

    // 即使类被替换，类名绑定仍是只读的。
    biu_tuple *desc = f.moduleVarDesc(mod, "C");
    REQUIRE(desc != nullptr);
    CHECK(biu_field_get_tag(desc->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
}

TEST_CASE("ClassRuntime.JitLocalDecoratedClass", "[class-runtime]")
{
    ClassRuntimeFixture f;
    biu_object *mod = f.jitRun(
        "def identity(x: Any) -> Any:\n"
        "    return x\n"
        "def make() -> Any:\n"
        "    @identity\n"
        "    class C:\n"
        "        @classmethod\n"
        "        @identity\n"
        "        def cm(v: Self) -> Self:\n"
        "            return v\n"
        "        let x: Int = 9\n"
        "    let p: Any = C()\n"
        "    let r: Any = C.cm(p)\n"
        "    return p\n"
        "let q: Any = make()\n",
        "crt_decor_local_class");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr q = f.moduleVarValue(mod, "q");
    REQUIRE(q != nullptr);
    biu_ptr x = biu_get(&f.ctx, q, mkBytes(f.state, "x"));
    REQUIRE(x != nullptr);
    CHECK(f.intEquals(x, 9));
}

TEST_CASE("ClassRuntime.JitNestedClassDecoratedMember", "[class-runtime]")
{
    ClassRuntimeFixture f;
    biu_object *mod = f.jitRun(
        "def identity(f: Any) -> Any:\n"
        "    return f\n"
        "@identity\n"
        "class Outer:\n"
        "    class Inner:\n"
        "        @classmethod\n"
        "        @identity\n"
        "        def im(v: Self) -> Self:\n"
        "            return v\n"
        "let inn: Any = Outer.Inner\n",
        "crt_decor_nested_member");
    REQUIRE(f.ctx.exception == nullptr);

    biu_ptr outer = f.moduleVarValue(mod, "Outer");
    REQUIRE(outer != nullptr);
    CHECK(biu_class_of(outer) != nullptr);
    biu_ptr inn = f.moduleVarValue(mod, "inn");
    REQUIRE(inn != nullptr);
    biu_ptr inner = biu_get(&f.ctx, outer, mkBytes(f.state, "Inner"));
    REQUIRE(inner != nullptr);
    CHECK(inn == inner);
    biu_ptr im = biu_get(&f.ctx, inner, mkBytes(f.state, "im"));
    REQUIRE(im != nullptr);
    CHECK(biu_slot_ptr(((biu_object *)im)->body[BIU_FUNC_OBJ_SELF_FIELD]) == nullptr);
    CHECK(biu_slot_ptr(((biu_object *)im)->body[BIU_FUNC_OBJ_SELF_TYPE_FIELD]) == inner);
}
