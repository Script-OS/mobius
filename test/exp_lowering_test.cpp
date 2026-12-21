// 单元测试：commonExp 求值 lowering（docs/grammar/exp.md §9 + docs/runtime/layout.md §2.5）
//
// 覆盖（oracle：docs/grammar/exp.md §9 覆盖矩阵、grammar_test/exp/ 下的示例程序）：
//   1. 运行期原语（ops.h §8）：栈帧生命周期（current / enter / leave）、求值栈
//      （push / read / pop、越界）、运算符符号按枚举位置直取（biu_op_symbol_at）
//   2. MLIR 结构：$IR/exp → 帧容量（峰值）+ 槽位 push/pop 顺序 + 运算符位置常量 +
//      `and`/`or` 的 `scf.if` 短路形状 + verify()
//   3. 编译期错误：留空节点（Str / Await / Range）报「表达式求值尚未实现」；多下标 /
//      具名类型实参；大整数字面量的 i64 快路径与十进制慢路径
//   4. JIT 真实执行：示例程序跑通 init 入口（帧复原、错误标志正确）；短路时右操作数
//      不被求值；大整数字面量产出正确的 limbs
//      手建带 __op_table[Add] 的类 → `x + x` 真的经 biu_call_op_at 分派到 mock 实现
//
// 示例程序：grammar_test/exp/（表达式语句）与 grammar_test/control/（控制流语句），
// 路径由 CMake 定义的 MOBIUS_SOURCE_DIR 定位
// 测试框架：Catch2 v3；链接 biu_rt + biuc_core（后者 PUBLIC 链接 libMLIR）。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "grammar_test_util.hpp" // CompileContext / makeStream（含 compile.hpp 与 exp.hpp）

#include "../src/biu_rt/ops.h"     // §8 原语 + biu_get / biu_scope_define
#include "../src/biu_rt/layout.h"  // 帧槽位常量 / biu_frame_create
#include "../src/biu_rt/bigint.h"
#include "../src/biu_rt/str.h"
#include "../src/biu_rt/flt.h"
#include "../src/biu_rt/list.h"  // biu_int_from_i64（mock Add 实现返回 builtin.Int）
#include "../src/biu_rt/dict.h"
#include "../src/biu_rt/set.h"

// MLIR：$IR → MLIR 生成、convert-to-llvm、JIT
#include "../src/biuc/mlir_gen.hpp"

#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h"
#include "mlir/Conversion/ConvertToLLVM/ToLLVMPass.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVM.h"
#include "mlir/ExecutionEngine/ExecutionEngine.h"
#include "mlir/Target/LLVMIR/Export.h" // translateModuleToLLVMIR（DWARF 元数据断言）
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"

#include "llvm/ExecutionEngine/Orc/Mangling.h"
#include "llvm/ExecutionEngine/Orc/Shared/ExecutorSymbolDef.h"
#include "llvm/Support/TargetSelect.h"

// 标准模块入口声明（layout.md §6.3）：前置声明携带 asm 标签绑定导出符号
extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    using namespace biuc;

    // ---------------------------------------------------------------------
    // 示例程序与编译辅助
    // ---------------------------------------------------------------------

    // 示例目录：`subdir` 是 grammar_test/ 下的一级类别目录（`exp` 表达式语句 / `control`
    // 控制流语句 / …，见 grammar_test/README.md）
    std::filesystem::path exampleDir(const std::string &subdir = "exp")
    {
        return std::filesystem::path(MOBIUS_SOURCE_DIR) / "grammar_test" / subdir;
    }

    std::string exampleSource(const std::string &name, const std::string &subdir = "exp")
    {
        std::ifstream in(exampleDir(subdir) / (name + ".biu"));
        REQUIRE(in.good());
        std::ostringstream os;
        os << in.rdbuf();
        return os.str();
    }

    std::unique_ptr<CompileContext> makeTextContext(const std::string &text)
    {
        return std::make_unique<CompileContext>(
            TokenStream(Tokenizer("test.biu", biuc::makeStream(text), false)));
    }

    // 解析 + 语义检查 + transform → 最终 $IR 树（示例程序为标准输入）
    AST compileSource(const std::string &text)
    {
        auto ctx = makeTextContext(text);
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        ctx->resolveImportBindings({});
        return ctx->runTransforms(*ast);
    }

    AST compileExample(const std::string &name, const std::string &subdir = "exp")
    {
        return compileSource(exampleSource(name, subdir));
    }

    // MLIR 上下文（func / llvm 方言 + convert-to-llvm 的接口 + 翻译接口：结构断言与
    // JIT 共用；mlir-opt 由 InitAllDialects 统一注册，此处手动）
    mlir::MLIRContext &mlirContext()
    {
        static mlir::DialectRegistry registry = [] {
            mlir::DialectRegistry reg;
            reg.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
            reg.insert<mlir::scf::SCFDialect, mlir::cf::ControlFlowDialect>();
            mlir::registerConvertFuncToLLVMInterface(reg);
            // `and` / `or` 的短路分支：scf.if → cf → llvm（两段都要接口）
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

    // 宿主预置的模块变量名（按 closure 槽序）：测试夹具用 biu_scope_define 直接往模块
    // 变量环境里放 mock 变量，这些名字就是编译期作用域表要下发的 ambientVars
    //（docs/grammar/exp.md §9.8：编译期下标 == 运行期追加顺序）。
    std::vector<std::u8string> moduleVarNames(biu_object *mod)
    {
        std::vector<std::u8string> names;
        if (mod == nullptr)
            return names;
        biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
        if (varsPtr == nullptr || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
            return names;
        biu_tuple *vars = (biu_tuple *)varsPtr;
        for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i) // 跳过父 closure 槽
        {
            biu_ptr vdPtr = vars->value[i];
            if (vdPtr == nullptr || ((biu_object *)vdPtr)->head.type != GC_TYPE_TUPLE)
                continue;
            biu_tuple *vd = (biu_tuple *)vdPtr;
            if (vd->size != BIU_VAR_SIZE || vd->value[BIU_VAR_NAME_FIELD] == nullptr ||
                ((biu_object *)vd->value[BIU_VAR_NAME_FIELD])->head.type != GC_TYPE_BYTES)
                continue;
            biu_bytes *b = (biu_bytes *)vd->value[BIU_VAR_NAME_FIELD];
            names.emplace_back(reinterpret_cast<const char8_t *>(b->value), b->size);
        }
        return names;
    }

    // 模块 closure 里某变量的**裸值槽**（`var_desc` 第 3 槽，**不解 ref**）。
    // 用途仅限断言**存储形态**（与 moduleVarNames 同类，测试侧直接读布局）：运行期刻意
    // 不提供"不解 ref 的成员/变量读取"API——成员读默认解 ref 且不可撤销，`biu_get_keep_ref`
    // 已因此删除（ops.h §10）；变量槽的裸读在这里直接做，不新增运行期入口。
    biu_ptr moduleVarRaw(biu_object *mod, const char *name)
    {
        if (mod == nullptr)
            return nullptr;
        biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
        if (varsPtr == nullptr || ((biu_object *)varsPtr)->head.type != GC_TYPE_TUPLE)
            return nullptr;
        const size_t len = std::strlen(name);
        biu_tuple *vars = (biu_tuple *)varsPtr;
        for (size_t i = BIU_CLOSURE_VAR_BASE; i < vars->size; ++i) // 跳过父 closure 槽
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

    std::string generateText(const AST &finalAst, const std::string &moduleName,
                             const std::vector<std::u8string> &ambientVars = {})
    {
        auto module = generateIR(mlirContext(), finalAst, std::u8string(moduleName.begin(), moduleName.end()),
                                /*emitDebugInfo=*/true, ambientVars);
        REQUIRE(module);
        REQUIRE(mlir::succeeded(mlir::verify(*module)));
        std::string text;
        llvm::raw_string_ostream os(text);
        module->print(os);
        return os.str();
    }

    // ---------------------------------------------------------------------
    // MLIR 结构辅助：调用序列与立即量
    // ---------------------------------------------------------------------

    struct CallInfo
    {
        std::string callee;
        std::vector<mlir::Value> operands;
        mlir::Location loc; // 该调用的源码位置（docs/compile.md §11 断言用）
    };

    // 函数体内全部 llvm.call（按出现顺序）。表达式异常 guard 会把函数体拆成多个
    // CFG 块，故必须扫描承载 region 的全部 block（并按 walk 进入嵌套区域）。
    std::vector<CallInfo> collectCalls(mlir::Block &body)
    {
        std::vector<CallInfo> out;
        auto collect = [&out](mlir::LLVM::CallOp call) {
            std::string name;
            if (auto attr = call.getCalleeAttr())
                name = attr.getValue().str();
            out.push_back(CallInfo{name, std::vector<mlir::Value>(call.getOperands().begin(),
                                                                  call.getOperands().end()),
                                   call.getLoc()});
        };
        if (mlir::Region *region = body.getParent())
            region->walk([&collect](mlir::LLVM::CallOp call) { collect(call); });
        else
            body.walk([&collect](mlir::LLVM::CallOp call) { collect(call); });
        return out;
    }

    // i64 立即量（常量的定义者为 llvm.mlir.constant）
    std::optional<int64_t> constI64(mlir::Value value)
    {
        if (auto op = value.getDefiningOp<mlir::LLVM::ConstantOp>())
            if (auto attr = mlir::dyn_cast<mlir::IntegerAttr>(op.getValue()))
                return attr.getInt();
        return std::nullopt;
    }

    // 指定 callee 的调用（按出现顺序）
    std::vector<CallInfo> callsOf(const std::vector<CallInfo> &calls, llvm::StringRef callee)
    {
        std::vector<CallInfo> out;
        for (const auto &call : calls)
            if (call.callee == callee)
                out.push_back(call);
        return out;
    }

    unsigned countCalls(const std::vector<CallInfo> &calls, llvm::StringRef callee)
    {
        return static_cast<unsigned>(callsOf(calls, callee).size());
    }

    // 帧操作（push / read / pop）的槽位序列（实参 2 = slot 立即量）
    std::vector<int64_t> slotsOf(const std::vector<CallInfo> &list)
    {
        std::vector<int64_t> out;
        for (const auto &call : list)
        {
            REQUIRE(call.operands.size() >= 3);
            const auto slot = constI64(call.operands[2]);
            REQUIRE(slot.has_value());
            out.push_back(*slot);
        }
        return out;
    }

    // 首条 `$IR/func`（init 入口）的函数体
    mlir::Block &initFuncBody(mlir::ModuleOp module)
    {
        for (auto fn : module.getBodyRegion().front().getOps<mlir::func::FuncOp>())
            return fn.getBody().front();
        FAIL("module 内没有 func.func");
        throw std::runtime_error("no func");
    }

    // 生成 MLIR 并返回（结构断言用；调用方持有）
    mlir::OwningOpRef<mlir::ModuleOp> generateModule(const AST &finalAst, const std::string &moduleName,
                                                    const std::vector<std::u8string> &ambientVars = {})
    {
        auto module = generateIR(mlirContext(), finalAst, std::u8string(moduleName.begin(), moduleName.end()),
                                /*emitDebugInfo=*/true, ambientVars);
        REQUIRE(module);
        REQUIRE(mlir::succeeded(mlir::verify(*module)));
        return module;
    }

    // ---------------------------------------------------------------------
    // runtime 夹具：GCState + 固定底部帧 + runtime_ctx + 真实 builtin
    // ---------------------------------------------------------------------

    biu_bytes *mkBytes(GCState *state, const std::string &text)
    {
        biu_bytes *b = createGCBytes(state, true, text.size());
        REQUIRE(b != nullptr);
        if (!text.empty())
            std::memcpy(b->value, text.data(), text.size());
        return b;
    }

    struct ExpFixture
    {
        GCState *state;
        biu_tuple *bottom; // 固定底部帧（pin=true；帧链根）
        runtime_ctx ctx;
        biu_object *builtinMod;

        ExpFixture() : state(createGCState())
        {
            bottom = biu_frame_create(state, /*pin=*/true, 8);
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = bottom;
            loadBuiltin();
        }

        ~ExpFixture() { releaseGCState(state); }

        void loadBuiltin()
        {
            biu_object *mod = createGCObject(state, /*pin=*/true, nullptr, nullptr, 2);
            REQUIRE(mod != nullptr);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)mkBytes(state, "builtin"), FIELD_TAG_COMMON);
            biu_ptr r = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            REQUIRE(r == (biu_ptr)mod);
            REQUIRE(ctx.exception == nullptr);
            builtinMod = mod;
        }

        // builtin module 的 closure 变量值（docs/builtin.md §3）
        biu_ptr builtinVar(const char *name)
        {
            biu_ptr got = biu_builtin_var(&ctx, name);
            REQUIRE(got != nullptr);
            return got;
        }

        // 新建 module shell（body[1] 未填充）
        biu_object *makeModuleShell(const std::string &name)
        {
            biu_object *mod = createGCObject(state, /*pin=*/true, nullptr, nullptr, 2);
            REQUIRE(mod != nullptr);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)mkBytes(state, name), FIELD_TAG_COMMON);
            return mod;
        }
    };

    // 终结器计数（GC 存活 / 回收断言用）
    int g_finalized = 0;
    biu_ptr countFinalizer(runtime_ctx *, biu_ptr, biu_ptr)
    {
        ++g_finalized;
        return nullptr;
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 运行期原语（ops.h §8）
// ---------------------------------------------------------------------------
TEST_CASE("ExpLowering.FrameLifecycle", "[ExpLowering]")
{
    ExpFixture f;

    // current：就是 ctx.callerFrame
    CHECK(biu_frame_current(&f.ctx) == (biu_ptr)f.bottom);

    // enter：容量 = BIU_FRAME_VAR_BASE + extraSlots；挂链 F0 → F1；切换 ctx.callerFrame
    biu_ptr frame1 = biu_frame_enter(&f.ctx, 2);
    REQUIRE(frame1 != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_tuple *)frame1)->size == BIU_FRAME_VAR_BASE + 2);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == frame1);
    CHECK(biu_frame_current(&f.ctx) == frame1);
    CHECK(biu_slot_ptr(((biu_tuple *)frame1)->value[BIU_FRAME_CLOSURE]) == nullptr); // 零初始化

    // 嵌套：enter 再次下行（深度 2），leave 逐层还原
    biu_ptr frame2 = biu_frame_enter(&f.ctx, 0);
    REQUIRE(frame2 != nullptr);
    CHECK(((biu_tuple *)frame2)->size == BIU_FRAME_VAR_BASE);
    CHECK(biu_slot_ptr(((biu_tuple *)frame1)->value[BIU_FRAME_NEXT]) == frame2);
    CHECK(biu_frame_current(&f.ctx) == frame2);

    biu_frame_leave(&f.ctx, frame1);
    CHECK(biu_frame_current(&f.ctx) == frame1);
    CHECK(biu_slot_ptr(((biu_tuple *)frame1)->value[BIU_FRAME_NEXT]) == nullptr); // 断链
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == frame1);              // 上层链未受影响

    biu_frame_leave(&f.ctx, (biu_ptr)f.bottom);
    CHECK(biu_frame_current(&f.ctx) == (biu_ptr)f.bottom);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr);

    // 非法入参：无调用方帧 → 无法挂链；容量溢出 → 拒绝
    f.ctx.callerFrame = nullptr;
    CHECK(biu_frame_enter(&f.ctx, 1) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.callerFrame = f.bottom;
    f.ctx.exception = nullptr;
    CHECK(biu_frame_enter(&f.ctx, SIZE_MAX) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_frame_current(nullptr) == nullptr);
}

TEST_CASE("ExpLowering.SlotStack", "[ExpLowering]")
{
    ExpFixture f;
    biu_ptr frame = biu_frame_enter(&f.ctx, 2);
    REQUIRE(frame != nullptr);

    biu_object *value = createGCObject(f.state, /*pin=*/false, nullptr, nullptr, 0);
    REQUIRE(value != nullptr);

    // push → read（非破坏）→ pop（读 + 清槽）
    biu_frame_push(&f.ctx, frame, 0, (biu_ptr)value);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_read(&f.ctx, frame, 0) == (biu_ptr)value);
    CHECK(biu_frame_read(&f.ctx, frame, 0) == (biu_ptr)value); // read 不清槽
    CHECK(biu_frame_pop(&f.ctx, frame, 0) == (biu_ptr)value);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_read(&f.ctx, frame, 0) == nullptr); // 已清槽（NULL = None，不置错）
    CHECK(f.ctx.exception == nullptr);

    // 槽内为 NULL 合法（builtin.None），不置错
    biu_frame_push(&f.ctx, frame, 1, nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_read(&f.ctx, frame, 1) == nullptr);
    CHECK(f.ctx.exception == nullptr);

    // 越界：帧容量 = VAR_BASE + 2 → slot 2 拒绝
    biu_frame_push(&f.ctx, frame, 2, (biu_ptr)value);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_frame_read(&f.ctx, frame, 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_frame_pop(&f.ctx, frame, 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    // 非帧对象 / NULL 帧同样拒绝
    f.ctx.exception = nullptr;
    biu_frame_push(&f.ctx, (biu_ptr)mkBytes(f.state, "x"), 0, (biu_ptr)value);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    biu_frame_push(&f.ctx, nullptr, 0, (biu_ptr)value);
    CHECK(f.ctx.exception != nullptr);

    biu_frame_leave(&f.ctx, (biu_ptr)f.bottom);
}

TEST_CASE("ExpLowering.SlotStackGCSurvival", "[ExpLowering]")
{
    // 帧内值经「底部帧 → 帧链」可达：GCCollect×2 仍存活；pop 后两周期被回收
    ExpFixture f;
    g_finalized = 0;
    biu_ptr frame = biu_frame_enter(&f.ctx, 1);
    REQUIRE(frame != nullptr);

    biu_object *tmp = createGCObject(f.state, /*pin=*/false, nullptr, (BIU_FN)&countFinalizer, 0);
    REQUIRE(tmp != nullptr);
    biu_frame_push(&f.ctx, frame, 0, (biu_ptr)tmp);

    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(g_finalized == 0); // 仍在帧槽内 → 可达
    CHECK(biu_frame_read(&f.ctx, frame, 0) == (biu_ptr)tmp);

    biu_frame_pop(&f.ctx, frame, 0); // 抛出 → 不可达（帧本身仍挂着，但槽已清）
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(g_finalized == 1);
}

TEST_CASE("ExpLowering.OpSymbolAt", "[ExpLowering]")
{
    ExpFixture f;

    auto fullName = [](biu_ptr symbol) -> std::string {
        biu_ptr namePtr = biu_slot_ptr(((biu_object *)symbol)->body[BIU_SYMBOL_NAME_FIELD]);
        REQUIRE(namePtr != nullptr);
        biu_bytes *bytes = (biu_bytes *)namePtr;
        return std::string(reinterpret_cast<const char *>(bytes->value), bytes->size);
    };

    // builtin.Operator 的枚举顺序是固定约定（ops.h §8 的位置表）：按位置逐一取符号量，
    // 名字必须逐项对上——这是「按索引直取」这一优化的正确性锚点。
    // 数组下标即 biu_op_pos（BIU_OP_POS_INDEX … BIU_OP_POS_CONVERT）；长度由上界枚举给出。
    static const char *const expected[BIU_OP_POS_COUNT] = {
        "Index", "Neg", "LogicNot", "BitNot", "Mul", "Div", "Mod", "Add", "Sub",
        "ShiftLeft", "ShiftRight", "BitAnd", "BitXor", "BitOr",
        "LT", "LE", "GT", "GE", "EQ", "NEQ", "Compare", "Hash", "Convert",
    };
    for (size_t i = 0; i < (size_t)BIU_OP_POS_COUNT; ++i)
    {
        INFO("enumPos: " << i << " (" << expected[i] << ")");
        biu_ptr symbol = biu_op_symbol_at(&f.ctx, (biu_op_pos)i);
        REQUIRE(symbol != nullptr);
        CHECK(f.ctx.exception == nullptr);
        CHECK(fullName(symbol) == std::string("builtin.Operator.") + expected[i]);
        CHECK(((biu_object *)symbol)->extendType == BIU_SYMBOL_EXTEND_TYPE);
    }

    // GC×2：符号量归 builtin module 所有（经其 closure 可达）→ 仍可用；
    // 缓存的符号表指针（ctx->operatorSymbols）同样有效
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(fullName(biu_op_symbol_at(&f.ctx, BIU_OP_POS_ADD)) == "builtin.Operator.Add");

    // 越界 → NULL + 置错
    f.ctx.exception = nullptr;
    CHECK(biu_op_symbol_at(&f.ctx, BIU_OP_POS_COUNT) == nullptr); // 上界哨兵即越界
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_op_symbol_at(&f.ctx, (biu_op_pos)1000) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // builtin 未注册：缓存与解析路径都失效 → NULL + 置错
    f.ctx.exception = nullptr;
    f.ctx.builtins = nullptr;
    f.ctx.operatorSymbols = nullptr;
    CHECK(biu_op_symbol_at(&f.ctx, BIU_OP_POS_ADD) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// 2. MLIR 结构：帧容量（峰值）+ 槽位 push/pop 顺序 + 运算符符号
// ---------------------------------------------------------------------------
TEST_CASE("ExpLowering.MlirLiteral", "[ExpLowering]")
{
    // `1`：帧容量 = VAR_BASE + 1；int 构造 → push 0 → 语句收尾 pop 0
    auto module = generateModule(compileExample("demo_int"), "exp_demo.demo_int");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    // 入口：current → enter(1)；正常出口与表达式异常出口各一次 leave
    auto enters = callsOf(calls, "biu_frame_enter");
    REQUIRE(enters.size() == 1);
    REQUIRE(enters[0].operands.size() == 2);
    CHECK(constI64(enters[0].operands[1]) == 1);
    CHECK(countCalls(calls, "biu_frame_current") == 1);
    CHECK(countCalls(calls, "biu_frame_leave") == 2);
    // 入口块末尾现在是表达式异常 guard 分支；正常/异常出口块都以 func.return 收尾。
    unsigned returnBlocks = 0;
    for (mlir::Block &block : body.getParent()->getBlocks())
        if (!block.empty() && block.back().getName().getStringRef() == "func.return")
            ++returnBlocks;
    CHECK(returnBlocks == 2);

    // 求值：1 次 builtin.Int 构造 + 1 次 push + 1 次 pop（语句值被丢弃）
    CHECK(countCalls(calls, "biu_int_from_i64") == 1);
    CHECK(slotsOf(callsOf(calls, "biu_frame_push")) == std::vector<int64_t>{0});
    CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{0});
    CHECK(countCalls(calls, "biu_frame_read") == 0);
    CHECK(countCalls(calls, "biu_call_op_at") == 0);
}

TEST_CASE("ExpLowering.MlirExceptionGuard", "[ExpLowering]")
{
    // 表达式节点后的失败检查：biu_exception_pending → cf.cond_br → 函数异常出口；
    // 成功路径继续块可达，异常出口有前驱，所有非入口块都不悬空。
    const std::vector<std::u8string> ambient{u8"cap"};
    auto module = generateModule(compileSource("cap(1)\n"), "exp_demo.guard", ambient);
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);
    CHECK(countCalls(calls, "biu_exception_pending") > 0);
    CHECK(countCalls(calls, "biu_invoke") == 1);

    mlir::Block *exceptionBlock = nullptr;
    for (mlir::Block &block : body.getParent()->getBlocks())
        for (auto call : block.getOps<mlir::LLVM::CallOp>())
            if (auto attr = call.getCalleeAttr();
                attr && attr.getValue() == "biu_exception_rethrow")
                exceptionBlock = &block;
    REQUIRE(exceptionBlock != nullptr);

    bool guardBranchesToException = false;
    for (mlir::Block &block : body.getParent()->getBlocks())
    {
        if (auto *term = block.getTerminator())
            if (auto branch = mlir::dyn_cast<mlir::cf::CondBranchOp>(term))
                if (branch.getTrueDest() == exceptionBlock)
                    guardBranchesToException = true;
        if (&block != &body)
            CHECK(!block.hasNoPredecessors());
    }
    CHECK(guardBranchesToException);
    CHECK(mlir::succeeded(mlir::verify(*module)));
}

TEST_CASE("ExpLowering.MlirNestedSlots", "[ExpLowering]")
{
    // `1 + 2 * 3`：峰值 = max(1, 1 + max(1, 1+1)) = 3；先算右子树（乘）再算加法
    auto module = generateModule(compileExample("demo_nested"), "exp_demo.demo_nested");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    auto enters = callsOf(calls, "biu_frame_enter");
    REQUIRE(enters.size() == 1);
    CHECK(constI64(enters[0].operands[1]) == 3);

    CHECK(countCalls(calls, "biu_int_from_i64") == 3);
    // push：槽 0（1）→ 槽 1（2）→ 槽 2（3）→ 乘结果覆写槽 1 → 加结果覆写槽 0
    CHECK(slotsOf(callsOf(calls, "biu_frame_push")) == std::vector<int64_t>{0, 1, 2, 1, 0});
    // read：乘取 1、2；加取 0、1
    CHECK(slotsOf(callsOf(calls, "biu_frame_read")) == std::vector<int64_t>{1, 2, 0, 1});
    // pop：乘弹出右操作数 2；加弹出 1；语句收尾弹出结果 0
    CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{2, 1, 0});
    CHECK(countCalls(calls, "biu_call_op_at") == 2);
    CHECK(countCalls(calls, "biu_op_symbol_at") == 0); // 不取符号量：按索引直取

    // 运算符按**编译期常量索引**直取：模块里不再有任何运算符名字符串常量
    const std::string text = generateText(compileExample("demo_nested"), "exp_demo.demo_nested");
    CHECK(text.find("\"Mul\\00\"") == std::string::npos);
    CHECK(text.find("\"Add\\00\"") == std::string::npos);
    // 运算符槽位作为 i64 立即量传给 biu_call_op_at（取自共享枚举，非裸数字）
    const auto ops = callsOf(calls, "biu_call_op_at");
    REQUIRE(ops.size() == 2);
    CHECK(constI64(ops[0].operands[1]) == static_cast<int64_t>(BIU_OP_IDX_MUL));
    CHECK(constI64(ops[1].operands[1]) == static_cast<int64_t>(BIU_OP_IDX_ADD));
}

TEST_CASE("ExpLowering.MlirGroup", "[ExpLowering]")
{
    // `(1 + 2) * (3 - 4)`：括号透传（不占额外槽）——峰值仍为 3
    auto module = generateModule(compileExample("demo_group"), "exp_demo.demo_group");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    auto enters = callsOf(calls, "biu_frame_enter");
    REQUIRE(enters.size() == 1);
    CHECK(constI64(enters[0].operands[1]) == 3);
    CHECK(countCalls(calls, "biu_int_from_i64") == 4);
    CHECK(slotsOf(callsOf(calls, "biu_frame_push")) == std::vector<int64_t>{0, 1, 0, 1, 2, 1, 0});
    CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{1, 2, 1, 0});
    CHECK(countCalls(calls, "biu_call_op_at") == 3); // Add / Sub / Mul
}

TEST_CASE("ExpLowering.MlirCompare", "[ExpLowering]")
{
    // `1 < 2`：比较走 biu_compare（ops.h §6），符号仍按名解析
    auto module = generateModule(compileExample("demo_compare"), "exp_demo.demo_compare");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    auto enters = callsOf(calls, "biu_frame_enter");
    REQUIRE(enters.size() == 1);
    CHECK(constI64(enters[0].operands[1]) == 2);
    CHECK(countCalls(calls, "biu_compare") == 1);
    CHECK(countCalls(calls, "biu_call_op_at") == 0);
    CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{1, 0});

    // 比较符仍需符号量（比较协议以符号为入口），但符号按**位置 BIU_OP_POS_LT** 直取，
    // 不再有名字字符量
    const auto symbols = callsOf(calls, "biu_op_symbol_at");
    REQUIRE(symbols.size() == 1);
    CHECK(constI64(symbols[0].operands[1]) == static_cast<int64_t>(BIU_OP_POS_LT));
    const std::string text = generateText(compileExample("demo_compare"), "exp_demo.demo_compare");
    CHECK(text.find("\"LT\\00\"") == std::string::npos);
}

TEST_CASE("ExpLowering.MlirStatementSequence", "[ExpLowering]")
{
    // 多条语句复用槽位：峰值取各语句最大值（`1 + 2` → 2），帧容量只规划一次
    auto module = generateModule(compileExample("demo_stmts"), "exp_demo.demo_stmts");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    auto enters = callsOf(calls, "biu_frame_enter");
    REQUIRE(enters.size() == 1);
    CHECK(constI64(enters[0].operands[1]) == 2); // max(1, 1, 2) = 2

    // 3 条表达式语句 + 1 条 pass；每条语句都把结果弹出（槽 0 被反复使用）
    CHECK(countCalls(calls, "biu_int_from_i64") == 4); // 1、2、1、2
    CHECK(slotsOf(callsOf(calls, "biu_frame_push")) == std::vector<int64_t>{0, 0, 0, 1, 0});
    CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{0, 0, 1, 0});
}

// ---------------------------------------------------------------------------
// 3. 编译期错误：留空节点 / 字面量越界
// ---------------------------------------------------------------------------
TEST_CASE("ExpLowering.UnsupportedNodes", "[ExpLowering]")
{
    // 覆盖矩阵的留空项（docs/grammar/exp.md §9.4）：表达式可解析，但求值尚未实现。
    // Str 已落地；只剩 await / Range 两者。
    const std::vector<std::string> sources{
        "await 1\n", // Await：异步协议未定义
        "let a: Any = 1\nlet b: Any = 2\na + await b\n", // 右操作数 await 仍不可求值
        "1 : 2\n",   // Range：builtin.Range 未定义
    };
    for (const auto &text : sources)
    {
        INFO("source: " << text);
        CHECK_THROWS_WITH(generateText(compileSource(text), "test.mod"),
                          Catch::Matchers::ContainsSubstring("表达式求值尚未实现"));
    }
}

TEST_CASE("ExpLowering.StrLiteralErrors", "[ExpLowering]")
{
    // 字面量在编译期严格解码 / 校验 UTF-8
    for (const char *text : {"'\\uD800'\n", "'\\U00110000'\n", "'\\xFF'\n"})
    {
        INFO("source: " << text);
        CHECK_THROWS_WITH(generateText(compileSource(text), "test.mod"),
                          Catch::Matchers::ContainsSubstring("字符串字面量"));
    }
}

TEST_CASE("ExpLowering.UnsupportedForms", "[ExpLowering]")
{
    // 语法允许但语义留空的形态（docs/grammar/exp.md §9.7）
    CHECK_THROWS_WITH(generateText(compileSource("a[1, 2]\n"), "test.mod"),
                      Catch::Matchers::ContainsSubstring("多下标访问尚未实现"));
    CHECK_THROWS_WITH(generateText(compileSource("x{T = 2}\n"), "test.mod"),
                      Catch::Matchers::ContainsSubstring("具名类型实参尚未实现"));
}

TEST_CASE("ExpLowering.SuperCall", "[ExpLowering]")
{
    // super 是**编译器特殊函数**（docs/grammar/class.md §7.1）：未绑定时 `super(...)` 直接
    // 降级为 biu_super(ctx, calleeArg, type, 位置实参元组)，不构造 callee 值、不经 biu_invoke。
    auto countOf = [](const std::string &hay, const std::string &needle) {
        size_t n = 0;
        for (size_t at = hay.find(needle); at != std::string::npos;
             at = hay.find(needle, at + needle.size()))
            ++n;
        return n;
    };
    const std::string base =
        "class Base:\n"
        "    let x: Int = 1\n"
        "    def __init__(p: Any) -> Any:\n"
        "        return p\n";

    const std::string call = generateText(
        compileSource(base +
                      "class Derived:\n"
                      "    mixin(Base)\n"
                      "    def __init__(p: Any) -> Any:\n"
                      "        return super(Base, p)\n"),
        "exp_demo.super_call");
    CHECK(countOf(call, "llvm.call @biu_super(") == 1);
    CHECK(countOf(call, "llvm.call @biu_invoke") == 0);

    // 零额外实参：仍是一次 biu_super（位置实参元组为零长）
    const std::string none = generateText(
        compileSource(base +
                      "class D:\n"
                      "    mixin(Base)\n"
                      "    def __init__() -> Any:\n"
                      "        return super(Base)\n"),
        "exp_demo.super_none");
    CHECK(countOf(none, "llvm.call @biu_super(") == 1);

    // 编译期错误：缺类型实参 / 具名实参
    CHECK_THROWS_WITH(generateText(compileSource("class C:\n"
                                                 "    def __init__() -> Any:\n"
                                                 "        return super()\n"),
                                   "exp_demo.super_noarg"),
                      Catch::Matchers::ContainsSubstring("super 至少需要一个类型实参"));
    CHECK_THROWS_WITH(generateText(compileSource("class C:\n"
                                                 "    def __init__() -> Any:\n"
                                                 "        return super(t = 1)\n"),
                                   "exp_demo.super_named"),
                      Catch::Matchers::ContainsSubstring("super 不接受命名实参"));

    // 可遮蔽：用户定义了同名变量 → 回到普通调用（不再特判）
    const std::string shadow =
        generateText(compileSource("let super: Any = Int()\nsuper(1)\n"), "exp_demo.super_shadow");
    CHECK(countOf(shadow, "llvm.call @biu_super(") == 0);
    CHECK(countOf(shadow, "llvm.call @biu_invoke") >= 1);
}

TEST_CASE("ExpLowering.MlirRefMember", "[ExpLowering][ref]")
{
    // `ref(a.b)`：目标对象 a 只求值一次，成员名交给运行期构造器；getter/setter 由
    // biu_member_ref_new 内部创建（不再是「保持成员读」路径）。
    auto module = generateModule(compileSource("let r: Any = ref(a.b)\n"), "test.refmember", {u8"a"});
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    CHECK(countCalls(calls, "biu_member_ref_new") == 1);
    CHECK(countCalls(calls, "biu_ref_check") == 1);
    CHECK(countCalls(calls, "biu_get") == 0);

    const auto memberRefs = callsOf(calls, "biu_member_ref_new");
    REQUIRE(memberRefs.size() == 1);
    CHECK(memberRefs[0].operands.size() == 3); // ctx + 目标对象 + 成员名
    // 目标对象 Var 只读一次（类型约束 Any 是 builtin，不占 closure 读）。
    CHECK(countCalls(calls, "biu_closure_var_at") == 1);
}

TEST_CASE("ExpLowering.IntLiteralBig", "[ExpLowering]")
{
    // 超出 i64 的字面量不再是编译错误：走 biu_int_from_decimal（任意精度，§9.3）
    auto big = generateModule(compileSource("99999999999999999999\n"), "test.big");
    const auto bigCalls = collectCalls(initFuncBody(*big));
    CHECK(countCalls(bigCalls, "biu_int_from_decimal") == 1);
    CHECK(countCalls(bigCalls, "biu_int_from_i64") == 0);
    // 数字串（已剥 '_'）作为 module 级常量传入，长度即实参 2
    const auto decimalCalls = callsOf(bigCalls, "biu_int_from_decimal");
    REQUIRE(decimalCalls.size() == 1);
    REQUIRE(decimalCalls[0].operands.size() == 3);
    CHECK(constI64(decimalCalls[0].operands[2]) == 20);

    // 仍在 i64 内 → 走快路径（不付 GMP 代价）
    auto small = generateModule(compileSource("1000\n"), "test.small");
    const auto smallCalls = collectCalls(initFuncBody(*small));
    CHECK(countCalls(smallCalls, "biu_int_from_i64") == 1);
    CHECK(countCalls(smallCalls, "biu_int_from_decimal") == 0);

    // 示例程序 grammar_test/exp/demo_bigint.biu：同样是十进制慢路径
    auto example = generateModule(compileExample("demo_bigint"), "exp_demo.demo_bigint");
    const auto exampleCalls = collectCalls(initFuncBody(*example));
    CHECK(countCalls(exampleCalls, "biu_int_from_decimal") == 1);
    CHECK(countCalls(exampleCalls, "biu_int_from_i64") == 0);

    // 词法允许的 '_' 分隔符被忽略（1_000 = 1000）：剥掉后再判断
    auto underscore = generateModule(compileSource("1_000\n"), "test.underscore");
    const auto underscoreCalls = collectCalls(initFuncBody(*underscore));
    CHECK(countCalls(underscoreCalls, "biu_int_from_i64") == 1);
    const auto i64Calls = callsOf(underscoreCalls, "biu_int_from_i64");
    REQUIRE(i64Calls.size() == 1);
    CHECK(constI64(i64Calls[0].operands[1]) == 1000);

}

TEST_CASE("ExpLowering.ShortCircuitShape", "[ExpLowering]")
{
    // `a and b` / `a or b`：右侧求值放在显式 CFG 分支块中（表达式异常 guard 需要
    // 从分支内部跳到函数级异常目标，单块 scf.if 区域不再使用）；条件经 biu_bool_test 取
    // T / f 是 mock 模块变量 → 作为 ambientVars 下发给编译期作用域表（§9.8）
    const std::vector<std::u8string> shortScope{u8"T", u8"f"};
    for (const char *source : {"T and f()\n", "T or f()\n"})
    {
        INFO("source: " << source);
        auto module = generateModule(compileSource(source), "test.short", shortScope);
        mlir::Block &body = initFuncBody(*module);
        const auto calls = collectCalls(body);
        CHECK(countCalls(calls, "biu_bool_test") == 1);
        CHECK(countCalls(calls, "biu_bool_normalize") == 1);
        CHECK(countCalls(calls, "biu_bool_and") == 0); // 不再走急切入口
        CHECK(countCalls(calls, "biu_bool_or") == 0);
        // 右侧调用（f() → biu_invoke）必须位于非入口的 CFG 分支块中
        unsigned invokeBlocks = 0;
        for (mlir::Block &block : body.getParent()->getBlocks())
        {
            bool hasInvoke = false;
            block.walk([&](mlir::LLVM::CallOp call) {
                if (auto attr = call.getCalleeAttr(); attr && attr.getValue() == "biu_invoke")
                    hasInvoke = true;
            });
            if (hasInvoke)
            {
                ++invokeBlocks;
                CHECK(&block != &body);
            }
        }
        CHECK(invokeBlocks == 1);
        CHECK(countCalls(calls, "biu_invoke") == 1); // 整个函数体只有这一处（且已确认在分支内）
    }
}

// ---------------------------------------------------------------------------
// 4. JIT 真实执行
// ---------------------------------------------------------------------------
namespace
{
    std::unique_ptr<mlir::ExecutionEngine> makeEngine(mlir::ModuleOp module)
    {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();

        mlir::PassManager pm(module->getContext());
        // `and` / `or` 的短路分支是 scf.if：先落到 cf 分支，再整体转 LLVM 方言
        pm.addPass(mlir::createConvertSCFToCFPass());
        pm.addPass(mlir::createConvertToLLVMPass());
        REQUIRE(mlir::succeeded(pm.run(module)));
        REQUIRE(mlir::succeeded(mlir::verify(module)));

        // JIT 符号解析：显式注册生成代码引用的 runtime C 函数
        static std::map<std::string, void *> symbols{
            {"biu_import", reinterpret_cast<void *>(&biu_import)},
            {"biu_get", reinterpret_cast<void *>(&biu_get)},
            {"biu_bytes_new", reinterpret_cast<void *>(&biu_bytes_new)},
            {"biu_scope_define", reinterpret_cast<void *>(&biu_scope_define)},
            {"biu_scope_reserve", reinterpret_cast<void *>(&biu_scope_reserve)},
            // §8 栈帧与求值栈 + 运算符符号（docs/grammar/exp.md §9）
            {"biu_frame_current", reinterpret_cast<void *>(&biu_frame_current)},
            {"biu_frame_enter", reinterpret_cast<void *>(&biu_frame_enter)},
            {"biu_frame_leave", reinterpret_cast<void *>(&biu_frame_leave)},
            {"biu_frame_push", reinterpret_cast<void *>(&biu_frame_push)},
            {"biu_frame_read", reinterpret_cast<void *>(&biu_frame_read)},
            {"biu_frame_pop", reinterpret_cast<void *>(&biu_frame_pop)},
            // §9.8 变量按编译期位置直取（词法作用域）：closure 链 / 槽号直取 / builtin 下标
            {"biu_callee_closure", reinterpret_cast<void *>(&biu_callee_closure)},
            {"biu_closure_var_at", reinterpret_cast<void *>(&biu_closure_var_at)},
            {"biu_closure_parent", reinterpret_cast<void *>(&biu_closure_parent)},
            {"biu_frame_closure", reinterpret_cast<void *>(&biu_frame_closure)},
            {"biu_frame_open_closure", reinterpret_cast<void *>(&biu_frame_open_closure)},
            {"biu_builtin_var_at", reinterpret_cast<void *>(&biu_builtin_var_at)},
            // §7.2 变量定义与按槽读取（let / const，docs/grammar/var.md）
            {"biu_var_def", reinterpret_cast<void *>(&biu_var_def)},
            {"biu_frame_var_value", reinterpret_cast<void *>(&biu_frame_var_value)},
            // 求值入口
            {"biu_op_symbol_at", reinterpret_cast<void *>(&biu_op_symbol_at)},
            {"biu_call_op_at", reinterpret_cast<void *>(&biu_call_op_at)},
            {"biu_call_op_at_keep_ref", reinterpret_cast<void *>(&biu_call_op_at_keep_ref)},
            {"biu_ref_resolve", reinterpret_cast<void *>(&biu_ref_resolve)},
            {"biu_ref_new", reinterpret_cast<void *>(&biu_ref_new)},
            {"biu_member_ref_new", reinterpret_cast<void *>(&biu_member_ref_new)},
            {"biu_ref_assign", reinterpret_cast<void *>(&biu_ref_assign)},
            {"biu_int_from_i64", reinterpret_cast<void *>(&biu_int_from_i64)},
            {"biu_int_from_decimal", reinterpret_cast<void *>(&biu_int_from_decimal)},
            {"biu_str_from_utf8", reinterpret_cast<void *>(&biu_str_from_utf8)},
                {"biu_dict_put", reinterpret_cast<void *>(&biu_dict_put)},
                {"biu_dict_new", reinterpret_cast<void *>(&biu_dict_new)},
                {"biu_list_push", reinterpret_cast<void *>(&biu_list_push)},
                {"biu_list_new", reinterpret_cast<void *>(&biu_list_new)},
            {"biu_float_from_double", reinterpret_cast<void *>(&biu_float_from_double)},
            {"biu_compare", reinterpret_cast<void *>(&biu_compare)},
            // §9 求值支撑：元组 / Self / 函数类型 / 调用分派 / 真值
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
            // §12 迭代协议（docs/grammar/iter.md）：for 循环的三个原语
            {"biu_iter_new", reinterpret_cast<void *>(&biu_iter_new)},
            {"biu_iter_done", reinterpret_cast<void *>(&biu_iter_done)},
            {"biu_iter_next", reinterpret_cast<void *>(&biu_iter_next)},
            {"biu_module$init$builtin", reinterpret_cast<void *>(&BIU_MODULE_INIT_FN(builtin))},
        };

        mlir::ExecutionEngineOptions options;
        options.jitCodeGenOptLevel = llvm::CodeGenOptLevel::None;
        auto engine = mlir::ExecutionEngine::create(module, options);
        REQUIRE(static_cast<bool>(engine));
        if (!engine)
            return nullptr;
        // symbols 是 static 存储：不捕获（捕获它反而不必要且触发 C++20 警告）
        engine.get()->registerSymbols([](llvm::orc::MangleAndInterner interner) {
            llvm::orc::SymbolMap map;
            for (const auto &[name, addr] : symbols)
                map[interner(name)] = llvm::orc::ExecutorSymbolDef(llvm::orc::ExecutorAddr::fromPtr(addr),
                                                                   llvm::JITSymbolFlags::Exported);
            return map;
        });
        return std::move(*engine);
    }

    // 编译示例 → JIT → 调用 init 入口；返回 (返回值, 入口函数是否找到)
    biu_object *jitRunExample(ExpFixture &fixture, const std::string &name, bool asEntry = false)
    {
        AST finalAst = compileExample(name);
        auto module = generateModule(finalAst, "exp_demo." + name);
        auto engine = makeEngine(module.release());
        REQUIRE(engine != nullptr);

        const std::string symbol = "biu_module$init$exp_demo." + name;
        auto addr = engine->lookup(symbol);
        REQUIRE(static_cast<bool>(addr));
        auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());

        biu_object *mod = fixture.makeModuleShell("exp_demo." + name);
        // 默认按「被导入模块」调用（entryDepth=1），保留 ctx->exception 供既有错误测试断言；
        // asEntry=true 时走程序入口兜底（报告 + 清空）。
        fixture.ctx.entryDepth = asEntry ? 0 : 1;
        biu_ptr returned = fn(&fixture.ctx, (biu_ptr)mod, (biu_ptr)fixture.state->emptyTuple);
        fixture.ctx.entryDepth = 0;
        CHECK(returned == (biu_ptr)mod);
        return mod;
    }

    // 带 __op_table[Add]（索引 7）的测试类 + Add 实现（类方法调用：2 个实参）
    struct AddRecord
    {
        int calls = 0;
        biu_ptr arg0 = nullptr;
        biu_ptr arg1 = nullptr;
    };
    AddRecord g_add;

    biu_ptr mockAdd(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        biu_tuple *a = (biu_tuple *)args;
        ++g_add.calls;
        g_add.arg0 = (a != nullptr && a->size > 0) ? a->value[0] : nullptr;
        g_add.arg1 = (a != nullptr && a->size > 1) ? a->value[1] : nullptr;
        return biu_int_from_i64(ctx, 42); // 返回值类型不作要求（运算符结果由调用方决定）
    }

    // class（type → builtin.Class）+ __op_table[Add] = (Self, Any, implFn)
    biu_object *makeAddClass(ExpFixture &f)
    {
        biu_object *typeVarType = (biu_object *)f.builtinVar("TypeVar");
        biu_object *selfVar = createGCObject(f.state, /*pin=*/true, (biu_ptr)typeVarType, nullptr, 1);
        selfVar->extendType = BIU_TYPE_VAR_EXTEND_TYPE;

        // 函数描述对象（type_sys.md §2）：2 个 Any 参数
        biu_ptr anyT = f.builtinVar("Any");
        biu_tuple *params = createGCTuple(f.state, /*pin=*/true, 2 * BIU_PARAM_STRIDE);
        params->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "left");
        params->value[0 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyT;
        params->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "right");
        params->value[1 * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyT;

        biu_object *desc = createGCObject(f.state, /*pin=*/true, f.builtinVar("Func"), nullptr, 6);
        desc->extendType = BIU_FUNC_EXTEND_TYPE;
        object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)mkBytes(f.state, "Add"), FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_PTR_FIELD,
                         (biu_ptr)createGCNative(f.state, /*pin=*/true, (uintptr_t)&mockAdd), FIELD_TAG_COMMON);
        // body[4] 返回值约束（docs/runtime/call.md §4 第 9 步）：NULL = 严格 builtin.None，
        // 而 mockAdd 返回其它对象 → 显式声明 Any（夹具不关心返回类型）。
        object_set_field(desc, BIU_FUNC_RET_FIELD, anyT, FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)params, FIELD_TAG_COMMON);
        biu_object *implFn = createGCObject(f.state, /*pin=*/true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);

        // 运算符重载表（16 槽；索引 7 = Add，见 docs/grammar/exp.md §5.1）
        biu_tuple *table = createGCTuple(f.state, /*pin=*/true, BIU_OP_COUNT);
        biu_tuple *group = createGCTuple(f.state, /*pin=*/true, BIU_OP_IMPL_STRIDE);
        group->value[BIU_OP_IMPL_LEFT_OFF] = (biu_ptr)selfVar;
        group->value[BIU_OP_IMPL_RIGHT_OFF] = anyT;
        group->value[BIU_OP_IMPL_FUNC_OFF] = (biu_ptr)implFn;
        table->value[7] = (biu_ptr)group;

        biu_object *cls = createGCObject(f.state, /*pin=*/true, f.builtinVar("Class"), nullptr,
                                        BIU_CLASS_MEMBERS_BASE);
        cls->extendType = BIU_CLASS_EXTEND_TYPE;
        object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(f.state, "exp_demo.Op"), FIELD_TAG_COMMON);
        object_set_field(cls, BIU_CLASS_OP_TABLE_FIELD, (biu_ptr)table, FIELD_TAG_COMMON);
        return cls;
    }
} // namespace

TEST_CASE("ExpLowering.JitLiteralAndMember", "[ExpLowering]")
{
    ExpFixture f;
    biu_ptr callerFrameBefore = biu_frame_current(&f.ctx);

    // `1`：字面量求值成功、帧复原、无错误
    biu_object *mod = jitRunExample(f, "demo_int");
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_current(&f.ctx) == callerFrameBefore);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr); // 出口断链
    CHECK(biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]) == nullptr); // 未定义任何模块变量
}

TEST_CASE("ExpLowering.JitVarAndMember", "[ExpLowering]")
{
    ExpFixture f;
    biu_ptr callerFrameBefore = biu_frame_current(&f.ctx);

    // `import builtin` + `builtin.Int`：Var（模块变量取值）+ Member（类成员读取）真的执行
    biu_object *mod = jitRunExample(f, "demo_var_member");
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_current(&f.ctx) == callerFrameBefore);
    // import 绑定仍写入模块变量环境（表达式语句不改动它）：[0] 父 closure + 1 个变量
    biu_ptr varsPtr = biu_slot_ptr(mod->body[BIU_MODULE_VARS_FIELD]);
    REQUIRE(varsPtr != nullptr);
    CHECK(biu_slot_ptr(((biu_tuple *)varsPtr)->value[BIU_CLOSURE_PARENT_FIELD]) == nullptr); // 链根
    CHECK(((biu_tuple *)varsPtr)->size == (size_t)BIU_CLOSURE_VAR_BASE + 1);
}

TEST_CASE("ExpLowering.JitOperatorDispatch", "[ExpLowering]")
{
    // `x + x`：x 为带 __op_table[Add] 的测试类实例 → 生成代码经 biu_call_op_at 分派到
    // mock 实现，操作数取自帧槽（证明 push/pop 与运算符 lowering 端到端连通）
    ExpFixture f;
    g_add = AddRecord{};

    biu_object *cls = makeAddClass(f);
    biu_object *x = createGCObject(f.state, /*pin=*/true, (biu_ptr)cls, nullptr, 0);
    biu_object *mod = f.makeModuleShell("exp_demo.op");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "x"), (biu_ptr)x, /*isConst=*/false));
    REQUIRE(f.ctx.exception == nullptr);

    AST finalAst = compileSource("x + x\n");
    auto module = generateModule(finalAst, "exp_demo.op", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.op");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    f.ctx.entryDepth = 1;
    biu_ptr returned = fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    f.ctx.entryDepth = 0;

    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_add.calls == 1);                 // 一次 Add 分派
    CHECK(g_add.arg0 == (biu_ptr)x);         // 左操作数取自帧槽
    CHECK(g_add.arg1 == (biu_ptr)x);         // 右操作数取自帧槽
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr); // 帧已断链
}

TEST_CASE("ExpLowering.JitOperatorWithoutImpl", "[ExpLowering]")
{
    // `not 1`：LogicNot 是 builtin.Int **未重载**的运算符（规格明确的非目标）→ 运行期置错，
    // 但帧纪律仍完整（槽已 pop、帧已 leave 并复原 ctx->callerFrame）
    ExpFixture f;
    biu_ptr callerFrameBefore = biu_frame_current(&f.ctx);

    biu_object *mod = f.makeModuleShell("exp_demo.noimpl");
    AST finalAst = compileSource("not 1\n");
    auto module = generateModule(finalAst, "exp_demo.noimpl", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.noimpl");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    f.ctx.entryDepth = 1;
    biu_ptr returned = fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    f.ctx.entryDepth = 0;

    CHECK(returned == (biu_ptr)mod); // init 仍返回 callee
    CHECK(f.ctx.exception != nullptr);   // LogicNot 未重载 → 分派失败
    CHECK(biu_frame_current(&f.ctx) == callerFrameBefore);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr);
}

// ---------------------------------------------------------------------------
// 5. 本轮新增节点：Self / FuncType / FuncCall / TypeSpec / Is / And / Xor / Or
//    oracle: docs/grammar/exp.md §9.3-§9.5、ops.h §9
// ---------------------------------------------------------------------------
namespace
{
    // ---- 捕获函数 cap(x)：把实参对象记下来，供测试断言子表达式的求值结果 ----
    // 语言还没有变量定义/赋值语句，表达式的结果只能经「作为实参传给一个 mock 函数」
    // 或 ctx->exception 观察——cap 就是这条观察通道。
    biu_ptr g_captured = nullptr;
    int g_captureCalls = 0;

    biu_ptr mockCapture(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        biu_tuple *a = (biu_tuple *)args;
        ++g_captureCalls;
        g_captured = (a != nullptr && a->size > 0) ? a->value[0] : nullptr;
        return biu_int_from_i64(ctx, 0);
    }

    // ---- truthy()：短路用例的「右操作数」哨兵——返回 builtin.Bool.True 并计数 ----
    int g_truthyCalls = 0;

    biu_ptr mockTruthy(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        (void)args;
        ++g_truthyCalls;
        return biu_builtin_var(ctx, "True");
    }

    // ---- 两个参数的 mock：记录实参并返回 builtin.Int(42) ----
    struct TwoArgRecord
    {
        int calls = 0;
        size_t argCount = 0;
        biu_ptr arg0 = nullptr;
        biu_ptr arg1 = nullptr;
    };
    TwoArgRecord g_twoArg;

    biu_ptr mockTwoArg(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    {
        (void)callee;
        biu_tuple *a = (biu_tuple *)args;
        ++g_twoArg.calls;
        g_twoArg.argCount = a != nullptr ? a->size : 0;
        g_twoArg.arg0 = (a != nullptr && a->size > 0) ? a->value[0] : nullptr;
        g_twoArg.arg1 = (a != nullptr && a->size > 1) ? a->value[1] : nullptr;
        return biu_int_from_i64(ctx, 42);
    }

    // ---- 0 参数 mock：ref 测试用（docs/grammar/ref.md §5/§6）----
    //   mockInt42     → builtin.Int(42)（典型 getter）
    //   mockReturnNone → NULL（builtin.None；语义上「这个 ref 目前没有可写目标」）
    biu_ptr mockInt42(runtime_ctx *ctx, biu_ptr, biu_ptr) { return biu_int_from_i64(ctx, 42); }
    biu_ptr mockReturnNone(runtime_ctx *, biu_ptr, biu_ptr) { return nullptr; }

    // ---- 赋值语句（assign.md §3.3）的桩：setter 记录实参 / 函数返回预置的 ref ----
    biu_ptr g_refReturnValue = nullptr; // mockRefReturn 的返回值（一个 ref 对象）
    int g_refSetterCalls = 0;
    biu_ptr g_refSetterArg = nullptr;

    biu_ptr mockRefReturn(runtime_ctx *, biu_ptr, biu_ptr) { return g_refReturnValue; }
    biu_ptr mockRefSetterRecord(runtime_ctx *, biu_ptr, biu_ptr args)
    {
        ++g_refSetterCalls;
        biu_tuple *a = (biu_tuple *)args;
        g_refSetterArg = (a != nullptr && a->size > 0) ? a->value[0] : nullptr;
        return nullptr;
    }

    // 成员引用目标表达式单次求值：mock 返回预置目标对象并计数。
    biu_ptr g_memberRefTarget = nullptr;
    int g_memberRefTargetCalls = 0;
    biu_ptr mockMemberRefTarget(runtime_ctx *, biu_ptr, biu_ptr)
    {
        ++g_memberRefTargetCalls;
        return g_memberRefTarget;
    }

    // 函数对象（layout.md §5.1）：type → 函数描述对象（参数约束一律 Any），self 槽 NULL。
    // paramNames 的元素为 std::nullopt → 该参数无名字（位置实参）。
    biu_object *makeFuncObject(ExpFixture &f, const char *name,
                               const std::vector<std::optional<std::string>> &paramNames, BIU_FN fn)
    {
        biu_ptr anyT = f.builtinVar("Any");
        biu_tuple *params = createGCTuple(f.state, /*pin=*/true, paramNames.size() * BIU_PARAM_STRIDE);
        for (size_t i = 0; i < paramNames.size(); ++i)
        {
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_NAME_OFF] =
                paramNames[i].has_value() ? (biu_ptr)mkBytes(f.state, *paramNames[i]) : nullptr;
            params->value[i * BIU_PARAM_STRIDE + BIU_PARAM_TYPE_OFF] = anyT;
        }
        biu_object *desc = createGCObject(f.state, /*pin=*/true, f.builtinVar("Func"), nullptr, 6);
        desc->extendType = BIU_FUNC_EXTEND_TYPE;
        object_set_field(desc, BIU_FUNC_NAME_FIELD, (biu_ptr)mkBytes(f.state, name), FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_PTR_FIELD,
                         (biu_ptr)createGCNative(f.state, /*pin=*/true, (uintptr_t)fn), FIELD_TAG_COMMON);
        // body[4] 返回值约束（docs/runtime/call.md §4 第 9 步）：NULL = 严格 builtin.None；
        // 夹具的可调用对象返回任意值 → 显式声明 Any。
        object_set_field(desc, BIU_FUNC_RET_FIELD, anyT, FIELD_TAG_COMMON);
        object_set_field(desc, BIU_FUNC_ARG_DESC_FIELD, (biu_ptr)params, FIELD_TAG_COMMON);
        return createGCObject(f.state, /*pin=*/true, (biu_ptr)desc, nullptr, BIU_FUNC_OBJ_SIZE);
    }

    // 泛型 class G{T}：body[2] = 特化参数描述（1 项：名字 "T"、约束 Any）。
    // 无成员 → 成员索引表留空（TypeSpec 不需要实例化，故 biu_new 不参与）。
    biu_object *makeGenericClass(ExpFixture &f, const char *name)
    {
        biu_tuple *specDesc = createGCTuple(f.state, /*pin=*/true, BIU_PARAM_STRIDE);
        specDesc->value[BIU_PARAM_NAME_OFF] = (biu_ptr)mkBytes(f.state, "T");
        specDesc->value[BIU_PARAM_TYPE_OFF] = f.builtinVar("Any");
        biu_object *cls = createGCObject(f.state, /*pin=*/true, f.builtinVar("Class"), nullptr,
                                        BIU_CLASS_MEMBERS_BASE);
        cls->extendType = BIU_CLASS_EXTEND_TYPE;
        object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(f.state, name), FIELD_TAG_COMMON);
        object_set_field(cls, BIU_CLASS_SPEC_DESC_FIELD, (biu_ptr)specDesc, FIELD_TAG_COMMON);
        return cls;
    }

    // 编译任意源码 → JIT → 调用 init 入口（模块对象由调用方准备：可预置 scope 变量）
    biu_ptr jitRunSource(ExpFixture &fixture, const std::string &text, const std::string &moduleName,
                         biu_object *mod)
    {
        AST finalAst = compileSource(text);
        auto module = generateModule(finalAst, moduleName, moduleVarNames(mod));
        auto engine = makeEngine(module.release());
        REQUIRE(engine != nullptr);
        const std::string symbol = "biu_module$init$" + moduleName;
        auto addr = engine->lookup(symbol);
        REQUIRE(static_cast<bool>(addr));
        auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
        // 既有错误断言把这次直接调用视为「被导入模块」入口，保留 ctx->exception。
        fixture.ctx.entryDepth = 1;
        biu_ptr result = fn(&fixture.ctx, (biu_ptr)mod, (biu_ptr)fixture.state->emptyTuple);
        fixture.ctx.entryDepth = 0;
        return result;
    }

    bool isBytesWithText(biu_ptr p, const char *text)
    {
        if (p == nullptr || ((biu_object *)p)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)p;
        const size_t len = std::strlen(text);
        return b->size == len && std::memcmp(b->value, text, len) == 0;
    }
} // namespace

// ---- 5.1 运行期原语 ----
TEST_CASE("ExpLowering.PrimitiveTuple", "[ExpLowering]")
{
    ExpFixture f;

    // new：size 槽、槽位全 NULL（pin=false）
    biu_tuple *t = biu_tuple_new(&f.ctx, 3);
    REQUIRE(t != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(t->size == 3);
    CHECK(t->value[0] == nullptr);
    CHECK(t->value[2] == nullptr);

    // set：按序填槽
    biu_object *a = createGCObject(f.state, /*pin=*/false, nullptr, nullptr, 0);
    biu_object *b = createGCObject(f.state, /*pin=*/false, nullptr, nullptr, 0);
    biu_tuple_set(&f.ctx, (biu_ptr)t, 0, (biu_ptr)a);
    biu_tuple_set(&f.ctx, (biu_ptr)t, 2, (biu_ptr)b);
    CHECK(f.ctx.exception == nullptr);
    CHECK((biu_ptr)t->value[0] == (biu_ptr)a);
    CHECK(t->value[1] == nullptr);
    CHECK((biu_ptr)t->value[2] == (biu_ptr)b);

    // 越界 / 非元组 → 置错且不写
    f.ctx.exception = nullptr;
    biu_tuple_set(&f.ctx, (biu_ptr)t, 3, (biu_ptr)a);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    biu_tuple_set(&f.ctx, (biu_ptr)mkBytes(f.state, "x"), 0, (biu_ptr)a);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    biu_tuple_set(&f.ctx, nullptr, 0, (biu_ptr)a);
    CHECK(f.ctx.exception != nullptr);

    // 空元组合法（f() 的位置实参元组）
    f.ctx.exception = nullptr;
    biu_tuple *empty = biu_tuple_new(&f.ctx, 0);
    REQUIRE(empty != nullptr);
    CHECK(empty->size == 0);
    CHECK(f.ctx.exception == nullptr);

    // state 缺失 → 置错
    runtime_ctx noState{};
    CHECK(biu_tuple_new(&noState, 1) == nullptr);
    CHECK(noState.exception != nullptr);

    // 放进帧槽 → GC×2 存活（元素同样保活）
    biu_ptr frame = biu_frame_enter(&f.ctx, 1);
    REQUIRE(frame != nullptr);
    biu_frame_push(&f.ctx, frame, 0, (biu_ptr)t);
    GCCollect(f.state, nullptr);
    GCCollect(f.state, nullptr);
    CHECK(((biu_tuple *)biu_frame_read(&f.ctx, frame, 0))->size == 3);
    CHECK((biu_ptr)((biu_tuple *)biu_frame_read(&f.ctx, frame, 0))->value[0] == (biu_ptr)a);
    biu_frame_leave(&f.ctx, (biu_ptr)f.bottom);
}

TEST_CASE("ExpLowering.PrimitiveSelf", "[ExpLowering]")
{
    ExpFixture f;

    // Self = 不带名字的 type_var：type → builtin.TypeVar、extendType = TYPE_VAR、名字槽 NULL
    biu_ptr selfVar = biu_self_type_var(&f.ctx);
    REQUIRE(selfVar != nullptr);
    CHECK(f.ctx.exception == nullptr);
    biu_object *o = (biu_object *)selfVar;
    CHECK(o->extendType == BIU_TYPE_VAR_EXTEND_TYPE);
    CHECK((biu_ptr)o->type == f.builtinVar("TypeVar"));
    CHECK(o->size == 1);
    CHECK(biu_slot_ptr(o->body[BIU_TYPE_VAR_NAME_FIELD]) == nullptr);
    CHECK(biu_is_self_type(selfVar)); // 判定入口恒真

    // 每次构造都是新对象（占位符按出现处独立）
    biu_ptr another = biu_self_type_var(&f.ctx);
    REQUIRE(another != nullptr);
    CHECK(another != selfVar);
    CHECK(biu_is_self_type(another));

    // builtin 未注册 → NULL + 置错
    f.ctx.builtins = nullptr;
    CHECK(biu_self_type_var(&f.ctx) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("ExpLowering.PrimitiveFuncType", "[ExpLowering]")
{
    ExpFixture f;

    // 参数类型表 [Int]，返回类型 Int → 无实现的函数描述对象
    biu_tuple *params = biu_tuple_new(&f.ctx, 1);
    REQUIRE(params != nullptr);
    biu_tuple_set(&f.ctx, (biu_ptr)params, 0, f.builtinVar("Int"));
    biu_ptr funcType = biu_func_type_new(&f.ctx, (biu_ptr)params, f.builtinVar("Int"));
    REQUIRE(funcType != nullptr);
    CHECK(f.ctx.exception == nullptr);

    biu_object *desc = (biu_object *)funcType;
    CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
    CHECK((biu_ptr)desc->type == f.builtinVar("Func")); // 元类型
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_PTR_FIELD]) == nullptr);      // 无实现
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_SPEC_DESC_FIELD]) == nullptr); // 非泛型
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD]) == (biu_ptr)f.builtinVar("Int"));

    // 参数描述：1 组 stride-3；名字槽 NULL（参数无名称）、类型 = Int、默认值 NULL
    biu_ptr argDescPtr = biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]);
    REQUIRE(argDescPtr != nullptr);
    biu_tuple *argDesc = (biu_tuple *)argDescPtr;
    REQUIRE(argDesc->size == BIU_PARAM_STRIDE);
    CHECK(biu_slot_ptr(argDesc->value[BIU_PARAM_NAME_OFF]) == nullptr);
    CHECK(biu_slot_ptr(argDesc->value[BIU_PARAM_TYPE_OFF]) == (biu_ptr)f.builtinVar("Int"));
    CHECK(biu_slot_ptr(argDesc->value[BIU_PARAM_DEFAULT_OFF]) == nullptr);

    // 函数类型参与类型判定：与其自身恒等
    CHECK(biu_type_is_type(&f.ctx, funcType, funcType));

    // 空参数表 `{ -> c }`：参数描述为 0 组
    biu_tuple *none = biu_tuple_new(&f.ctx, 0);
    REQUIRE(none != nullptr);
    biu_ptr thunk = biu_func_type_new(&f.ctx, (biu_ptr)none, f.builtinVar("Int"));
    REQUIRE(thunk != nullptr);
    biu_ptr thunkArgDesc = biu_slot_ptr(((biu_object *)thunk)->body[BIU_FUNC_ARG_DESC_FIELD]);
    REQUIRE(thunkArgDesc != nullptr);
    CHECK(((biu_tuple *)thunkArgDesc)->size == 0);

    // 非法入参：参数表非元组 / 元素不是类型对象 / 返回类型不是类型对象
    f.ctx.exception = nullptr;
    CHECK(biu_func_type_new(&f.ctx, f.builtinVar("Int"), f.builtinVar("Int")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    biu_tuple *bogus = biu_tuple_new(&f.ctx, 1);
    biu_tuple_set(&f.ctx, (biu_ptr)bogus, 0, (biu_ptr)mkBytes(f.state, "not-a-type"));
    CHECK(biu_func_type_new(&f.ctx, (biu_ptr)bogus, f.builtinVar("Int")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_func_type_new(&f.ctx, (biu_ptr)none, (biu_ptr)mkBytes(f.state, "nope")) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("ExpLowering.PrimitiveInvoke", "[ExpLowering]")
{
    ExpFixture f;
    g_twoArg = TwoArgRecord{};

    // ① class（builtin.Int）→ biu_new：实例的 $impl 为零值载荷
    biu_tuple *noArgs = biu_tuple_new(&f.ctx, 0);
    REQUIRE(noArgs != nullptr);
    biu_ptr instance = biu_invoke(&f.ctx, f.builtinVar("Int"), (biu_ptr)noArgs, nullptr);
    REQUIRE(instance != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_int_is(&f.ctx, instance));
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, instance);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == 0); // Int() = 0

    // ② 函数对象 → biu_call：mock 收到 2 个位置实参，返回 builtin.Int(42)
    biu_object *fn = makeFuncObject(f, "f", {std::nullopt, std::nullopt}, &mockTwoArg);
    biu_tuple *args = biu_tuple_new(&f.ctx, 2);
    REQUIRE(args != nullptr);
    biu_ptr one = biu_int_from_i64(&f.ctx, 1);
    biu_ptr two = biu_int_from_i64(&f.ctx, 2);
    biu_tuple_set(&f.ctx, (biu_ptr)args, 0, one);
    biu_tuple_set(&f.ctx, (biu_ptr)args, 1, two);
    biu_ptr result = biu_invoke(&f.ctx, (biu_ptr)fn, (biu_ptr)args, nullptr);
    REQUIRE(result != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_twoArg.calls == 1);
    CHECK(g_twoArg.argCount == 2);
    CHECK(g_twoArg.arg0 == one);
    CHECK(g_twoArg.arg1 == two);
    const biu_int_impl *resultImpl = biu_int_impl_of(&f.ctx, result);
    REQUIRE(resultImpl != nullptr);
    REQUIRE(resultImpl->size == 1);
    CHECK(resultImpl->limbs[0] == 42);

    // ③ 非法 callee（非对象）→ 置错
    f.ctx.exception = nullptr;
    CHECK(biu_invoke(&f.ctx, (biu_ptr)mkBytes(f.state, "x"), (biu_ptr)noArgs, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("ExpLowering.PrimitiveBool", "[ExpLowering]")
{
    ExpFixture f;

    biu_ptr trueSym = f.builtinVar("True");
    biu_ptr falseSym = f.builtinVar("False");

    // is：实例 is 其 class → True；另一类的实例 → False
    biu_tuple *noArgs = biu_tuple_new(&f.ctx, 0);
    REQUIRE(noArgs != nullptr);
    biu_ptr instance = biu_invoke(&f.ctx, f.builtinVar("Int"), (biu_ptr)noArgs, nullptr);
    REQUIRE(instance != nullptr);
    CHECK(biu_bool_is_type(&f.ctx, instance, f.builtinVar("Int")) == trueSym);
    CHECK(f.ctx.exception == nullptr);
    biu_ptr bytes = (biu_ptr)mkBytes(f.state, "not-an-Int");
    CHECK(biu_bool_is_type(&f.ctx, bytes, f.builtinVar("Int")) == falseSym);
    // 元类型：class 对象 is builtin.Class → True
    CHECK(biu_bool_is_type(&f.ctx, f.builtinVar("Int"), f.builtinVar("Class")) == trueSym);

    // and / or / xor 真值表
    CHECK(biu_bool_and(&f.ctx, trueSym, trueSym) == trueSym);
    CHECK(biu_bool_and(&f.ctx, trueSym, falseSym) == falseSym);
    CHECK(biu_bool_and(&f.ctx, falseSym, falseSym) == falseSym);
    CHECK(biu_bool_or(&f.ctx, falseSym, trueSym) == trueSym);
    CHECK(biu_bool_or(&f.ctx, falseSym, falseSym) == falseSym);
    CHECK(biu_bool_xor(&f.ctx, trueSym, falseSym) == trueSym);
    CHECK(biu_bool_xor(&f.ctx, trueSym, trueSym) == falseSym);
    CHECK(biu_bool_xor(&f.ctx, falseSym, falseSym) == falseSym);
    CHECK(f.ctx.exception == nullptr);

    // 严格真值化：非 builtin.Bool 值（Int 实例 / NULL）→ 置错
    f.ctx.exception = nullptr;
    CHECK(biu_bool_and(&f.ctx, instance, trueSym) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_bool_or(&f.ctx, trueSym, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_bool_xor(&f.ctx, nullptr, nullptr) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    // builtin 未注册 → 置错（找不到 True / False 锚点）
    f.ctx.exception = nullptr;
    f.ctx.builtins = nullptr;
    CHECK(biu_bool_and(&f.ctx, trueSym, trueSym) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---- 5.2 MLIR 结构 ----
TEST_CASE("ExpLowering.MlirSelfAndFuncType", "[ExpLowering]")
{
    // `Self`：帧容量 1、一次 biu_self_type_var
    auto selfModule = generateModule(compileExample("demo_self"), "exp_demo.demo_self");
    mlir::Block &selfBody = initFuncBody(*selfModule);
    const auto selfCalls = collectCalls(selfBody);
    REQUIRE(callsOf(selfCalls, "biu_frame_enter").size() == 1);
    CHECK(constI64(callsOf(selfCalls, "biu_frame_enter")[0].operands[1]) == 1);
    CHECK(countCalls(selfCalls, "biu_self_type_var") == 1);
    CHECK(slotsOf(callsOf(selfCalls, "biu_frame_push")) == std::vector<int64_t>{0});
    CHECK(slotsOf(callsOf(selfCalls, "biu_frame_pop")) == std::vector<int64_t>{0});

    // `{Int -> Int}`：容量 = peak(参数)=1 + 1（参数类型元组）+ peak(返回)=1 = 3
    //（`Int` 是 builtin 导出变量，默认可见，无需 `import builtin`，见 §9.8）
    auto funcTypeModule = generateModule(compileExample("demo_func_type"), "exp_demo.demo_func_type");
    mlir::Block &funcTypeBody = initFuncBody(*funcTypeModule);
    const auto funcTypeCalls = collectCalls(funcTypeBody);
    CHECK(constI64(callsOf(funcTypeCalls, "biu_frame_enter")[0].operands[1]) == 3);
    CHECK(countCalls(funcTypeCalls, "biu_func_type_new") == 1);
    CHECK(countCalls(funcTypeCalls, "biu_tuple_new") == 1);
    CHECK(countCalls(funcTypeCalls, "biu_tuple_set") == 1);
}

TEST_CASE("ExpLowering.SelfMethodBodyLowering", "[ExpLowering]")
{
    // 声明点的 Self（顶层 def 的参数约束）仍产生无名 type_var；用户函数体中的 Self
    // 走当前函数对象上下文原语。
    const std::string source =
        "def f(x: Self) -> Any:\n"
        "    return x\n"
        "\n"
        "class C:\n"
        "    @classmethod\n"
        "    def m() -> Any:\n"
        "        return Self\n";
    auto module = generateModule(compileSource(source), "test.self_method_body");

    const auto initCalls = collectCalls(initFuncBody(*module));
    CHECK(countCalls(initCalls, "biu_self_type_var") == 1);
    CHECK(countCalls(initCalls, "biu_self_type_value") == 0);

    unsigned methodValueCalls = 0;
    unsigned defVarCalls = 0;
    for (auto fn : module->getBodyRegion().front().getOps<mlir::LLVM::LLVMFuncOp>())
    {
        if (fn.getBody().empty())
            continue; // runtime 函数声明没有函数体
        const auto calls = collectCalls(fn.getBody().front());
        methodValueCalls += countCalls(calls, "biu_self_type_value");
        defVarCalls += countCalls(calls, "biu_self_type_var");
    }
    CHECK(methodValueCalls == 1);
    CHECK(defVarCalls == 0);
}

TEST_CASE("ExpLowering.MlirFuncCallAndSpec", "[ExpLowering]")
{
    // `Int()`：callee 占 1 槽 + 空位置实参元组 1 槽 → 容量 2
    auto callModule = generateModule(compileExample("demo_func_call"), "exp_demo.demo_func_call");
    mlir::Block &callBody = initFuncBody(*callModule);
    const auto callCalls = collectCalls(callBody);
    CHECK(constI64(callsOf(callCalls, "biu_frame_enter")[0].operands[1]) == 2);
    CHECK(countCalls(callCalls, "biu_invoke") == 1);
    CHECK(countCalls(callCalls, "biu_tuple_new") == 1);
    REQUIRE(callsOf(callCalls, "biu_tuple_new").size() == 1);
    CHECK(constI64(callsOf(callCalls, "biu_tuple_new")[0].operands[1]) == 0); // 空实参表
    CHECK(countCalls(callCalls, "biu_tuple_set") == 0);

    // `Int{}`：TypeSpec → biu_type_spec（空实参元组）
    auto specModule = generateModule(compileExample("demo_type_spec"), "exp_demo.demo_type_spec");
    mlir::Block &specBody = initFuncBody(*specModule);
    const auto specCalls = collectCalls(specBody);
    CHECK(countCalls(specCalls, "biu_type_spec") == 1);
    CHECK(countCalls(specCalls, "biu_invoke") == 0);
    CHECK(constI64(callsOf(specCalls, "biu_tuple_new")[0].operands[1]) == 0);

    // `f(x = 1)`：具名实参 → 位置元组（空）+ 命名元组（2 槽：名字 + 值）
    // f 是 mock 模块变量 → 作为 ambientVars 下发给编译期作用域表（§9.8）
    const std::vector<std::u8string> namedScope{u8"f"};
    auto namedModule = generateModule(compileSource("f(x = 1)\n"), "test.named", namedScope);
    mlir::Block &namedBody = initFuncBody(*namedModule);
    const auto namedCalls = collectCalls(namedBody);
    CHECK(countCalls(namedCalls, "biu_invoke") == 1);
    CHECK(countCalls(namedCalls, "biu_tuple_new") == 2);
    CHECK(countCalls(namedCalls, "biu_tuple_set") == 2); // 名字 + 值
    // kwargs 实参非 NULL 常量（区别于无具名实参时的 llvm.mlir.zero）
    const auto invokes = callsOf(namedCalls, "biu_invoke");
    REQUIRE(invokes.size() == 1);
    REQUIRE(invokes[0].operands.size() == 4);
    CHECK(invokes[0].operands[3].getDefiningOp<mlir::LLVM::ZeroOp>() == nullptr);
}

TEST_CASE("ExpLowering.MlirIsAndLogic", "[ExpLowering]")
{
    // `1 < 2` 已由比较协议覆盖；本轮：`is` 走 biu_bool_is_type，逻辑三符走各自的布尔原语
    auto isModule = generateModule(compileExample("demo_is"), "exp_demo.demo_is");
    mlir::Block &isBody = initFuncBody(*isModule);
    const auto isCalls = collectCalls(isBody);
    CHECK(countCalls(isCalls, "biu_bool_is_type") == 1);
    CHECK(countCalls(isCalls, "biu_call_op_at") == 0); // 不是运算符重载路径
    CHECK(constI64(callsOf(isCalls, "biu_frame_enter")[0].operands[1]) == 2);

    auto logicModule = generateModule(compileExample("demo_logic"), "exp_demo.demo_logic");
    mlir::Block &logicBody = initFuncBody(*logicModule);
    const auto logicCalls = collectCalls(logicBody);
    CHECK(countCalls(logicCalls, "biu_bool_test") == 2);      // and / or 的真值条件
    CHECK(countCalls(logicCalls, "biu_bool_normalize") == 2); // 分支交出的右操作数
    CHECK(countCalls(logicCalls, "biu_bool_and") == 0);       // 短路不再走急切入口
    CHECK(countCalls(logicCalls, "biu_bool_or") == 0);
    CHECK(countCalls(logicCalls, "biu_bool_xor") == 1);
    // 三条语句各自把结果弹出：帧容量取峰值 = max(每句) = 2（builtin 变量占 1 槽，
    // 右操作数再占 1 槽）
    CHECK(constI64(callsOf(logicCalls, "biu_frame_enter")[0].operands[1]) == 2);
}

// ---- 5.3 JIT 真实执行（经 cap 捕获子表达式的结果对象）----
TEST_CASE("ExpLowering.JitSelf", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.self");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));

    biu_ptr returned = jitRunSource(f, "cap(Self)\n", "exp_demo.self", mod);
    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
    REQUIRE(g_captured != nullptr);
    CHECK(biu_is_self_type(g_captured)); // 不带名字的 type_var
    CHECK(((biu_object *)g_captured)->extendType == BIU_TYPE_VAR_EXTEND_TYPE);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr); // 帧已断链
}

TEST_CASE("ExpLowering.JitFuncType", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.ftype");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    // `Int` 是 builtin 的导出变量，默认可见（§9.8）——不需要 import，也不需要 mock 变量
    biu_ptr returned = jitRunSource(f, "cap({Int -> Int})\n", "exp_demo.ftype", mod);
    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(g_captured != nullptr);
    biu_object *desc = (biu_object *)g_captured;
    CHECK(desc->extendType == BIU_FUNC_EXTEND_TYPE);
    CHECK((biu_ptr)desc->type == f.builtinVar("Func"));
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_PTR_FIELD]) == nullptr); // 无实现
    CHECK(biu_slot_ptr(desc->body[BIU_FUNC_RET_FIELD]) == f.builtinVar("Int"));
    biu_ptr argDescPtr = biu_slot_ptr(desc->body[BIU_FUNC_ARG_DESC_FIELD]);
    REQUIRE(argDescPtr != nullptr);
    REQUIRE(((biu_tuple *)argDescPtr)->size == BIU_PARAM_STRIDE);
    CHECK(biu_slot_ptr(((biu_tuple *)argDescPtr)->value[BIU_PARAM_TYPE_OFF]) == f.builtinVar("Int"));
}

TEST_CASE("ExpLowering.JitFuncCallClass", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.new");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    // `Int()` → biu_invoke 走实例化分支：结果是 builtin.Int 实例、$impl 零值
    biu_ptr returned = jitRunSource(f, "cap(Int())\n", "exp_demo.new", mod);
    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(g_captured != nullptr);
    CHECK(biu_int_is(&f.ctx, g_captured));
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    CHECK(impl->size == 0);
}

TEST_CASE("ExpLowering.JitFuncCallNative", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    g_twoArg = TwoArgRecord{};
    biu_object *mod = f.makeModuleShell("exp_demo.call");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "f"),
                             (biu_ptr)makeFuncObject(f, "f", {std::nullopt, std::nullopt}, &mockTwoArg),
                             /*isConst=*/false));

    // `cap(f(1, 2))`：两层调用；f 的返回值（builtin.Int 42）成为 cap 的实参
    biu_ptr returned = jitRunSource(f, "cap(f(1, 2))\n", "exp_demo.call", mod);
    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_twoArg.calls == 1);
    CHECK(g_twoArg.argCount == 2);
    const biu_int_impl *arg0Impl = biu_int_impl_of(&f.ctx, g_twoArg.arg0);
    const biu_int_impl *arg1Impl = biu_int_impl_of(&f.ctx, g_twoArg.arg1);
    REQUIRE(arg0Impl != nullptr);
    REQUIRE(arg1Impl != nullptr);
    CHECK(arg0Impl->limbs[0] == 1);
    CHECK(arg1Impl->limbs[0] == 2);
    REQUIRE(g_captured != nullptr);
    const biu_int_impl *resultImpl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(resultImpl != nullptr);
    CHECK(resultImpl->limbs[0] == 42); // f 的返回值经栈传递到 cap
}

TEST_CASE("ExpLowering.JitFuncCallNamed", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    g_twoArg = TwoArgRecord{};
    biu_object *mod = f.makeModuleShell("exp_demo.named");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    // f 的第二个参数名为 "y"（供具名实参装配）
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "f"),
                             (biu_ptr)makeFuncObject(f, "f", {std::nullopt, std::string("y")}, &mockTwoArg),
                             /*isConst=*/false));

    // `cap(f(1, y = 2))`：命名实参经 kwargs 装配进最终参数对象
    biu_ptr returned = jitRunSource(f, "cap(f(1, y = 2))\n", "exp_demo.named", mod);
    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_twoArg.calls == 1);
    CHECK(g_twoArg.argCount == 2);
    const biu_int_impl *arg0Impl = biu_int_impl_of(&f.ctx, g_twoArg.arg0);
    const biu_int_impl *arg1Impl = biu_int_impl_of(&f.ctx, g_twoArg.arg1);
    REQUIRE(arg0Impl != nullptr);
    REQUIRE(arg1Impl != nullptr);
    CHECK(arg0Impl->limbs[0] == 1); // 位置实参
    CHECK(arg1Impl->limbs[0] == 2); // 具名实参 y = 2 落到第 2 个参数槽
}

TEST_CASE("ExpLowering.JitTypeSpecGeneric", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.spec");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    biu_object *generic = makeGenericClass(f, "exp_demo.G{T}");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "G"),
                             (biu_ptr)generic, /*isConst=*/false));
    // `cap(G{Int})`：泛型类 + 类型实参 → type_spec（层 0 实参 = Int，builtin 默认可见）
    biu_ptr returned = jitRunSource(f, "cap(G{Int})\n", "exp_demo.spec", mod);
    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(g_captured != nullptr);
    biu_object *spec = (biu_object *)g_captured;
    CHECK(spec->extendType == BIU_TYPE_SPEC_EXTEND_TYPE);
    CHECK(biu_slot_ptr(spec->body[BIU_TYPE_SPEC_RAW_FIELD]) == (biu_ptr)generic);
    biu_ptr layersPtr = biu_slot_ptr(spec->body[BIU_TYPE_SPEC_ARGS_FIELD]);
    REQUIRE(layersPtr != nullptr);
    biu_tuple *layers = (biu_tuple *)layersPtr;
    REQUIRE(layers->size == 1);
    biu_tuple *layer = (biu_tuple *)layers->value[0];
    REQUIRE(layer != nullptr);
    REQUIRE(layer->size == 1);
    CHECK(layer->value[0] == f.builtinVar("Int"));
}

TEST_CASE("ExpLowering.JitIsAndLogic", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.bool");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    // `Int` / `True` / `False` 都是 builtin 的导出变量，默认可见（§9.8）：不需要 import、
    // 也不需要把它们先定义成 mock 模块变量。

    // `is`：实例 is 其 class → builtin.Bool.True 符号量
    REQUIRE(jitRunSource(f, "cap(Int() is Int)\n", "exp_demo.bool", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == f.builtinVar("True"));

    // `is` 假：class 对象不是它自己实例的实例（右操作数是实例，不是类型）
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(Int is Int())\n", "exp_demo.bool", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == f.builtinVar("False"));

    // and / or / xor 真值（每条语句独立编译执行）
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(True and False)\n", "exp_demo.bool", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == f.builtinVar("False"));

    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(True xor True)\n", "exp_demo.bool", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == f.builtinVar("False"));

    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(False or True)\n", "exp_demo.bool", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == f.builtinVar("True"));

    // 严格真值化：`1 and 2` 运行期置错（不做隐式真值化）。不带 cap——错误不阻断
    // 后续原语执行，故 cap 仍会被调用到（实参为 NULL），此处只观察错误标志。
    f.ctx.exception = nullptr;
    REQUIRE(jitRunSource(f, "1 and 2\n", "exp_demo.bool", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception != nullptr);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr); // 帧仍已断链
}

TEST_CASE("ExpLowering.JitShortCircuit", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    g_truthyCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.short");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    // truthy()：返回 builtin.Bool.True，并计数——短路成立时它不该被调用
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "truthy"),
                             (biu_ptr)makeFuncObject(f, "truthy", {}, &mockTruthy),
                             /*isConst=*/false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "T"),
                             f.builtinVar("True"), /*isConst=*/true));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "F"),
                             f.builtinVar("False"), /*isConst=*/true));

    // `F and truthy()` → 短路：右操作数不求值，结果就是 F
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(F and truthy())\n", "exp_demo.short", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_truthyCalls == 0);
    CHECK(g_captured == f.builtinVar("False"));

    // `T and truthy()` → 不求值不行：右操作数被求值，结果取右（True）
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(T and truthy())\n", "exp_demo.short", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_truthyCalls == 1);
    CHECK(g_captured == f.builtinVar("True"));

    // `T or truthy()` → 短路：右操作数不求值，结果就是 T
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(T or truthy())\n", "exp_demo.short", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_truthyCalls == 1); // 未增加
    CHECK(g_captured == f.builtinVar("True"));

    // `F or truthy()` → 右操作数被求值，结果取右（True）
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(F or truthy())\n", "exp_demo.short", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_truthyCalls == 2);
    CHECK(g_captured == f.builtinVar("True"));

    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr); // 帧已断链
}

TEST_CASE("ExpLowering.PrimitiveIntDecimal", "[ExpLowering]")
{
    ExpFixture f;

    auto limbsOf = [&f](biu_ptr value) {
        std::vector<uint64_t> out;
        const biu_int_impl *impl = biu_int_impl_of(&f.ctx, value);
        REQUIRE(impl != nullptr);
        const size_t mag = impl->size < 0 ? (size_t)(-(int64_t)impl->size) : (size_t)impl->size;
        for (size_t i = 0; i < mag; ++i)
            out.push_back((uint64_t)impl->limbs[i]);
        return out;
    };

    // 零（含前导零）：规范零（size == 0）
    CHECK(limbsOf(biu_int_from_decimal(&f.ctx, "0", 1)).empty());
    CHECK(limbsOf(biu_int_from_decimal(&f.ctx, "0000", 4)).empty());
    CHECK(f.ctx.exception == nullptr);

    // 单 limb
    CHECK(limbsOf(biu_int_from_decimal(&f.ctx, "12345", 5)) == std::vector<uint64_t>{12345});
    // 前导零被吸收
    CHECK(limbsOf(biu_int_from_decimal(&f.ctx, "00012345", 8)) == std::vector<uint64_t>{12345});
    // 2^64 = 18446744073709551616 → limbs {0, 1}（算法正确性的关键回归）
    CHECK(limbsOf(biu_int_from_decimal(&f.ctx, "18446744073709551616", 20)) ==
          std::vector<uint64_t>{0, 1});
    // 30 位十进制（超出 i64）：与 i64 快路径在共同可表示处一致
    CHECK(limbsOf(biu_int_from_decimal(&f.ctx, "123456789012345678901234567890", 30)).size() == 2);
    CHECK(f.ctx.exception == nullptr);

    // 非法入参：空串 / 非数字 / NULL
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "", 0) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "12a4", 4) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, "-1", 2) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK(biu_int_from_decimal(&f.ctx, nullptr, 3) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("ExpLowering.JitBigIntLiteral", "[ExpLowering]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.big");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));

    // `18446744073709551616`（= 2^64，超出 i64）→ limbs {0, 1}
    REQUIRE(jitRunSource(f, "cap(18446744073709551616)\n", "exp_demo.big", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(g_captured != nullptr);
    CHECK(biu_int_is(&f.ctx, g_captured));
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    REQUIRE(impl->size == 2);
    CHECK(impl->limbs[0] == 0);
    CHECK(impl->limbs[1] == 1);

    // 小字面量仍走 i64 快路径，语义一致
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(42)\n", "exp_demo.big", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    const biu_int_impl *small = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(small != nullptr);
    REQUIRE(small->size == 1);
    CHECK(small->limbs[0] == 42);

    // 零
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "cap(0)\n", "exp_demo.big", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    const biu_int_impl *zero = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(zero != nullptr);
    CHECK(zero->size == 0);
}

// ---------------------------------------------------------------------------
// 6. 调试信息（docs/compile.md §11）：源码位置 / DISubprogram / LLVM DWARF 元数据
// ---------------------------------------------------------------------------

namespace
{
    // 全部 op 的 Location 是否为 UnknownLoc（扫描整个函数 region，含嵌套区域）
    bool allLocsUnknown(mlir::Block &body)
    {
        bool allUnknown = true;
        auto check = [&allUnknown](mlir::Operation *op) {
            if (!mlir::isa<mlir::UnknownLoc>(op->getLoc()))
                allUnknown = false;
        };
        if (mlir::Region *region = body.getParent())
            region->walk(check);
        else
            body.walk(check);
        return allUnknown;
    }

    // 递归收集 AST 里所有节点（含 $IR 的 token 子节点不取——只看 AST）
    void collectAstNodes(const AST &node, std::vector<const AST *> &out)
    {
        out.push_back(&node);
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                collectAstNodes(std::get<AST>(sub), out);
    }

    // $IR → convert-to-llvm → LLVM IR 文本（DWARF 元数据断言的探针）
    std::string llvmIrText(mlir::ModuleOp module)
    {
        mlir::PassManager pm(module->getContext());
        pm.addPass(mlir::createConvertSCFToCFPass());
        pm.addPass(mlir::createConvertToLLVMPass());
        REQUIRE(mlir::succeeded(pm.run(module)));
        llvm::LLVMContext llvmCtx;
        std::unique_ptr<llvm::Module> llvmModule = mlir::translateModuleToLLVMIR(module, llvmCtx);
        REQUIRE(llvmModule != nullptr);
        std::string text;
        llvm::raw_string_ostream os(text);
        llvmModule->print(os, nullptr);
        return os.str();
    }
}

TEST_CASE("DebugInfo.PositionsFilled", "[DebugInfo]")
{
    // 位置补齐（parser.hpp 的 fillMissingPositions + parseTopLevel 的继承）：最终 $IR 树
    // 里不存在 {0,0} 节点——$IR/module 与两个 $IR/func 过去都没有位置。
    // 这里刻意用一条 `import builtin`：`$IR/import` 及其 import_pkg/seg/bind 载荷也是需要
    // 位置的节点，被本用例的整树遍历覆盖（不是「必须 import 才能用 builtin」——builtin
    // 导出变量默认可见，见 §9.8）。
    ExpFixture f;
    const AST tree = compileSource("import builtin\n1\n");

    std::vector<const AST *> nodes;
    collectAstNodes(tree, nodes);
    REQUIRE(nodes.size() > 4);
    for (const AST *node : nodes)
    {
        INFO("rule: " << irRuleName(node->rule) << " subId: " << node->subId);
        CHECK(node->position.row >= 1);
        CHECK(node->position.col >= 1);
        REQUIRE(node->filename != nullptr);
        CHECK(!node->filename->empty());
    }

    // 树根（$IR/module）与两个入口（$IR/func subId 0/1）都有真实位置
    CHECK(tree.rule == RuleKey{IR_RULE_SET, u8"module"});
    CHECK(tree.position.row == 1);
    size_t funcCount = 0;
    for (const AST *node : nodes)
        if (node->rule == RuleKey{IR_RULE_SET, u8"func"})
        {
            ++funcCount;
            CHECK(node->position.row >= 1);
        }
    CHECK(funcCount == 2);
}

TEST_CASE("DebugInfo.MlirLocations", "[DebugInfo]")
{
    // `1 + 2`：语义调用带 FileLineColLoc，行列取自源码（1 在第 1 列、2 在第 5 列）
    auto module = generateModule(compileSource("1 + 2\n"), "test.dbg");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    const auto frameCalls = callsOf(calls, "biu_frame_push");
    REQUIRE(!frameCalls.empty());
    for (const auto &call : frameCalls)
    {
        auto fileLoc = mlir::dyn_cast<mlir::FileLineColLoc>(call.loc);
        REQUIRE(fileLoc != nullptr);
        CHECK(fileLoc.getFilename().getValue() == "test.biu");
        CHECK(fileLoc.getLine() == 1);
    }

    // 加法分派（biu_call_op_at）落在运算符所在行；操作数取其自身位置
    const auto opCalls = callsOf(calls, "biu_call_op_at");
    REQUIRE(opCalls.size() == 1);
    auto opLoc = mlir::dyn_cast<mlir::FileLineColLoc>(opCalls[0].loc);
    REQUIRE(opLoc != nullptr);
    CHECK(opLoc.getLine() == 1);

    // 整数字面量的调用位置：左操作数第 1 列、右操作数第 5 列
    const auto intCalls = callsOf(calls, "biu_int_from_i64");
    REQUIRE(intCalls.size() == 2);
    auto leftLoc = mlir::dyn_cast<mlir::FileLineColLoc>(intCalls[0].loc);
    auto rightLoc = mlir::dyn_cast<mlir::FileLineColLoc>(intCalls[1].loc);
    REQUIRE(leftLoc != nullptr);
    REQUIRE(rightLoc != nullptr);
    CHECK(leftLoc.getColumn() == 1);
    CHECK(rightLoc.getColumn() == 5);
}

TEST_CASE("DebugInfo.MlirFuncSubprogram", "[DebugInfo]")
{
    // 函数自身的 Location 带 DISubprogramAttr —— MLIR 文档化的行表前提
    auto module = generateModule(compileSource("1\n"), "test.dbg");
    unsigned checked = 0;
    for (auto func : module->getOps<mlir::func::FuncOp>())
    {
        auto fused = mlir::dyn_cast<mlir::FusedLoc>(func.getLoc());
        REQUIRE(fused != nullptr);
        auto subprogram = mlir::dyn_cast<mlir::LLVM::DISubprogramAttr>(fused.getMetadata());
        REQUIRE(subprogram != nullptr);
        CHECK(subprogram.getCompileUnit() != nullptr);
        CHECK(subprogram.getFile().getName().getValue() == "test.biu");
        CHECK(subprogram.getLine() >= 1);      // 绝不 line 0（DWARF 里 0 = 无行号）
        CHECK(subprogram.getScopeLine() >= 1);
        CHECK(static_cast<bool>(subprogram.getSubprogramFlags() &
                                mlir::LLVM::DISubprogramFlags::Definition));
        CHECK(subprogram.getName().getValue() == func.getSymName());
        // 位置数组里保留原始 FileLineColLoc（行表逐指令定位用）
        REQUIRE(fused.getLocations().size() == 1);
        CHECK(mlir::isa<mlir::FileLineColLoc>(fused.getLocations().front()));
        ++checked;
    }
    CHECK(checked == 2); // init 与 macro 两个入口都有（macro 入口过去是 {0,0}）
}

TEST_CASE("DebugInfo.MlirTextLocations", "[DebugInfo]")
{
    // 生成的 MLIR 文本带 loc("test.biu":行:列)；模块头也带根位置。
    // 位置与 DI 元数据挂在 Location 上，`OpPrintingFlags::enableDebugInfo()` 才会打印
    //（等价 `mlir-opt -mlir-print-debuginfo`）——默认 flags 只打印 op 结构。
    auto module = generateModule(compileSource("1 + 2\n"), "test.dbg");
    REQUIRE(module);
    std::string text;
    llvm::raw_string_ostream os(text);
    mlir::OpPrintingFlags flags;
    flags.enableDebugInfo();
    module->print(os, flags);
    os.flush();
    CHECK(text.find("loc(\"test.biu\":1:5)") != std::string::npos);
    CHECK(text.find("llvm.di_subprogram") != std::string::npos);
    CHECK(text.find("llvm.di_compile_unit") != std::string::npos);
}

TEST_CASE("DebugInfo.LlvmDwarf", "[DebugInfo]")
{
    // 三行源码 → LLVM IR 里出现真实行号的 !DILocation（行表 = DWARF 的唯一输入）
    auto module = generateModule(compileSource("1\n2\n1 + 2\n"), "test.dbg");
    const std::string ir = llvmIrText(*module);

    INFO(ir);
    CHECK(ir.find("!DICompileUnit(") != std::string::npos);
    CHECK(ir.find("!DIFile(filename: \"test.biu\"") != std::string::npos);
    CHECK(ir.find("!DISubprogram(name: \"biu_module$init$test.dbg\"") != std::string::npos);
    CHECK(ir.find("!DILocation(line: 3") != std::string::npos); // 第 3 行的 `1 + 2`
    CHECK(ir.find("!DILocation(line: 1") != std::string::npos); // 第 1 行
    CHECK(ir.find("!dbg !") != std::string::npos);
    // 每行都出现：三行源码各自留下行表项
    CHECK(ir.find("!DILocation(line: 2") != std::string::npos);
}

TEST_CASE("DebugInfo.Disabled", "[DebugInfo]")
{
    // emitDebugInfo = false → 全部 UnknownLoc、无任何 DI 元数据（等价旧行为）
    const AST tree = compileSource("1\n");
    auto module = generateIR(mlirContext(), tree, u8"test.dbg", /*emitDebugInfo=*/false);
    REQUIRE(module);
    mlir::Block &body = initFuncBody(*module);
    CHECK(allLocsUnknown(body));
    for (auto func : module->getOps<mlir::func::FuncOp>())
        CHECK(mlir::isa<mlir::UnknownLoc>(func.getLoc()));
    CHECK(llvmIrText(*module).find("!DICompileUnit(") == std::string::npos);
}

// ---------------------------------------------------------------------------
// 7. 词法作用域与变量位置分配（docs/grammar/exp.md §9.8）
//
// 编译期解析出位置，运行期按槽号 O(1) 直取——生成代码里不再出现变量名字符串，
// 也不再调用 biu_get（那是成员访问 a.b 的路径，不是词法作用域）。
// ---------------------------------------------------------------------------
TEST_CASE("ExpLowering.MlirVarDirect", "[ExpLowering]")
{
    // demo_var_member 是 `grammar_test/exp/` 里**唯一保留 `import builtin` 的示例**——它
    // 演示的正是「导入的模块按名绑定为模块变量」+ 成员读取，import 在这里是主题而非噪声
    // （其余示例只用到 builtin 导出变量，已改为默认可见的直接引用，见 §9.8）。
    // `builtin.Int`：Var 走 biu_callee_closure + biu_closure_var_at，下标是编译期常量 0
    //（该 import 的首个绑定占模块 closure 槽 0）
    auto module = generateModule(compileExample("demo_var_member"), "test.vardirect");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    CHECK(countCalls(calls, "biu_callee_closure") == 1);  // builtin = 槽 0，无父跳转
    CHECK(countCalls(calls, "biu_closure_var_at") == 1);
    CHECK(countCalls(calls, "biu_closure_parent") == 0);   // depth 0，无需走父链
    // 名字只在编译期：Var 不再构造名字 bytes、不再按名查（Member 仍走 biu_get）
    CHECK(countCalls(calls, "biu_get") == 1);              // 仅 `builtin.Int` 的成员读取
    REQUIRE(callsOf(calls, "biu_closure_var_at").size() == 1);
    CHECK(constI64(callsOf(calls, "biu_closure_var_at")[0].operands[2]) == 0); // 槽号立即量
    // 文本层确认：没有任何变量名字符串出现在调用实参里
    const std::string text = generateText(compileExample("demo_var_member"), "test.vardirect");
    CHECK(text.find("biu_closure_var_at") != std::string::npos);
    CHECK(text.find("biu_get") != std::string::npos); // 仅成员读取
}

TEST_CASE("ExpLowering.MlirBuiltinDefault", "[ExpLowering]")
{
    // 不 import：`True and False` 直接引用 builtin 导出变量（默认可见，§9.8）
    // → biu_builtin_var_at(下标)，下标即 biu_builtin_var_index 常量
    auto module = generateModule(compileExample("demo_builtin_default"), "test.btdefault");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    CHECK(countCalls(calls, "biu_callee_closure") == 0); // 未走 closure 链
    CHECK(countCalls(calls, "biu_closure_var_at") == 0);
    CHECK(countCalls(calls, "biu_get") == 0);            // 也无名字查找
    const auto at = callsOf(calls, "biu_builtin_var_at");
    REQUIRE(at.size() == 2);
    CHECK(constI64(at[0].operands[1]) == (int64_t)BIU_BUILTIN_TRUE);
    CHECK(constI64(at[1].operands[1]) == (int64_t)BIU_BUILTIN_FALSE);
    CHECK(countCalls(calls, "biu_bool_and") == 0);       // and 走短路（scf.if），非急切入口
}

TEST_CASE("ExpLowering.VarUndefined", "[ExpLowering]")
{
    // 三级查找全部未命中 → 编译期报错（不再拖到运行期置 ctx->exception）
    const AST tree = compileSource("undefined_name\n");
    CHECK_THROWS_WITH(generateText(tree, "test.undef"),
                      Catch::Matchers::ContainsSubstring("未定义的标识符「undefined_name」"));
    // 未产出 MLIR：错误在 generateIR 内部抛出（调用方拿不到 ModuleOp）
    CHECK_THROWS_AS(generateModule(compileSource("undefined_name\n"), "test.undef"), std::runtime_error);

    // builtin 名字默认可见 → 不报错；模块作用域变量名（ambientVars）→ 不报错
    CHECK_NOTHROW(generateText(compileSource("True\n"), "test.undef"));
    CHECK_NOTHROW(generateText(compileSource("cap\n"), "test.undef", {u8"cap"}));
    CHECK_THROWS_WITH(generateText(compileSource("cap\n"), "test.undef"),
                      Catch::Matchers::ContainsSubstring("未定义的标识符「cap」"));
}

TEST_CASE("ExpLowering.JitIntArithmetic", "[ExpLowering]")
{
    // 真实 builtin.Int 运算符的 JIT 端到端：模块级 let 绑定算术 / 位运算 / 移位 / 比较结果，
    // 执行后从 module closure 读取并与手算 / mpz oracle 对照（docs/runtime/bigint.md §10）。
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_int_ops");
    CHECK(f.ctx.exception == nullptr);

    auto checkDecimal = [&](const char *name, const char *expectedDecimal) {
        biu_ptr value = moduleVarRaw(mod, name);
        REQUIRE(value != nullptr);
        const biu_int_impl *impl = biu_int_impl_of(&f.ctx, value);
        REQUIRE(impl != nullptr);
        mpz_t actual;
        mpz_init(actual);
        const size_t m = impl->size < 0 ? (size_t)(-(int64_t)impl->size) : (size_t)impl->size;
        if (m != 0)
        {
            mpz_import(actual, m, -1, sizeof(mp_limb_t), 0, 0, impl->limbs);
            if (impl->size < 0)
                mpz_neg(actual, actual);
        }
        mpz_t expected;
        mpz_init_set_str(expected, expectedDecimal, 10);
        INFO(name);
        CHECK(mpz_cmp(actual, expected) == 0);
        mpz_clear(actual);
        mpz_clear(expected);
    };

    checkDecimal("sum", "7");                                              // 1 + 2 * 3
    checkDecimal("carry", "18446744073709551616");                         // 2^64
    checkDecimal("neg", "-3");                                             // 截断向零
    checkDecimal("rem", "-1");                                             // 余数符号随被除数
    checkDecimal("bits", "1180591620717411303427");                        // 2^70 + 3
    checkDecimal("shifted", "-4");                                         // 算术右移

    // 比较结果存放在模块 closure 里，必须是 builtin.Bool.True 符号量
    biu_ptr cmp = moduleVarRaw(mod, "cmp");
    biu_ptr eq = moduleVarRaw(mod, "eq");
    REQUIRE(cmp != nullptr);
    REQUIRE(eq != nullptr);
    CHECK(cmp == f.builtinVar("True"));
    CHECK(eq == f.builtinVar("True"));

    // 既有示例的真实 Int 分派路径同样不应再报错（`1 + 2 * 3` / `1 < 2`）
    CHECK(f.ctx.exception == nullptr);
    ExpFixture f2;
    (void)jitRunExample(f2, "demo_nested");
    CHECK(f2.ctx.exception == nullptr);
    ExpFixture f3;
    (void)jitRunExample(f3, "demo_compare");
    CHECK(f3.ctx.exception == nullptr);
}

TEST_CASE("ExpLowering.JitBuiltinDefault", "[ExpLowering]")
{
    // 不 import 也能取到 builtin 对象：`True` 就是 builtin.Bool.True 那一个符号量
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.btdefault");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    // cap 是宿主预置的模块变量 → 作为 ambientVars 下发（§9.8）
    const std::vector<std::u8string> ambient = moduleVarNames(mod);

    AST tree = compileSource("cap(True)\n");
    auto module = generateModule(tree, "exp_demo.btdefault", ambient);
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.btdefault");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    REQUIRE(fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple) == (biu_ptr)mod);

    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
    CHECK(g_captured == f.builtinVar("True")); // 未 import，直接是 builtin 的符号量
}

TEST_CASE("ExpLowering.JitModuleVarIndex", "[ExpLowering]")
{
    // 两次 import 绑定同序排列：编译期下标必须与运行期 biu_scope_define 追加顺序一致
    // → 读第二个绑定 `B.Int` 拿到 B 那个模块对象的成员
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.idx");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "A"),
                             (biu_ptr)createGCObject(f.state, true, nullptr, nullptr, 2) /* 假模块 */,
                             /*isConst=*/false));
    biu_object *second = createGCObject(f.state, true, nullptr, nullptr, 2);
    second->extendType = BIU_MODULE_EXTEND_TYPE;
    object_set_field(second, BIU_MODULE_NAME_FIELD, (biu_ptr)mkBytes(f.state, "exp_demo.B"),
                     FIELD_TAG_COMMON);
    // 第二个绑定自己也有一份变量环境（提供成员 `Int`）
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)second, (biu_ptr)mkBytes(f.state, "Int"),
                             (biu_ptr)f.builtinVar("Int"), /*isConst=*/false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "B"),
                             (biu_ptr)second, /*isConst=*/false));
    const std::vector<std::u8string> ambient = moduleVarNames(mod);
    REQUIRE(ambient.size() == 3); // cap / A / B

    // `B.Int`：B 是槽 2 → 取到 second 的 Int
    AST tree = compileSource("cap(B.Int)\n");
    auto module = generateModule(tree, "exp_demo.idx", ambient);
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);
    // 两个 Var：`cap`（槽 0）与 `B`（槽 2）——都是编译期常量下标
    const auto varAt = callsOf(calls, "biu_closure_var_at");
    REQUIRE(varAt.size() == 2);
    CHECK(constI64(varAt[0].operands[2]) == 0); // cap
    CHECK(constI64(varAt[1].operands[2]) == 2); // B

    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.idx");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    REQUIRE(fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == f.builtinVar("Int")); // 第二个绑定的成员，不是第一个
}

// ---------------------------------------------------------------------------
// 变量定义与初始化语句（docs/grammar/var.md §5/§6）——代码生成与真实执行
// 文法 / 语义 / $IR 结构 / 运行期原语的单元测试见 test/var_test.cpp（`[var]`）。
// ---------------------------------------------------------------------------
TEST_CASE("ExpLowering.MlirVarDef", "[ExpLowering][var]")
{
    // 文件根 block 的 `let` / `const` 是**模块级**变量 → 落模块 closure
    // （biu_scope_var_def），**不占帧槽**（docs/grammar/var.md §2/§6）。
    // **约束必写**（var.md §1）→ 类型实参来自**源码表达式**（求值栈读回），
    // 不再是 `biu_builtin_var_at(Any)` 兜底（那条只对宿主手写的 $IR 生效）。
    {
        auto module = generateModule(compileSource("let a: Any = 1\n"), "test.vardef");
        mlir::Block &body = initFuncBody(*module);
        const auto calls = collectCalls(body);

        // 帧容量 = 求值栈峰值 2 + 帧变量 0（类型 1 槽 + 初始化从下一槽起；模块级变量不进帧）
        REQUIRE(callsOf(calls, "biu_frame_enter").size() == 1);
        CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == (int64_t)(2 + 0));
        CHECK(countCalls(calls, "biu_var_def") == 0); // 帧路径不用

        const auto defs = callsOf(calls, "biu_scope_var_def");
        REQUIRE(defs.size() == 1);
        // 实参：(ctx, callee=模块对象, name, type, value, isConst)
        CHECK(defs[0].operands[1] == body.getArgument(1));                          // callee
        CHECK(defs[0].operands[2].getDefiningOp<mlir::LLVM::CallOp>() != nullptr);  // 名字 bytes
        auto isConstOp = defs[0].operands[5].getDefiningOp<mlir::LLVM::ConstantOp>();
        REQUIRE(isConstOp != nullptr);
        CHECK(mlir::cast<mlir::IntegerAttr>(isConstOp->getAttr("value")).getUInt() == 0); // let

        // 类型实参 = 源码写的 `Any`（求值栈槽 0 读回），不是 Any 兜底
        auto typeCall = defs[0].operands[3].getDefiningOp<mlir::LLVM::CallOp>();
        REQUIRE(typeCall != nullptr);
        CHECK(typeCall.getCalleeAttr().getValue() == "biu_frame_read");

        // 值实参 = 初始化表达式的结果（来自求值栈槽）
        auto valueCall = defs[0].operands[4].getDefiningOp<mlir::LLVM::CallOp>();
        REQUIRE(valueCall != nullptr);
        CHECK(valueCall.getCalleeAttr().getValue() == "biu_frame_read");

        // 临时槽（类型 0、初始化 1）在语句末尾弹出
        CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{1, 0});
    }

    // `let b: Any`：无初始化 → 值实参是 NULL（llvm.mlir.zero），类型来自源码约束
    {
        auto module = generateModule(compileSource("let b: Any\n"), "test.vardef");
        mlir::Block &body = initFuncBody(*module);
        const auto calls = collectCalls(body);
        // 类型表达式占 1 槽（无初始化 → 峰值 1）
        CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == (int64_t)(1 + 0));
        const auto defs = callsOf(calls, "biu_scope_var_def");
        REQUIRE(defs.size() == 1);
        CHECK(defs[0].operands[4].getDefiningOp<mlir::LLVM::ZeroOp>() != nullptr); // value = NULL
        auto typeCall = defs[0].operands[3].getDefiningOp<mlir::LLVM::CallOp>();
        REQUIRE(typeCall != nullptr);
        CHECK(typeCall.getCalleeAttr().getValue() == "biu_frame_read"); // 源码写的 Any
        CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{0});
    }

    // `const k: Int = 1`：isConst = true；类型实参来自源码（求值栈读回），不是 Any
    {
        auto module = generateModule(compileSource("const k: Int = 1\n"), "test.vardef");
        mlir::Block &body = initFuncBody(*module);
        const auto calls = collectCalls(body);
        // 类型峰值 1 → 占 1 槽；初始化再从下一槽起 → 峰值 2；帧变量 0
        CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == (int64_t)(2 + 0));
        const auto defs = callsOf(calls, "biu_scope_var_def");
        REQUIRE(defs.size() == 1);
        auto isConstOp = defs[0].operands[5].getDefiningOp<mlir::LLVM::ConstantOp>();
        REQUIRE(isConstOp != nullptr);
        // i1 常量按无符号读（IntegerAttr::getInt() 会符号扩展成 -1）
        CHECK(mlir::cast<mlir::IntegerAttr>(isConstOp->getAttr("value")).getUInt() == 1); // const
        auto typeCall = defs[0].operands[3].getDefiningOp<mlir::LLVM::CallOp>();
        REQUIRE(typeCall != nullptr);
        CHECK(typeCall.getCalleeAttr().getValue() == "biu_frame_read"); // 源码写的 Int，非 Any
        // 临时槽（类型 0、初始化 1）在语句末尾弹出
        CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{1, 0});
    }
}

TEST_CASE("ExpLowering.MlirVarDefTypeFallback", "[ExpLowering][var]")
{
    // **`$IR` 兜底契约**（docs/grammar/var.md §5.2）：宿主可以手写不带 `$IR/var_type` 的
    // `$IR/var_def`——源码路径不会产生这种形态（类型约束必写，§1），但嵌入方可以直接喂
    // `$IR`。此时生成器必须显式填 `biu_builtin_var_at(ctx, BIU_BUILTIN_ANY)`，
    // var_desc 的类型槽**绝不是 NULL**（NULL 在 var_desc 里恒为 `builtin.None`）。
    AST ir = compileSource("let x: Int = 1\n");

    // 摘掉 `$IR/var_def` 的 `$IR/var_type` 载荷，模拟宿主手写 `$IR`
    bool stripped = false;
    auto strip = [&stripped](auto &&self, AST &node) -> void {
        if (node.rule == RuleKey{IR_RULE_SET, u8"var_def"})
        {
            for (auto it = node.subNodes.begin(); it != node.subNodes.end(); ++it)
                if (std::holds_alternative<AST>(*it) &&
                    std::get<AST>(*it).rule == RuleKey{IR_RULE_SET, u8"var_type"})
                {
                    node.subNodes.erase(it);
                    stripped = true;
                    break;
                }
            return;
        }
        for (auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                self(self, std::get<AST>(sub));
    };
    strip(strip, ir);
    REQUIRE(stripped);

    auto module = generateModule(ir, "test.vardef_fallback");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    const auto defs = callsOf(calls, "biu_scope_var_def");
    REQUIRE(defs.size() == 1);
    auto typeCall = defs[0].operands[3].getDefiningOp<mlir::LLVM::CallOp>();
    REQUIRE(typeCall != nullptr);
    CHECK(typeCall.getCalleeAttr().getValue() == "biu_builtin_var_at");
    CHECK(constI64(typeCall.getOperands()[1]) == (int64_t)BIU_BUILTIN_ANY);

    // 类型槽不再参与求值栈：只剩初始化表达式占 1 槽（对比 `let x: Any = 1` 的峰值 2）
    REQUIRE(callsOf(calls, "biu_frame_enter").size() == 1);
    CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == (int64_t)(1 + 0));
    CHECK(countCalls(calls, "biu_builtin_var_at") == 1); // 只来自兜底，不来自源码
}

TEST_CASE("ExpLowering.MlirVarExamples", "[ExpLowering][var]")
{
    // 示例程序（grammar_test/exp/）：demo_let 覆盖 let 的三种写法（初始化 / 仅约束 /
    // 显式 Any 约束），demo_const 覆盖 const。两者都**只依赖 builtin 导出变量**。
    {
        auto module = generateModule(compileExample("demo_let"), "exp_demo.demo_let");
        CHECK(countCalls(collectCalls(initFuncBody(*module)), "biu_scope_var_def") == 3);
    }
    {
        auto module = generateModule(compileExample("demo_const"), "exp_demo.demo_const");
        CHECK(countCalls(collectCalls(initFuncBody(*module)), "biu_scope_var_def") == 1);
    }

    // JIT 真实执行：三条 let + 一条 const 全部定义成功、无运行期错误
    ExpFixture f;
    (void)jitRunExample(f, "demo_let");
    CHECK(f.ctx.exception == nullptr);
    (void)jitRunExample(f, "demo_const");
    CHECK(f.ctx.exception == nullptr);
}

TEST_CASE("ExpLowering.JitVarDef", "[ExpLowering][var]")
{
    ExpFixture f;
    g_captured = nullptr;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.vardef");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));

    // let 有初始化：值真的落进帧变量槽，按槽号读回
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "let a: Any = 1\ncap(a)\n", "exp_demo.vardef", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(g_captureCalls == 1);
    const biu_int_impl *aImpl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(aImpl != nullptr);
    CHECK(aImpl->limbs[0] == 1);

    // let 无初始化：缺省值 = builtin.None（NULL）
    g_captured = f.builtinVar("Int"); // 先置非 NULL，确认真的被改写成 NULL
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "let b: Any\ncap(b)\n", "exp_demo.vardef", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(g_captureCalls == 1);
    CHECK(g_captured == nullptr);

    // const 有初始化 + 类型约束 = Int
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "const k: Int = 42\ncap(k)\n", "exp_demo.vardef", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(g_captureCalls == 1);
    const biu_int_impl *kImpl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(kImpl != nullptr);
    CHECK(kImpl->limbs[0] == 42);

    // 约束 Any：任何值都通过（取自 builtin 导出变量 True）
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "let c: Any = True\ncap(c)\n", "exp_demo.vardef", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == f.builtinVar("True"));

    // 约束不满足 → 运行期置错（biu_var_def 内部的 biu_obj_is_type 判定）
    f.ctx.exception = nullptr;
    REQUIRE(jitRunSource(f, "let d: Int = True\n", "exp_demo.vardef", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception != nullptr);

    // **NULL 在类型槽里是 builtin.None，不是 Any**：
    //   `let e: None = 1` → 类型槽 NULL 且值非 NULL → 置错
    f.ctx.exception = nullptr;
    REQUIRE(jitRunSource(f, "let e: None = 1\n", "exp_demo.vardef", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception != nullptr);
    //   `let e: None`（值为 None）→ 通过
    f.ctx.exception = nullptr;
    g_captured = f.builtinVar("Int");
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "let e: None\ncap(e)\n", "exp_demo.vardef", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captured == nullptr);

    // 帧仍已断链（栈帧纪律与其它语句一致）
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr);
}

// ---------------------------------------------------------------------------
// 模块级变量落模块 closure（docs/grammar/var.md §2）——槽号、持久性、非导出、const
// ---------------------------------------------------------------------------
TEST_CASE("ExpLowering.MlirModuleScopeSlots", "[ExpLowering][var]")
{
    // 编译期槽号 = 模块 closure 的追加顺序，两类名字共用同一序列：
    //   let a: Any = 1       → 槽 0
    //   import builtin  → 槽 1（绑定名 builtin）
    //   let b: Any = 2       → 槽 2
    // 读 `a` / `b` 生成 biu_closure_var_at（**不是** frame 路径），下标即上表——这条
    // 断言同时验证「预扫描顺序 == 生成顺序」。
    auto module = generateModule(compileSource("let a: Any = 1\nimport builtin\nlet b: Any = 2\na\nb\n"),
                                 "test.modscope");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    // 变量定义走模块 closure 原语 + import 走原语，顺序与源码一致
    std::vector<std::string> order;
    for (const auto &call : calls)
        if (call.callee == "biu_scope_var_def" || call.callee == "biu_scope_define")
            order.push_back(call.callee);
    CHECK(order == std::vector<std::string>{"biu_scope_var_def", "biu_scope_define", "biu_scope_var_def"});
    CHECK(countCalls(calls, "biu_var_def") == 0); // 帧路径不参与

    // 读 a / b：闭包槽号 0 / 2（builtin 占 1）
    const auto varAt = callsOf(calls, "biu_closure_var_at");
    REQUIRE(varAt.size() == 2);
    CHECK(constI64(varAt[0].operands[2]) == 0);
    CHECK(constI64(varAt[1].operands[2]) == 2);

    // 模块级变量不占帧槽：帧容量 = 求值栈峰值 2 + 帧变量 0
    //（显式约束的 `let a: Any = 1`：类型占槽 0、初始化从槽 1 起 → 峰值 2）
    REQUIRE(callsOf(calls, "biu_frame_enter").size() == 1);
    CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == (int64_t)(2 + 0));
}

TEST_CASE("ExpLowering.MlirModuleReserve", "[ExpLowering][var]")
{
    // 模块 init 入口必须先按预扫描槽位数预分配模块 closure，再创建顶层函数对象和定义
    // 后续绑定；顺序错了，函数对象会保存空/短 closure，后置绑定不可见。
    auto module = generateModule(
        compileSource("def f() -> Any:\n"
                      "    return a\n"
                      "let a: Any = 42\n"),
        "test.modreserve");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    const auto reserve = callsOf(calls, "biu_scope_reserve");
    REQUIRE(reserve.size() == 1);
    CHECK(constI64(reserve[0].operands[2]) == 2); // f + a 两个模块槽位

    size_t reserveIndex = calls.size();
    size_t funcIndex = calls.size();
    size_t varDefIndex = calls.size();
    for (size_t i = 0; i < calls.size(); ++i)
    {
        if (calls[i].callee == "biu_scope_reserve" && reserveIndex == calls.size())
            reserveIndex = i;
        else if (calls[i].callee == "biu_func_new" && funcIndex == calls.size())
            funcIndex = i;
        else if (calls[i].callee == "biu_scope_var_def" && varDefIndex == calls.size())
            varDefIndex = i;
    }
    REQUIRE(reserveIndex < calls.size());
    REQUIRE(funcIndex < calls.size());
    REQUIRE(varDefIndex < calls.size());
    CHECK(reserveIndex < funcIndex);
    CHECK(funcIndex < varDefIndex);

    // 模块宏入口不预分配模块 closure（宏入口不是模块初始化语句的承载入口）。
    for (auto fn : module->getBodyRegion().front().getOps<mlir::func::FuncOp>())
    {
        if (fn.getName().find("biu_module$macro$") == std::string::npos)
            continue;
        const auto macroCalls = collectCalls(fn.getBody().front());
        CHECK(countCalls(macroCalls, "biu_scope_reserve") == 0);
    }
}

TEST_CASE("ExpLowering.JitModuleScopeVars", "[ExpLowering][var]")
{
    // **本轮修复的核心行为**：模块级 let / const 落模块 closure，init 返回后变量仍在。
    // （此前它们落在 init 栈帧里，随 biu_frame_leave 断链一起失联。）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.modscope");
    REQUIRE(jitRunSource(f, "let a: Any = 1\nconst k: Int = 42\nlet _p: Any = 7\n", "exp_demo.modscope", mod) ==
            (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);

    // 闭包变量序 = 源码顺序，且**非导出**（下划线）变量同样分配
    const std::vector<std::u8string> names = moduleVarNames(mod);
    REQUIRE(names.size() == 3);
    CHECK(names[0] == u8"a");
    CHECK(names[1] == u8"k");
    CHECK(names[2] == u8"_p");

    // init 返回之后仍可取回值 → 变量确实存在模块 closure 里
    biu_ptr a = biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "a"));
    REQUIRE(a != nullptr);
    const biu_int_impl *aImpl = biu_int_impl_of(&f.ctx, a);
    REQUIRE(aImpl != nullptr);
    CHECK(aImpl->limbs[0] == 1);

    biu_ptr k = biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "k"));
    REQUIRE(k != nullptr);
    const biu_int_impl *kImpl = biu_int_impl_of(&f.ctx, k);
    REQUIRE(kImpl != nullptr);
    CHECK(kImpl->limbs[0] == 42);

    biu_ptr p = biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "_p"));
    REQUIRE(p != nullptr);
    const biu_int_impl *pImpl = biu_int_impl_of(&f.ctx, p);
    REQUIRE(pImpl != nullptr);
    CHECK(pImpl->limbs[0] == 7);

    // const 的值槽带 FIELD_TAG_CONST → biu_set 拒绝覆盖；let 仍可写
    f.ctx.exception = nullptr;
    biu_set(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "k"), f.builtinVar("Int"));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    biu_set(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "a"), f.builtinVar("Int"));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "a")) == f.builtinVar("Int"));
}

// ---------------------------------------------------------------------------
// 5.10 ref 表达式组件（docs/grammar/ref.md §4/§6）
// ---------------------------------------------------------------------------

TEST_CASE("ExpLowering.MlirRef", "[ExpLowering][ref]")
{
    // `let r: Any = ref(getter, setter)`：类型约束占槽 0（**约束必写**，var.md §1）、
    // getter → 槽 1、setter → 槽 2，biu_ref_new(ctx, read 1, read 2) 覆写槽 1，
    // 随后 pop 槽 2（ref.md §4.1）。
    auto module = generateModule(compileSource("let r: Any = ref(getter, setter)\n"), "exp_demo.ref",
                                 {u8"getter", u8"setter"});
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    const auto newCalls = callsOf(calls, "biu_ref_new");
    REQUIRE(newCalls.size() == 1);
    REQUIRE(newCalls[0].operands.size() == 3); // ctx + getter + setter
    // 两个实参都来自求值栈（帧读）
    CHECK(newCalls[0].operands[1].getDefiningOp() != nullptr);
    CHECK(newCalls[0].operands[2].getDefiningOp() != nullptr);

    // 结果覆写槽 1、setter 槽 2 随即出栈：biu_ref_new 之后紧跟 push(1) + pop(2)
    // （biu_frame_push/pop(ctx, frame, slot, ...) —— 槽号在实参 2）
    size_t newIdx = calls.size();
    for (size_t i = 0; i < calls.size(); ++i)
        if (calls[i].callee == "biu_ref_new")
            newIdx = i;
    REQUIRE(newIdx + 2 < calls.size());
    CHECK(calls[newIdx + 1].callee == "biu_frame_push");
    CHECK(constI64(calls[newIdx + 1].operands[2]) == 1);
    CHECK(calls[newIdx + 2].callee == "biu_frame_pop");
    CHECK(constI64(calls[newIdx + 2].operands[2]) == 2);

    // 帧容量 = 语句峰值（类型于 0、getter 于 1、setter 于 2 → 峰值 3）+ 帧变量 0
    REQUIRE(callsOf(calls, "biu_frame_enter").size() == 1);
    CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == (int64_t)(3 + 0));

    // 2 参数形式**不**做校验（不需要 biu_ref_check）；getter / setter 都是 Var 读，故各带
    // 一次 biu_ref_resolve（默认解 ref，ref.md §6）——ref 对象本身不被解。类型约束 `Any`
    // 同样是 Var 读，也各带一次 → 共 3 次。
    CHECK(countCalls(calls, "biu_ref_check") == 0);
    CHECK(countCalls(calls, "biu_ref_resolve") == 3);
}

TEST_CASE("ExpLowering.MlirRefKeepRef", "[ExpLowering][ref]")
{
    // `let r: Any = ref(mk())`：内层 FuncCall 走 **keep_ref** 变体，再经 biu_ref_check
    // 校验结果确实是 ref（ref.md §4.2）。
    auto module = generateModule(compileSource("let r: Any = ref(mk())\n"), "exp_demo.refkeep", {u8"mk"});
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    CHECK(countCalls(calls, "biu_invoke_keep_ref") == 1);
    CHECK(countCalls(calls, "biu_invoke") == 0); // 常规入口（会解 ref）不出现
    CHECK(countCalls(calls, "biu_ref_check") == 1);
    CHECK(countCalls(calls, "biu_ref_new") == 0); // 1 参数形式不新建对象

    // 峰值 = 类型约束占 1 槽（槽 0）+ 内层 FuncCall 的峰值（callee 于槽 1 + 位置实参
    // 元组于槽 2 = 2 槽；校验在同槽覆写，不额外占槽）→ 容量 = 3 + 帧变量 0
    REQUIRE(callsOf(calls, "biu_frame_enter").size() == 1);
    CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == (int64_t)(3 + 0));
}

TEST_CASE("ExpLowering.MlirRefKeepRefVar", "[ExpLowering][ref]")
{
    // `let r: Any = ref(a)`：内层是 Var → 槽原语本就给裸值，**不**插入 biu_ref_resolve；
    // 而普通 Var 读（`a` 作表达式语句）一定插入 biu_ref_resolve（ref.md §4.3）。
    auto module = generateModule(compileSource("let r: Any = ref(a)\n"), "exp_demo.refvar", {u8"a"});
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);
    CHECK(countCalls(calls, "biu_closure_var_at") == 1); // 读 a（裸值）
    // `a` 走 keep-ref → 不 resolve；唯一的 resolve 来自类型约束 `Any`（约束必写，var.md §1）
    CHECK(countCalls(calls, "biu_ref_resolve") == 1);
    CHECK(countCalls(calls, "biu_ref_check") == 1);

    // 对照：普通 Var 读 → 槽原语 + biu_ref_resolve（默认解 ref）
    auto module2 = generateModule(compileSource("a\n"), "exp_demo.refvar2", {u8"a"});
    mlir::Block &body2 = initFuncBody(*module2);
    const auto calls2 = collectCalls(body2);
    REQUIRE(countCalls(calls2, "biu_closure_var_at") == 1);
    const auto resolve = callsOf(calls2, "biu_ref_resolve");
    REQUIRE(resolve.size() == 1);
    CHECK(resolve[0].operands.size() == 2); // ctx + 值
}

TEST_CASE("ExpLowering.JitRef", "[ExpLowering][ref]")
{
    // 端到端（JIT 真实执行）：
    //   r = ref(getter, setter)  → 模块变量 r 里是 GC_TYPE_REF
    //   c = ref(r)               → 保持 ref：c 就是 r 那个对象（不新建）
    //   读 r 的值（biu_get，默认解 ref）→ getter 的结果（builtin.Int 42）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.ref");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "getter"),
                             (biu_ptr)makeFuncObject(f, "getter", {}, &mockInt42), /*isConst=*/false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "setter"),
                             (biu_ptr)makeFuncObject(f, "setter", {}, &mockReturnNone), /*isConst=*/false));

    REQUIRE(jitRunSource(f, "let r: Any = ref(getter, setter)\nconst c: Any = ref(r)\n", "exp_demo.ref", mod) ==
            (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);

    // 存储形态：r / c 都是 ref 对象，且**同一个**（ref(r) 保持结构，不新建）。
    // 裸读走测试侧 moduleVarRaw（var_desc 第 3 槽）——运行期没有"不解 ref 的读取"API，
    // 因为成员读默认解 ref 且不可撤销（ops.h §10）。
    biu_ptr rawR = moduleVarRaw(mod, "r");
    REQUIRE(rawR != nullptr);
    CHECK(f.ctx.exception == nullptr);
    REQUIRE(((biu_object *)rawR)->head.type == GC_TYPE_REF);
    CHECK(moduleVarRaw(mod, "c") == rawR);
    CHECK(((biu_ref *)rawR)->setter == moduleVarRaw(mod, "setter"));

    // 读取路径默认解 ref：biu_get 拿到 42（= getter 的返回值），不是 ref
    biu_ptr value = biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "r"));
    REQUIRE(value != nullptr);
    CHECK(f.ctx.exception == nullptr);
    CHECK(((biu_object *)value)->head.type != GC_TYPE_REF);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, value);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 42);
}

TEST_CASE("ExpLowering.JitRefMember", "[ExpLowering][ref]")
{
    // 成员引用 JIT：目标表达式 make() 只执行一次；getter 读取当前成员；setter 写回；
    // 目标对象与成员名由 ref 的 getter/setter 闭包捕获。
    ExpFixture f;
    g_memberRefTargetCalls = 0;

    biu_object *target = f.makeModuleShell("member_target");
    biu_ptr int7 = biu_int_from_i64(&f.ctx, 7);
    REQUIRE(int7 != nullptr);
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)target, (biu_ptr)mkBytes(f.state, "x"),
                             int7, /*isConst=*/false));
    g_memberRefTarget = (biu_ptr)target;

    biu_object *mod = f.makeModuleShell("exp_demo.refmember");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "make"),
                             (biu_ptr)makeFuncObject(f, "make", {}, &mockMemberRefTarget),
                             /*isConst=*/false));

    REQUIRE(jitRunSource(f, "let r: Any = ref(make().x)\nlet v: Int = r\n",
                         "exp_demo.refmember", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_memberRefTargetCalls == 1);
    CHECK(moduleVarRaw(mod, "v") == int7);

    biu_ptr rawR = moduleVarRaw(mod, "r");
    REQUIRE(rawR != nullptr);
    REQUIRE(((biu_object *)rawR)->head.type == GC_TYPE_REF);
    CHECK(g_memberRefTargetCalls == 1); // 读 ref 不重跑 make()

    biu_ptr int9 = biu_int_from_i64(&f.ctx, 9);
    REQUIRE(int9 != nullptr);
    biu_set(&f.ctx, (biu_ptr)target, mkBytes(f.state, "x"), int9);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_ref_resolve(&f.ctx, rawR) == int9);
    CHECK(g_memberRefTargetCalls == 1);

    biu_ptr int11 = biu_int_from_i64(&f.ctx, 11);
    REQUIRE(int11 != nullptr);
    CHECK(biu_ref_assign(&f.ctx, rawR, int11));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)target, mkBytes(f.state, "x")) == int11);
}

TEST_CASE("ExpLowering.JitRefCheckFails", "[ExpLowering][ref]")
{
    // `ref(x)` 的内层表达式结果不是 ref → **运行期**被 biu_ref_check 拒绝（ref.md §2/§6）。
    // 编译期仍合法（Var 属于「可能产出 ref」的形态），拒绝发生在运行期：n 是 builtin.Int
    // （非 ref）→ biu_ref_check 置错并返回 NULL → 落入变量槽的是 builtin.None。
    // 注：错误置位遵循 runtime 既有纪律（ops 入口清错，见 ops.h §9）——`let` 随后的
    // biu_scope_var_def 会清掉 ctx->exception，故此处以**可观察的拒绝效果**为准；
    // 「biu_ref_check 置位 ctx->exception」的契约由 [ops][ref] 的 Ref.Check 直接断言。
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.refbad");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "n"),
                             f.builtinVar("Int"), /*isConst=*/false));

    REQUIRE(jitRunSource(f, "let bad: Any = ref(n)\n", "exp_demo.refbad", mod) == (biu_ptr)mod);
    // 被拒绝 → 存进槽里的是 builtin.None（NULL），而不是 n 那个 Int 对象
    CHECK(moduleVarRaw(mod, "bad") == nullptr);
    CHECK(biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "n")) == f.builtinVar("Int"));
}

TEST_CASE("ExpLowering.MlirRefExamples", "[ExpLowering][ref]")
{
    // 示例程序 grammar_test/exp/demo_ref.biu（ref.md §9）：
    //   let r: Any = ref(getter, setter)  → biu_ref_new
    //   const c: Any = ref(r)             → biu_ref_check（保持结构）
    //   let n: Any = 42                   → 初始化槽的回退分支（普通表达式）
    auto module = generateModule(compileExample("demo_ref"), "exp_demo.demo_ref",
                                 {u8"getter", u8"setter"});
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);
    CHECK(countCalls(calls, "biu_scope_var_def") == 3); // 三个模块级变量
    CHECK(countCalls(calls, "biu_ref_new") == 1);       // 2 参数形式
    CHECK(countCalls(calls, "biu_ref_check") == 1);     // 1 参数形式
    // getter / setter 两次 Var 读，外加三条语句各自类型约束 `Any` 的一次 Var 读
    //（约束必写，var.md §1）→ 共 5 次；`ref(r)` 里的 `r` 走 keep-ref、`42` 是字面量，
    // 两者都不插入 resolve。
    CHECK(countCalls(calls, "biu_ref_resolve") == 5);
    CHECK(countCalls(calls, "biu_int_from_i64") == 1);  // n = 42

    // JIT 真实执行：模块 closure 预置 getter / setter（示例的外部依赖，由夹具注入）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.demo_ref");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "getter"),
                             (biu_ptr)makeFuncObject(f, "getter", {}, &mockInt42), /*isConst=*/false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "setter"),
                             (biu_ptr)makeFuncObject(f, "setter", {}, &mockReturnNone), /*isConst=*/false));

    AST finalAst = compileExample("demo_ref");
    auto module2 = generateModule(finalAst, "exp_demo.demo_ref", moduleVarNames(mod));
    auto engine = makeEngine(module2.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.demo_ref");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    CHECK(fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);

    // r 与 c 是同一个 ref 对象；读 r 解 ref → 42（getter 的结果）
    biu_ptr rawR = moduleVarRaw(mod, "r");
    REQUIRE(rawR != nullptr);
    REQUIRE(((biu_object *)rawR)->head.type == GC_TYPE_REF);
    CHECK(moduleVarRaw(mod, "c") == rawR);
    biu_ptr resolved = biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "r"));
    REQUIRE(resolved != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, resolved);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 42);
}

// ---------------------------------------------------------------------------
// 5.11 赋值语句（docs/grammar/assign.md §4/§5）
//
// 三条通路：Var → biu_closure_var_set（模块作用域）/ biu_frame_var_set（帧作用域）；
// Member → biu_set；其它 → biu_ref_assign（目标按 keep-ref 求值）。
// ---------------------------------------------------------------------------

TEST_CASE("ExpLowering.MlirAssignVar", "[ExpLowering][assign]")
{
    // `let x: Any = 1` + `x = 2`：模块级变量落模块 closure，赋值按**槽号**直写
    //（biu_closure_var_set，index = 0）；目标不占求值栈槽。
    // 类型约束必写（var.md §1）→ let 的求值栈：类型占槽 0、初始化从槽 1 起 → 峰值 2。
    auto module = generateModule(compileSource("let x: Any = 1\nx = 2\n"), "exp_demo.assign");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    CHECK(countCalls(calls, "biu_scope_var_def") == 1); // let 定义
    const auto sets = callsOf(calls, "biu_closure_var_set");
    REQUIRE(sets.size() == 1);
    REQUIRE(sets[0].operands.size() == 4); // ctx + closure + index + value
    CHECK(constI64(sets[0].operands[2]) == 0); // x 是模块 closure 的第 0 个变量

    // 赋值语句的收尾：值槽 pop 一次（槽 0），不再 push 任何语句值
    CHECK(countCalls(calls, "biu_frame_var_set") == 0); // 帧路径不参与
    REQUIRE(callsOf(calls, "biu_frame_enter").size() == 1);
    CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == 2);

    // 求值栈纪律：let 压 类型 0 / 值 1（各先 push 后按 Var 读回），赋值语句压值 0；
    // 弹栈顺序与压栈相反 —— let 弹 {1, 0}，赋值弹 {0}。
    CHECK(slotsOf(callsOf(calls, "biu_frame_push")) == std::vector<int64_t>{0, 0, 1, 0});
    CHECK(slotsOf(callsOf(calls, "biu_frame_pop")) == std::vector<int64_t>{1, 0, 0});

    // 目标在编译期解析后**不再读**变量（不生成 biu_closure_var_at）
    CHECK(countCalls(calls, "biu_closure_var_at") == 0);
}

TEST_CASE("ExpLowering.MlirAssignMember", "[ExpLowering][assign]")
{
    // `m.b = 1`：base 求值到槽 0、值求值到槽 1，然后 biu_set(ctx, base, "b", 值)；
    // 两条临时槽用完即弹（先高后低）。
    auto module = generateModule(compileSource("m.b = 1\n"), "exp_demo.assign_member", {u8"m"});
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    const auto sets = callsOf(calls, "biu_set");
    REQUIRE(sets.size() == 1);
    REQUIRE(sets[0].operands.size() == 4); // ctx + obj + name + value
    // 名字实参来自 module 级常量字符串（biu_bytes_new），不是读槽
    REQUIRE(callsOf(calls, "biu_bytes_new").size() >= 1);

    // base 在槽 0、值在槽 1（前两次 push）；语句收尾的两个 pop 顺序是 1 → 0——目标 /
    // 值内部若还有调用类节点，它自己的实参元组槽会先被弹出，故只断言**末尾**两条 pop。
    const auto memberPush = slotsOf(callsOf(calls, "biu_frame_push"));
    REQUIRE(memberPush.size() >= 2);
    CHECK(memberPush.front() == 0);                       // base 求值从槽 0 开始
    CHECK(memberPush.back() == 1);                        // 值最后进槽 1
    const auto memberPop = slotsOf(callsOf(calls, "biu_frame_pop"));
    REQUIRE(memberPop.size() >= 2);
    CHECK(memberPop[memberPop.size() - 2] == 1);
    CHECK(memberPop.back() == 0);

    // 峰值 = max(peak(base) = 1, 1 + peak(值) = 2) = 2
    REQUIRE(callsOf(calls, "biu_frame_enter").size() == 1);
    CHECK(constI64(callsOf(calls, "biu_frame_enter")[0].operands[1]) == 2);
}

TEST_CASE("ExpLowering.MlirAssignRef", "[ExpLowering][assign]")
{
    // `f() = 1`：目标是 FuncCall → 按 keep-ref 求值（biu_invoke_keep_ref，不解 ref），
    // 值到槽 1，再 biu_ref_assign(ctx, 目标, 值)—目标不是 ref 时由运行期置错。
    auto module = generateModule(compileSource("f() = 1\n"), "exp_demo.assign_ref", {u8"f"});
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);

    CHECK(countCalls(calls, "biu_invoke_keep_ref") == 1); // 保持 ref
    CHECK(countCalls(calls, "biu_invoke") == 0);          // 不默认解 ref
    const auto assigns = callsOf(calls, "biu_ref_assign");
    REQUIRE(assigns.size() == 1);
    REQUIRE(assigns[0].operands.size() == 3); // ctx + target + value

    // 目标槽 0、值槽 1；语句收尾先弹 1 再弹 0（biu_invoke_keep_ref 自己会先弹掉
    // 位置实参元组占的槽，故只断言末尾两条）。
    const auto refPop = slotsOf(callsOf(calls, "biu_frame_pop"));
    REQUIRE(refPop.size() >= 2);
    CHECK(refPop[refPop.size() - 2] == 1);
    CHECK(refPop.back() == 0);
}

TEST_CASE("ExpLowering.MlirAssignConstRejected", "[ExpLowering][assign]")
{
    // `const k: Any = 1` + `k = 2` → **编译期**报错（assign.md §3.1）；不生成 MLIR
    CHECK_THROWS_WITH(generateText(compileSource("const k: Any = 1\nk = 2\n"), "exp_demo.assign_const"),
                      Catch::Matchers::ContainsSubstring("不能给 const 变量赋值"));
}

TEST_CASE("ExpLowering.MlirAssignBuiltinRejected", "[ExpLowering][assign]")
{
    // builtin 导出变量只读 → 编译期报错（同 §3.1）
    CHECK_THROWS_WITH(generateText(compileSource("Int = 1\n"), "exp_demo.assign_builtin"),
                      Catch::Matchers::ContainsSubstring("不能给 builtin 导出变量赋值"));
}

TEST_CASE("ExpLowering.MlirAssignParenTarget", "[ExpLowering][assign]")
{
    // `(x) = 2`：外层括号在分类前剥掉 → 仍走 Var 通路（不是 ref 通路）
    auto module = generateModule(compileSource("let x: Any = 1\n(x) = 2\n"), "exp_demo.assign_paren");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);
    CHECK(countCalls(calls, "biu_closure_var_set") == 1);
    CHECK(countCalls(calls, "biu_ref_assign") == 0);
}

TEST_CASE("ExpLowering.JitAssignVar", "[ExpLowering][assign]")
{
    // 端到端：`let x: Any = 1` 后 `x = 2` → 模块 closure 的 var_desc 值槽被改写，
    // 读回（biu_get / cap(x)）都是新的值。
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.assign_jit");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    g_captured = nullptr;
    REQUIRE(jitRunSource(f, "let x: Any = 1\nx = 2\ncap(x)\n", "exp_demo.assign_jit", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);

    // cap(x) 收到的是赋值后的 2（变量槽确实被改写，不是新建变量）
    REQUIRE(g_captured != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 2);
    CHECK(moduleVarNames(mod).size() == 2); // x 只有一条 var_desc（赋值不追加）
}

TEST_CASE("ExpLowering.JitAssignTypeMismatch", "[ExpLowering][assign]")
{
    // `let x: Int` 之后 `x = True` → 运行期类型约束拒绝，槽保持 None（assign.md §5）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.assign_type");
    REQUIRE(jitRunSource(f, "let x: Int\nx = True\n", "exp_demo.assign_type", mod) == (biu_ptr)mod);

    CHECK(moduleVarRaw(mod, "x") == nullptr); // 写入被拒 → 值仍是 builtin.None
    // 该入口按“被导入模块”调用（entryDepth=1），失败异常不会被入口边界清掉；
    // 新表达式 guard 会在后续表达式中看到它，故调用方显式清除后再跑下一个入口。
    f.ctx.exception = nullptr;

    // 换成合法值则写入成功
    REQUIRE(jitRunSource(f, "let y: Int\ny = Int()\n", "exp_demo.assign_type", mod) == (biu_ptr)mod);
    biu_ptr y = moduleVarRaw(mod, "y");
    REQUIRE(y != nullptr);
    CHECK(biu_obj_is_type(&f.ctx, y, f.builtinVar("Int")));
}

TEST_CASE("ExpLowering.JitAssignRefSetter", "[ExpLowering][assign]")
{
    // 「其它」通路的成功路径：目标是一个**返回 ref 的函数调用** → 其 setter 被调用，
    // 收到的唯一位置实参就是等号右侧的值（assign.md §3.3）。
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.assign_ref");
    biu_ptr getter = (biu_ptr)makeFuncObject(f, "getter", {}, &mockInt42);
    g_refSetterCalls = 0;
    g_refSetterArg = nullptr;
    biu_ptr setter = (biu_ptr)makeFuncObject(f, "setter", {std::nullopt}, &mockRefSetterRecord);
    biu_ptr ref = biu_ref_new(&f.ctx, getter, setter);
    REQUIRE(ref != nullptr);
    g_refReturnValue = ref;
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "keeper"),
                             (biu_ptr)makeFuncObject(f, "keeper", {}, &mockRefReturn),
                             /*isConst=*/false));

    REQUIRE(jitRunSource(f, "keeper() = 5\n", "exp_demo.assign_ref", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_refSetterCalls == 1);
    REQUIRE(g_refSetterArg != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_refSetterArg);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 5);

    // 变量目标不走 setter：`let v: Any = keeper()` 之后 `v = 7` 是**覆盖变量**
    //（Var 通路，assign.md §3.1），setter 不应再被调用。
    g_refSetterCalls = 0;
    REQUIRE(jitRunSource(f, "let v: Any = keeper()\nv = 7\n", "exp_demo.assign_ref", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_refSetterCalls == 0);
    const biu_int_impl *vImpl = biu_int_impl_of(&f.ctx, moduleVarRaw(mod, "v"));
    REQUIRE(vImpl != nullptr);
    CHECK(vImpl->limbs[0] == 7);
}

TEST_CASE("ExpLowering.JitAssignNonRefTarget", "[ExpLowering][assign]")
{
    // 「其它」通路的失败路径：目标求值结果不是 ref → **运行期**置错（没有 setter 可调），
    // 变量侧保持原值（assign.md §3.3）。
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.assign_nonref");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "plain"),
                             (biu_ptr)makeFuncObject(f, "plain", {}, &mockInt42),
                             /*isConst=*/false));
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));

    g_captured = nullptr;
    REQUIRE(jitRunSource(f,
                         "let v: Any = 1\n"
                         "try:\n"
                         "    plain() = 5\n"
                         "except:\n"
                         "    pass\n"
                         "cap(v)\n",
                         "exp_demo.assign_nonref", mod) == (biu_ptr)mod);
    // 赋值目标求值失败由 try 捕获；v 未被触碰（赋值目标是 plain() 的返回值，不是 v）
    REQUIRE(g_captured != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 1);
}

TEST_CASE("ExpLowering.MlirAssignExamples", "[ExpLowering][assign]")
{
    // 示例 grammar_test/exp/demo_assign.biu（assign.md §6）：
    //   let x: Any = 1 / x = 2 / const k: Any = 3 / x = k
    auto module = generateModule(compileExample("demo_assign"), "exp_demo.demo_assign");
    mlir::Block &body = initFuncBody(*module);
    const auto calls = collectCalls(body);
    CHECK(countCalls(calls, "biu_scope_var_def") == 2); // let x / const k: Any
    CHECK(countCalls(calls, "biu_closure_var_set") == 2); // x = 2 / x = k

    // JIT 真实执行：x 最终等于 k 的值 3
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.demo_assign");
    AST finalAst = compileExample("demo_assign");
    auto module2 = generateModule(finalAst, "exp_demo.demo_assign", moduleVarNames(mod));
    auto engine = makeEngine(module2.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.demo_assign");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    CHECK(fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);

    biu_ptr x = biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "x"));
    REQUIRE(x != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, x);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 3);
}

// ---------------------------------------------------------------------------
// 6. 条件控制语句 if / elif / else（docs/grammar/if.md）
//    oracle：if.md §2（$IR 形状）§4（代码生成：CFG + cf.cond_br）§5（运行期语义）
// ---------------------------------------------------------------------------
TEST_CASE("ExpLowering.MlirIfThen", "[ExpLowering][if]")
{
    // 单支 if：条件经 biu_bool_test 真值化，分支是 CFG 块 + cf.cond_br（if.md §4）
    const std::string text = generateText(compileSource("if True:\n    pass\n"), "exp_demo.if_then");
    CHECK(text.find("cf.cond_br") != std::string::npos);
    CHECK(text.find("biu_bool_test") != std::string::npos);
    // 条件表达式与真值化失败都需要异常 guard 分支；这里不再断言 cf.cond_br 总数，
    // 只要求单支 if 恰有一次条件真值化调用（模块里另有一条 biu_bool_test 声明）。
    size_t boolTests = 0;
    for (size_t pos = text.find("llvm.call @biu_bool_test"); pos != std::string::npos;
         pos = text.find("llvm.call @biu_bool_test", pos + 1))
        ++boolTests;
    CHECK(boolTests == 1);
}

TEST_CASE("ExpLowering.MlirIfElifElse", "[ExpLowering][if]")
{
    // 三支链：两层 cf.cond_br（elif 的条件在前一支的「假」块里求值）
    const std::string text = generateText(
        compileSource("if True:\n    pass\nelif False:\n    pass\nelse:\n    pass\n"),
        "exp_demo.if_chain");
    const size_t first = text.find("cf.cond_br");
    REQUIRE(first != std::string::npos);
    CHECK(text.find("cf.cond_br", first + 1) != std::string::npos); // 第二层
    // 条件真值化调用：if 与 elif 各一次（else 支无条件）；模块里还有一条声明，
    // 故只数 `llvm.call @biu_bool_test`。
    size_t count = 0;
    for (size_t pos = text.find("llvm.call @biu_bool_test"); pos != std::string::npos;
         pos = text.find("llvm.call @biu_bool_test", pos + 1))
        ++count;
    CHECK(count == 2);
}

TEST_CASE("ExpLowering.JitIfTrue", "[ExpLowering][if]")
{
    // 条件为 True → 分支体执行（cap(1) 恰好一次）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.if_true");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "if True:\n    cap(1)\n", "exp_demo.if_true", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
    REQUIRE(g_captured != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 1);
}

TEST_CASE("ExpLowering.JitIfFalse", "[ExpLowering][if]")
{
    // 条件为 False → 分支体不执行
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.if_false");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "if False:\n    cap(1)\n", "exp_demo.if_false", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 0);
    CHECK(g_captured == nullptr);
}

TEST_CASE("ExpLowering.JitIfNonBoolError", "[ExpLowering][if]")
{
    // 条件不是 Bool（builtin.Int）→ 运行时报错，且不进入任何分支（if.md §5）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.if_nonbool");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "if 1:\n    cap(1)\n", "exp_demo.if_nonbool", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_captureCalls == 0);
}

TEST_CASE("ExpLowering.JitIfElifPicks", "[ExpLowering][if]")
{
    // if False / elif True / else：只命中 elif 支（恰好一次调用，值是 2）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.if_chain");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "if False:\n    cap(1)\nelif True:\n    cap(2)\nelse:\n    cap(3)\n",
                         "exp_demo.if_chain", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
    REQUIRE(g_captured != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 2);
}

TEST_CASE("ExpLowering.JitIfNested", "[ExpLowering][if]")
{
    // 分支体内再嵌 if（内层条件为 False → 只有外层体里的 cap(1) 执行）
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.if_nested");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "if True:\n    cap(1)\n    if False:\n        cap(2)\n",
                         "exp_demo.if_nested", mod) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
    REQUIRE(g_captured != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 1);
}

TEST_CASE("ExpLowering.JitIfBodyVar", "[ExpLowering][if]")
{
    // 分支体内的 let 落本函数栈帧（moduleScope = false），体内可见、可读
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.if_bodyvar");
    REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, "cap"),
                             (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture),
                             /*isConst=*/false));
    g_captured = nullptr;
    g_captureCalls = 0;
    REQUIRE(jitRunSource(f, "if True:\n    let y: Any = 2\n    cap(y)\n", "exp_demo.if_bodyvar", mod) ==
            (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
    REQUIRE(g_captured != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, g_captured);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 2);
    // 体内变量不进模块 closure
    CHECK(moduleVarRaw(mod, "y") == nullptr);
}

TEST_CASE("ExpLowering.JitIfBodyVarNotVisible", "[ExpLowering][if]")
{
    // 分支体是独立的控制流级作用域：体外引用体内变量 → 编译期「未定义的标识符」
    CHECK_THROWS_WITH(generateText(compileSource("if True:\n    let y: Any = 2\ny\n"), "exp_demo.if_scope"),
                      Catch::Matchers::ContainsSubstring("未定义的标识符"));
}

TEST_CASE("ExpLowering.MlirIfExamples", "[ExpLowering][if]")
{
    // 示例 grammar_test/control/demo_if.biu（if.md §7）：
    //   let x: Any = 0 / if True: x = 1 / elif False: x = 2 / else: x = 3
    const std::string text = generateText(compileExample("demo_if", "control"),
                                          "control_demo.demo_if");
    CHECK(text.find("cf.cond_br") != std::string::npos);
    CHECK(text.find("biu_closure_var_set") != std::string::npos); // 分支体内的 x = …

    // JIT 真实执行：x 命中第一支 → 1
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("control_demo.demo_if");
    AST finalAst = compileExample("demo_if", "control");
    auto module = generateModule(finalAst, "control_demo.demo_if", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$control_demo.demo_if");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    CHECK(fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple) == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);

    biu_ptr x = biu_get(&f.ctx, (biu_ptr)mod, mkBytes(f.state, "x"));
    REQUIRE(x != nullptr);
    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, x);
    REQUIRE(impl != nullptr);
    CHECK(impl->limbs[0] == 1);
}

// ---------------------------------------------------------------------------
// 6. 循环 / 块区域控制语句（docs/grammar/loop.md）
//    oracle：§2（$IR 形状）§4（代码生成：语句级 CFG）§5（运行期语义）
// ---------------------------------------------------------------------------
namespace
{
    // ---- while 条件桩：前 N 次返回 True，之后返回 False（记录调用次数）----
    int g_stepCalls = 0;
    int g_stepLimit = 0;

    biu_ptr mockStep(runtime_ctx *ctx, biu_ptr, biu_ptr)
    {
        const bool go = g_stepCalls < g_stepLimit;
        ++g_stepCalls;
        return biu_builtin_var_at(ctx, go ? BIU_BUILTIN_TRUE : BIU_BUILTIN_FALSE);
    }

    // ---- cap(v) 的实参收集版：按调用顺序记录（元素序列断言用）----
    std::vector<biu_ptr> g_capArgs;

    biu_ptr mockRecord(runtime_ctx *ctx, biu_ptr, biu_ptr args)
    {
        biu_tuple *a = (biu_tuple *)args;
        g_capArgs.push_back((a != nullptr && a->size > 0) ? a->value[0] : nullptr);
        return biu_int_from_i64(ctx, 0);
    }

    // ---- 迭代协议桩（docs/grammar/iter.md）：计数器驱动的 next / done ----
    int64_t g_iterPos = 0;
    int64_t g_iterTotal = 0;
    int g_iterCalls = 0;

    biu_ptr mockIterNext(runtime_ctx *ctx, biu_ptr, biu_ptr)
    {
        const int64_t value = g_iterPos++;
        return biu_int_from_i64(ctx, value);
    }

    biu_ptr mockIterDone(runtime_ctx *ctx, biu_ptr, biu_ptr)
    {
        return biu_builtin_var_at(ctx, g_iterPos >= g_iterTotal ? BIU_BUILTIN_TRUE : BIU_BUILTIN_FALSE);
    }

    biu_object *g_iterableInner = nullptr;

    biu_ptr mockIterIter(runtime_ctx *, biu_ptr, biu_ptr)
    {
        ++g_iterCalls;
        return (biu_ptr)g_iterableInner;
    }

    // 成员索引表（type_sys.md §5.3）
    biu_tuple *mkMemberIndexTable(GCState *state, const std::vector<std::pair<const char *, biu_ptr>> &members)
    {
        biu_tuple *mi = createGCTuple(state, /*pin=*/true, members.size() * BIU_MEMBER_INDEX_STRIDE);
        for (size_t i = 0; i < members.size(); ++i)
        {
            mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_NAME_OFF] =
                (biu_ptr)mkBytes(state, members[i].first);
            mi->value[i * BIU_MEMBER_INDEX_STRIDE + BIU_MEMBER_INDEX_TYPE_OFF] = members[i].second;
        }
        return mi;
    }

    // mock 迭代器：类成员表 next → Any、done → Bool（与 builtin.Iterator 的接口描述一致）
    biu_object *makeMockIterator(ExpFixture &f, const char *clsName)
    {
        biu_object *nextFn = makeFuncObject(f, "next", {}, &mockIterNext);
        biu_object *doneFn = makeFuncObject(f, "done", {}, &mockIterDone);
        biu_object *cls = createGCObject(f.state, /*pin=*/true, f.builtinVar("Class"), nullptr,
                                        BIU_CLASS_MEMBERS_BASE + 2);
        cls->extendType = BIU_CLASS_EXTEND_TYPE;
        object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(f.state, clsName), FIELD_TAG_COMMON);
        object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD,
                         (biu_ptr)mkMemberIndexTable(f.state,
                                                     {{"next", f.builtinVar("Any")},
                                                      {"done", f.builtinVar("Bool")}}),
                         FIELD_TAG_COMMON);
        biu_object *inst = createGCObject(f.state, /*pin=*/true, (biu_ptr)cls, nullptr, 2);
        object_set_field(inst, 0, (biu_ptr)nextFn, FIELD_TAG_COMMON);
        object_set_field(inst, 1, (biu_ptr)doneFn, FIELD_TAG_COMMON);
        return inst;
    }

    // mock 可迭代对象：类成员表唯一成员 iter → builtin.Iterator（接口对象本身）
    biu_object *makeMockIterable(ExpFixture &f)
    {
        biu_object *iterFn = makeFuncObject(f, "iter", {}, &mockIterIter);
        biu_object *cls = createGCObject(f.state, /*pin=*/true, f.builtinVar("Class"), nullptr,
                                        BIU_CLASS_MEMBERS_BASE + 1);
        cls->extendType = BIU_CLASS_EXTEND_TYPE;
        object_set_field(cls, BIU_CLASS_NAME_FIELD, (biu_ptr)mkBytes(f.state, "exp_demo.Iterable"),
                         FIELD_TAG_COMMON);
        object_set_field(cls, BIU_CLASS_MEMBER_INDEX_FIELD,
                         (biu_ptr)mkMemberIndexTable(f.state, {{"iter", f.builtinVar("Iterator")}}),
                         FIELD_TAG_COMMON);
        biu_object *inst = createGCObject(f.state, /*pin=*/true, (biu_ptr)cls, nullptr, 1);
        object_set_field(inst, 0, (biu_ptr)iterFn, FIELD_TAG_COMMON);
        return inst;
    }

    // 把 mock 对象按名放进模块作用域（= 宿主预置的 ambient 变量）
    void defineAmbient(ExpFixture &f, biu_object *mod, const char *name, biu_ptr value)
    {
        REQUIRE(biu_scope_define(&f.ctx, (biu_ptr)mod, (biu_ptr)mkBytes(f.state, name), value, /*isConst=*/false));
        REQUIRE(f.ctx.exception == nullptr);
    }

    // 源码 + 场景装配 → JIT 执行 init 入口
    biu_ptr jitRunLoop(ExpFixture &f, const std::string &text, const std::string &moduleName,
                       const std::function<void(biu_object *)> &setup = {})
    {
        biu_object *mod = f.makeModuleShell(moduleName);
        if (setup)
            setup(mod);
        AST finalAst = compileSource(text);
        auto module = generateModule(finalAst, moduleName, moduleVarNames(mod));
        auto engine = makeEngine(module.release());
        REQUIRE(engine != nullptr);
        const std::string symbol = "biu_module$init$" + moduleName;
        auto addr = engine->lookup(symbol);
        REQUIRE(static_cast<bool>(addr));
        auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
        return fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    }
} // namespace

TEST_CASE("LoopLowering.MlirWhileShape", "[ExpLowering][loop]")
{
    // 语句级 CFG（loop.md §4）：条件块 + 体块 + 退出块，cond_br 分流
    ExpFixture f;
    const std::string text = generateText(compileSource("while False:\n    pass\n"),
                                          "exp_demo.while_shape");
    CHECK(text.find("cf.cond_br") != std::string::npos); // 条件分支
    CHECK(text.find("cf.br") != std::string::npos);      // 回边 / 入口跳转
    CHECK(text.find("biu_bool_test") != std::string::npos);
    CHECK(text.find("scf.while") == std::string::npos);  // 不用 scf 循环
    CHECK(text.find("scf.if") == std::string::npos);     // 语句级 if 也不用 scf.if
}

TEST_CASE("LoopLowering.MlirDeadBlockPruned", "[ExpLowering][loop]")
{
    // break 之后的语句先落进新建的死块（AST 结构不跳段），函数收尾时**剪掉不可达块**：
    // convert-to-llvm 的 CFG 转换跳过无前驱块，残留的 cf.br 会让 JIT 翻译失败。
    ExpFixture f;
    const std::string text = generateText(compileSource("while True:\n    break\n    cap(1)\n"),
                                          "exp_demo.break_shape", {u8"cap"});
    CHECK(text.find("no predecessors") == std::string::npos); // 没有不可达块
    CHECK(text.find("cf.cond_br") != std::string::npos);      // while 的条件分支仍在
}

TEST_CASE("LoopLowering.JitWhileFalse", "[ExpLowering][loop]")
{
    // 条件恒假 → 体一次都不执行
    ExpFixture f;
    g_captureCalls = 0;
    jitRunLoop(f, "while False:\n    cap(1)\n", "exp_demo.while_false",
               [&](biu_object *m) { defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture)); });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 0);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr); // 帧已断链
}

TEST_CASE("LoopLowering.JitWhileCounted", "[ExpLowering][loop]")
{
    // 条件由 mock 驱动：前 3 次 True → 体执行 3 次，然后 False 退出
    ExpFixture f;
    g_captureCalls = 0;
    g_stepCalls = 0;
    g_stepLimit = 3;
    jitRunLoop(f, "while step():\n    cap(1)\n", "exp_demo.while_counted",
               [&](biu_object *m) {
                   defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture));
                   defineAmbient(f, m, "step", (biu_ptr)makeFuncObject(f, "step", {}, &mockStep));
               });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 3); // 体执行 3 次
    CHECK(g_stepCalls == 4);    // 条件求值 4 次（第 4 次为假）
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr);
}

TEST_CASE("LoopLowering.JitBreak", "[ExpLowering][loop]")
{
    // break 提前退出：break 之后的语句不可达
    ExpFixture f;
    g_captureCalls = 0;
    jitRunLoop(f, "while True:\n    cap(1)\n    break\n    cap(2)\n", "exp_demo.break",
               [&](biu_object *m) { defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture)); });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
}

TEST_CASE("LoopLowering.JitContinue", "[ExpLowering][loop]")
{
    // continue 跳过剩余体，回到条件
    ExpFixture f;
    g_captureCalls = 0;
    g_stepCalls = 0;
    g_stepLimit = 3;
    jitRunLoop(f, "while step():\n    cap(1)\n    continue\n    cap(2)\n", "exp_demo.continue",
               [&](biu_object *m) {
                   defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture));
                   defineAmbient(f, m, "step", (biu_ptr)makeFuncObject(f, "step", {}, &mockStep));
               });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 3); // 只跑到 cap(1)，cap(2) 永不执行
    CHECK(g_stepCalls == 4);
}

TEST_CASE("LoopLowering.JitNestedNamedBreak", "[ExpLowering][loop]")
{
    // 命名 break：从内层循环直接跳出外层（跨两层）
    ExpFixture f;
    g_captureCalls = 0;
    g_stepCalls = 0;
    g_stepLimit = 1; // 外层循环只跑一轮
    jitRunLoop(f,
               "~> OUT\nwhile step():\n    while True:\n        cap(1)\n        break OUT\n    cap(2)\n"
               "cap(3)\n",
               "exp_demo.named_break",
               [&](biu_object *m) {
                   defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture));
                   defineAmbient(f, m, "step", (biu_ptr)makeFuncObject(f, "step", {}, &mockStep));
               });
    CHECK(f.ctx.exception == nullptr);
    // cap(1) 一次（内层体）、cap(2) 永不执行（已被 break OUT 跳出）、cap(3) 一次
    CHECK(g_captureCalls == 2);
}

TEST_CASE("LoopLowering.JitBlock", "[ExpLowering][loop]")
{
    // 一次性块区域：体执行一次；break L 跳出，其后的语句不可达
    ExpFixture f;
    g_captureCalls = 0;
    jitRunLoop(f, "~> L\nblock:\n    cap(1)\n    break L\n    cap(2)\n", "exp_demo.block",
               [&](biu_object *m) { defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture)); });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 1);
}

TEST_CASE("LoopLowering.JitBlockFallsThrough", "[ExpLowering][loop]")
{
    // 没有 break 时块区域正常走完，之后的语句继续执行
    ExpFixture f;
    g_captureCalls = 0;
    jitRunLoop(f, "block:\n    cap(1)\ncap(2)\n", "exp_demo.block_ft",
               [&](biu_object *m) { defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture)); });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 2);
}

TEST_CASE("LoopLowering.JitForIterable", "[ExpLowering][loop]")
{
    // for 循环走迭代协议：Iterable → iter() 取迭代器 → 逐次 done() / next()
    ExpFixture f;
    g_capArgs.clear();
    g_iterPos = 0;
    g_iterTotal = 3;
    g_iterCalls = 0;
    biu_object *iterator = makeMockIterator(f, "exp_demo.Iterator");
    biu_object *iterable = makeMockIterable(f);
    g_iterableInner = iterator;
    jitRunLoop(f, "for v in items:\n    cap(v)\n", "exp_demo.for",
               [&](biu_object *m) {
                   defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockRecord));
                   defineAmbient(f, m, "items", (biu_ptr)iterable);
               });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_iterCalls == 1);        // iter() 只调一次
    CHECK(g_capArgs.size() == 3);   // 体执行 3 次
    // 迭代变量每次拿到下一个元素（0 / 1 / 2）——断言取到的对象是 Int 且序列递增
    for (size_t i = 0; i < g_capArgs.size(); ++i)
    {
        REQUIRE(g_capArgs[i] != nullptr);
        INFO("element " << i);
        CHECK(biu_int_impl_of(&f.ctx, g_capArgs[i])->limbs[0] == i);
    }
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr);
}

TEST_CASE("LoopLowering.JitForIteratorDirect", "[ExpLowering][loop]")
{
    // 迭代对象本身已是迭代器 → 直接使用，不调 iter()
    ExpFixture f;
    g_capArgs.clear();
    g_iterPos = 0;
    g_iterTotal = 2;
    g_iterCalls = 0;
    biu_object *iterator = makeMockIterator(f, "exp_demo.Iterator2");
    g_iterableInner = nullptr;
    jitRunLoop(f, "for v in items:\n    cap(v)\n", "exp_demo.for_direct",
               [&](biu_object *m) {
                   defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockRecord));
                   defineAmbient(f, m, "items", (biu_ptr)iterator);
               });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_iterCalls == 0); // 未经过 Iterable 分支
    CHECK(g_capArgs.size() == 2);
}

TEST_CASE("LoopLowering.JitForRejectsNonIterable", "[ExpLowering][loop]")
{
    // 迭代对象不满足 builtin.Iterable / Iterator → 运行期置错且不进入循环
    ExpFixture f;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.for_bad");
    defineAmbient(f, mod, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture));
    AST finalAst = compileSource("for v in 1:\n    cap(v)\n");
    auto module = generateModule(finalAst, "exp_demo.for_bad", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.for_bad");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    f.ctx.entryDepth = 1;
    fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    f.ctx.entryDepth = 0;
    CHECK(f.ctx.exception != nullptr); // 迭代对象类型不满足约束
    CHECK(g_captureCalls == 0);    // 体未执行
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr);
}

TEST_CASE("LoopLowering.JitWhileNonBoolCondition", "[ExpLowering][loop]")
{
    // 条件不是 builtin.Bool → 运行期置错，不进入循环
    ExpFixture f;
    g_captureCalls = 0;
    biu_object *mod = f.makeModuleShell("exp_demo.while_bad");
    defineAmbient(f, mod, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture));
    AST finalAst = compileSource("while 1:\n    cap(1)\n");
    auto module = generateModule(finalAst, "exp_demo.while_bad", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.while_bad");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    f.ctx.entryDepth = 1;
    fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    f.ctx.entryDepth = 0;
    CHECK(f.ctx.exception != nullptr);
    CHECK(g_captureCalls == 0);
}

TEST_CASE("LoopLowering.ForVarScope", "[ExpLowering][loop]")
{
    // 迭代变量只在语句体内可见：体外引用 → 代码生成阶段报「未定义标识符」
    //（词法作用域在生成期解析：块作用域退出后名字不可见，见 docs/grammar/loop.md §5）
    ExpFixture f;
    // 注意：compileSource 内部用 REQUIRE，不能在 CHECK_THROWS 里调用（嵌套断言非法）
    const AST astBad = compileSource("for v in items:\n    pass\ncap(v)\n");
    const AST astOk = compileSource("for v in items:\n    cap(v)\n");
    CHECK_THROWS(generateIR(mlirContext(), astBad, u8"exp_demo.for_scope_bad", false,
                            std::vector<std::u8string>{u8"items", u8"cap"}));
    // 体内可见：不报错
    CHECK_NOTHROW(generateIR(mlirContext(), astOk, u8"exp_demo.for_scope_ok", false,
                             std::vector<std::u8string>{u8"items", u8"cap"}));
}

TEST_CASE("LoopLowering.ForVarNotModuleClosure", "[ExpLowering][loop]")
{
    // 迭代变量是函数栈帧的局部变量，不进模块 closure（var.md §2）
    ExpFixture f;
    g_capArgs.clear();
    g_iterPos = 0;
    g_iterTotal = 1;
    biu_object *iterator = makeMockIterator(f, "exp_demo.Iterator3");
    biu_object *mod = f.makeModuleShell("exp_demo.for_scope");
    defineAmbient(f, mod, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockRecord));
    defineAmbient(f, mod, "items", (biu_ptr)iterator);
    const size_t varsBefore = moduleVarNames(mod).size();
    AST finalAst = compileSource("for v in items:\n    cap(v)\n");
    auto module = generateModule(finalAst, "exp_demo.for_scope", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$exp_demo.for_scope");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);
    CHECK(f.ctx.exception == nullptr);
    CHECK(moduleVarNames(mod).size() == varsBefore); // 没有新增模块变量
    CHECK(moduleVarRaw(mod, "v") == nullptr);
}

TEST_CASE("LoopLowering.MlirDemoWhile", "[ExpLowering][loop]")
{
    // 示例 grammar_test/control/demo_while.biu（loop.md §7）：
    //   let n: Any = 0 / while True: n = 1; break
    ExpFixture f;
    const std::string text = generateText(compileExample("demo_while", "control"),
                                          "control_demo.demo_while");
    CHECK(text.find("biu_module$init$control_demo.demo_while") != std::string::npos);
    CHECK(text.find("cf.cond_br") != std::string::npos); // while 的条件分支
    CHECK(text.find("biu_bool_test") != std::string::npos);
    CHECK(text.find("no predecessors") == std::string::npos); // 死块已被剪除
}

TEST_CASE("LoopLowering.JitDemoWhile", "[ExpLowering][loop]")
{
    // 示例真执行：`while True` 第一轮就把 n 置 1 并 break → 循环只跑一轮、正常返回
    ExpFixture f;
    biu_ptr callerFrameBefore = biu_frame_current(&f.ctx);
    AST finalAst = compileExample("demo_while", "control");
    biu_object *mod = f.makeModuleShell("control_demo.demo_while");
    auto module = generateModule(finalAst, "control_demo.demo_while", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$control_demo.demo_while");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    biu_ptr returned = fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);

    CHECK(returned == (biu_ptr)mod);   // init 契约
    CHECK(f.ctx.exception == nullptr);     // break 正常跳出，无运行期错误
    CHECK(biu_frame_current(&f.ctx) == callerFrameBefore);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr); // 帧已断链
}

TEST_CASE("LoopLowering.JitDemoBlock", "[ExpLowering][loop]")
{
    // 示例 grammar_test/control/demo_block.biu（loop.md §7）：
    //   let x: Any = 0 / ~> L block: x = 1; break L; x = 2（死代码）
    // 真执行：块跑一次、break L 跳出、x = 2 不执行
    ExpFixture f;
    biu_ptr callerFrameBefore = biu_frame_current(&f.ctx);
    AST finalAst = compileExample("demo_block", "control");
    biu_object *mod = f.makeModuleShell("control_demo.demo_block");
    auto module = generateModule(finalAst, "control_demo.demo_block", moduleVarNames(mod));
    auto engine = makeEngine(module.release());
    REQUIRE(engine != nullptr);
    auto addr = engine->lookup("biu_module$init$control_demo.demo_block");
    REQUIRE(static_cast<bool>(addr));
    auto fn = reinterpret_cast<biu_ptr (*)(runtime_ctx *, biu_ptr, biu_ptr)>(addr.get());
    biu_ptr returned = fn(&f.ctx, (biu_ptr)mod, (biu_ptr)f.state->emptyTuple);

    CHECK(returned == (biu_ptr)mod);
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_current(&f.ctx) == callerFrameBefore);
    CHECK(biu_slot_ptr(f.bottom->value[BIU_FRAME_NEXT]) == nullptr);
}

TEST_CASE("LoopLowering.JitLoopBodyVar", "[ExpLowering][loop]")
{
    // 循环体内的 let 每轮重新定义（同一帧槽），体内可见
    ExpFixture f;
    g_captureCalls = 0;
    g_stepCalls = 0;
    g_stepLimit = 2;
    jitRunLoop(f, "while step():\n    let y: Any = 7\n    cap(y)\n", "exp_demo.loop_bodyvar",
               [&](biu_object *m) {
                   defineAmbient(f, m, "cap", (biu_ptr)makeFuncObject(f, "cap", {std::nullopt}, &mockCapture));
                   defineAmbient(f, m, "step", (biu_ptr)makeFuncObject(f, "step", {}, &mockStep));
               });
    CHECK(f.ctx.exception == nullptr);
    CHECK(g_captureCalls == 2); // 两轮各定义一次
    REQUIRE(g_captured != nullptr);
    CHECK(biu_int_impl_of(&f.ctx, g_captured)->limbs[0] == 7);
}

TEST_CASE("ExpLowering.JitConvert", "[ExpLowering]")
{
    // `@op(Operator.Convert)` + builtin `convert(obj, type)` 的 JIT 端到端：
    // 源类 A 的 -> B / -> C 两条实现按目标类型精确分派。
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_convert");
    CHECK(f.ctx.exception == nullptr);

    biu_ptr clsA = moduleVarRaw(mod, "A");
    biu_ptr clsB = moduleVarRaw(mod, "B");
    biu_ptr clsC = moduleVarRaw(mod, "C");
    biu_ptr a = moduleVarRaw(mod, "a");
    biu_ptr b = moduleVarRaw(mod, "b");
    biu_ptr c = moduleVarRaw(mod, "c");
    REQUIRE(clsA != nullptr);
    REQUIRE(clsB != nullptr);
    REQUIRE(clsC != nullptr);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(c != nullptr);

    CHECK(((biu_object *)b)->type == clsB);
    CHECK(((biu_object *)c)->type == clsC);

    // 无重载目标 -> 运行期错误（无隐式恒等回退）
    ExpFixture f2;
    biu_object *mod2 = f2.makeModuleShell("exp_demo.convert_missing");
    biu_ptr returned = jitRunSource(f2,
                                    "class D:\n"
                                    "    let x: Int = 0\n"
                                    "let d: Any = D()\n"
                                    "convert(d, Int)\n",
                                    "exp_demo.convert_missing", mod2);
    CHECK(returned == (biu_ptr)mod2);
    CHECK(f2.ctx.exception != nullptr);
}

TEST_CASE("ExpLowering.JitStrLiteral", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_str");
    CHECK(f.ctx.exception == nullptr);

    auto intValue = [&](biu_ptr v) {
        const biu_int_impl *impl = biu_int_impl_of(&f.ctx, v);
        REQUIRE(impl != nullptr);
        REQUIRE(impl->size >= 0);
        REQUIRE((size_t)impl->size <= sizeof(uint64_t) / sizeof(mp_limb_t));
        uint64_t out = 0;
        for (size_t i = 0; i < (size_t)impl->size; ++i)
            out |= (uint64_t)impl->limbs[i] << (i * GMP_LIMB_BITS);
        return out;
    };

    biu_ptr s = moduleVarRaw(mod, "s");
    biu_ptr e = moduleVarRaw(mod, "e");
    biu_ptr n = moduleVarRaw(mod, "n");
    biu_ptr b = moduleVarRaw(mod, "b");
    biu_ptr d = moduleVarRaw(mod, "d");
    biu_ptr add = moduleVarRaw(mod, "add");
    biu_ptr lt = moduleVarRaw(mod, "lt");
    biu_ptr c = moduleVarRaw(mod, "c");
    biu_ptr o = moduleVarRaw(mod, "o");
    biu_ptr z = moduleVarRaw(mod, "z");
    biu_ptr zlen = moduleVarRaw(mod, "zlen");
    biu_ptr zsize = moduleVarRaw(mod, "zsize");
    biu_ptr total = moduleVarRaw(mod, "total");
    REQUIRE(s != nullptr);
    REQUIRE(e != nullptr);
    REQUIRE(n != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(d != nullptr);
    REQUIRE(add != nullptr);
    REQUIRE(lt != nullptr);
    REQUIRE(c != nullptr);
    REQUIRE(o != nullptr);
    REQUIRE(z != nullptr);
    REQUIRE(zlen != nullptr);
    REQUIRE(zsize != nullptr);
    REQUIRE(total != nullptr);
    CHECK(biu_str_is(&f.ctx, s));
    CHECK(biu_str_is(&f.ctx, e));
    CHECK(biu_str_is(&f.ctx, d));
    CHECK(biu_str_is(&f.ctx, add));
    CHECK(biu_str_is(&f.ctx, c));
    CHECK(biu_str_is(&f.ctx, z));
    CHECK(intValue(n) == 5);
    CHECK(intValue(b) == 5);
    CHECK(intValue(total) == 3);
    CHECK(intValue(zlen) == 1);
    CHECK(intValue(zsize) == 1);
    CHECK(intValue(o) == 0x1F600);
    CHECK(lt == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));

    auto bytesOf = [&](biu_ptr str) {
        const biu_bytes *impl = biu_str_impl_of(&f.ctx, str);
        REQUIRE(impl != nullptr);
        return std::string(reinterpret_cast<const char *>(impl->value), impl->size);
    };
    CHECK(bytesOf(d) == "\xC3\xA9\xC3\xA9");
    CHECK(bytesOf(add) == "abcd");
    CHECK(bytesOf(z) == std::string("\0", 1));
}


TEST_CASE("ExpLowering.JitFloat", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_float");
    CHECK(f.ctx.exception == nullptr);

    biu_ptr sum = moduleVarRaw(mod, "sum");
    biu_ptr lt = moduleVarRaw(mod, "lt");
    biu_ptr intSum = moduleVarRaw(mod, "intSum");
    REQUIRE(sum != nullptr);
    REQUIRE(lt != nullptr);
    REQUIRE(intSum != nullptr);
    CHECK(biu_float_is(&f.ctx, sum));
    double d = 0.0;
    REQUIRE(biu_float_to_double(&f.ctx, sum, &d));
    CHECK(d == 5.0);
    CHECK(lt == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));

    const biu_int_impl *impl = biu_int_impl_of(&f.ctx, intSum);
    REQUIRE(impl != nullptr);
    REQUIRE(impl->size == 1);
    CHECK(impl->limbs[0] == 5);
}


TEST_CASE("ExpLowering.JitList", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_list");
    CHECK(f.ctx.exception == nullptr);
    biu_ptr list = moduleVarRaw(mod, "l");
    REQUIRE(list != nullptr);
    CHECK(biu_list_is(&f.ctx, list));
    size_t n = 0;
    REQUIRE(biu_list_size_of(&f.ctx, list, &n));
    CHECK(n == 2);
    const biu_tuple *impl = biu_list_impl_of(&f.ctx, list);
    REQUIRE(impl != nullptr);
    const biu_int_impl *v0 = biu_int_impl_of(&f.ctx, impl->value[0]);
    const biu_int_impl *v1 = biu_int_impl_of(&f.ctx, impl->value[1]);
    REQUIRE(v0 != nullptr);
    REQUIRE(v1 != nullptr);
    CHECK(v0->size == 1);
    CHECK(v0->limbs[0] == 2);
    CHECK(v1->size == 1);
    CHECK(v1->limbs[0] == 7);
    biu_ptr sum = moduleVarRaw(mod, "sum");
    REQUIRE(sum != nullptr);
    const biu_int_impl *si = biu_int_impl_of(&f.ctx, sum);
    REQUIRE(si != nullptr);
    CHECK(si->size == 1);
    CHECK(si->limbs[0] == 13);
    biu_ptr found = moduleVarRaw(mod, "found");
    REQUIRE(found != nullptr);
    const biu_int_impl *fi = biu_int_impl_of(&f.ctx, found);
    REQUIRE(fi != nullptr);
    CHECK(fi->size == 1);
    CHECK(fi->limbs[0] == 1);
}



TEST_CASE("ExpLowering.JitListRef", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_list_ref");
    CHECK(f.ctx.exception == nullptr);
    biu_ptr list = moduleVarRaw(mod, "l");
    biu_ptr v = moduleVarRaw(mod, "v");
    REQUIRE(list != nullptr);
    REQUIRE(v != nullptr);
    const biu_tuple *impl = biu_list_impl_of(&f.ctx, list);
    REQUIRE(impl != nullptr);
    const biu_int_impl *li = biu_int_impl_of(&f.ctx, impl->value[0]);
    const biu_int_impl *vi = biu_int_impl_of(&f.ctx, v);
    REQUIRE(li != nullptr);
    REQUIRE(vi != nullptr);
    CHECK(li->size == 1);
    CHECK(li->limbs[0] == 1);
    CHECK(vi->size == 1);
    CHECK(vi->limbs[0] == 1);
}


TEST_CASE("ExpLowering.JitFloatLiteral", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_float_literal");
    CHECK(f.ctx.exception == nullptr);
    auto asDouble = [&](const char *name) {
        biu_ptr p = moduleVarRaw(mod, name);
        REQUIRE(p != nullptr);
        double d = 0.0;
        REQUIRE(biu_float_to_double(&f.ctx, p, &d));
        return d;
    };
    CHECK(asDouble("a") == 1.5);
    CHECK(asDouble("b") == 0.5);
    CHECK(asDouble("c") == 1000.0);
    CHECK(asDouble("d") == 0.0);
    CHECK(asDouble("n") == -1.5);
    CHECK(asDouble("sum") == 2.0);
    CHECK(asDouble("plus") == 3.5);
    CHECK(moduleVarRaw(mod, "lt") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));
}

TEST_CASE("ExpLowering.FloatLiteralErrors", "[ExpLowering]")
{
    CHECK_THROWS_WITH(generateText(compileSource("let x: Any = 1e999\n"), "test.mod"),
                      Catch::Matchers::ContainsSubstring("超出 binary64"));
}


TEST_CASE("ExpLowering.JitTypeSpecializationDefaults", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_type_specialization_defaults");
    CHECK(f.ctx.exception == nullptr);
    auto asInt = [&](const char *name) {
        biu_ptr p = moduleVarRaw(mod, name);
        REQUIRE(p != nullptr);
        const biu_int_impl *i = biu_int_impl_of(&f.ctx, p);
        REQUIRE(i != nullptr);
        REQUIRE(i->size == 1);
        return static_cast<int64_t>(i->limbs[0]);
    };
    CHECK(moduleVarRaw(mod, "p") != nullptr);
    CHECK(moduleVarRaw(mod, "e") != nullptr);
    CHECK(moduleVarRaw(mod, "b") != nullptr);
    CHECK(moduleVarRaw(mod, "d") != nullptr);
    CHECK(asInt("v") == 1);
    CHECK(asInt("gv") == 1);
    biu_ptr w = moduleVarRaw(mod, "w");
    REQUIRE(w != nullptr);
    CHECK(((biu_object *)w)->head.type == GC_TYPE_OBJECT);
    biu_ptr l = moduleVarRaw(mod, "l");
    REQUIRE(l != nullptr);
    size_t n = 0;
    CHECK(biu_list_size_of(&f.ctx, l, &n));
    CHECK(n == 2);
}


TEST_CASE("ExpLowering.JitTypeSpecializationRequiresBraces", "[ExpLowering]")
{
    {
        ExpFixture f;
        biu_object *mod = f.makeModuleShell("exp_demo.bad_list");
        jitRunSource(f, "let l: Any = List()\n", "exp_demo.bad_list", mod);
        CHECK(moduleVarRaw(mod, "l") == nullptr);
    }
    {
        ExpFixture f;
        biu_object *mod = f.makeModuleShell("exp_demo.bad_class");
        jitRunSource(f,
                     "class C{T: Any = Int}:\n"
                     "    let dummy: Any = 1\n"
                     "let c: Any = C()\n",
                     "exp_demo.bad_class", mod);
        CHECK(moduleVarRaw(mod, "c") == nullptr);
    }
    {
        ExpFixture f;
        biu_object *mod = f.makeModuleShell("exp_demo.bad_func");
        jitRunSource(f,
                     "def f{T: Any = Int}(x: Any) -> Any:\n"
                     "    return x\n"
                     "let v: Any = f(1)\n",
                     "exp_demo.bad_func", mod);
        CHECK(moduleVarRaw(mod, "v") == nullptr);
    }
}


TEST_CASE("ExpLowering.JitTypeDefaultClosureCapture", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = f.makeModuleShell("exp_demo.type_default_closure");
    jitRunSource(f,
                 "def makeC() -> Any:\n"
                 "    let D: Any = Int\n"
                 "    class C{T: Any = D}:\n"
                 "        let dummy: Any = 1\n"
                 "    return C{}()\n"
                 "def makeF() -> Any:\n"
                 "    let D: Any = Int\n"
                 "    def f{T: Any = D}(x: Any) -> Any:\n"
                 "        return x\n"
                 "    return f{}(1)\n"
                 "let c: Any = makeC()\n"
                 "let v: Any = makeF()\n",
                 "exp_demo.type_default_closure", mod);
    CHECK(moduleVarRaw(mod, "c") != nullptr);
    biu_ptr v = moduleVarRaw(mod, "v");
    REQUIRE(v != nullptr);
    const biu_int_impl *vi = biu_int_impl_of(&f.ctx, v);
    REQUIRE(vi != nullptr);
    CHECK(vi->size == 1);
    CHECK(vi->limbs[0] == 1);
}


TEST_CASE("ExpLowering.JitDict", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_dict");
    CHECK(f.ctx.exception == nullptr);
    auto asInt = [&](const char *name) {
        biu_ptr p = moduleVarRaw(mod, name);
        REQUIRE(p != nullptr);
        const biu_int_impl *i = biu_int_impl_of(&f.ctx, p);
        REQUIRE(i != nullptr);
        REQUIRE(i->size <= 1);
        return i->size == 0 ? 0 : static_cast<int64_t>(i->limbs[0]);
    };
    CHECK(moduleVarRaw(mod, "h") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(moduleVarRaw(mod, "da") != nullptr);
    CHECK(moduleVarRaw(mod, "daa") == nullptr);
    CHECK(asInt("s") == 2);
    CHECK(asInt("f") == 2);
    CHECK(asInt("total") == 5); // remove(1) 后只剩 2 + 3
    biu_ptr v = moduleVarRaw(mod, "v");
    const biu_bytes *vb = biu_str_impl_of(&f.ctx, v);
    REQUIRE(vb != nullptr);
    CHECK(vb->size == 1);
    CHECK(vb->value[0] == 'x');
    biu_ptr r = moduleVarRaw(mod, "r");
    const biu_bytes *rb = biu_str_impl_of(&f.ctx, r);
    REQUIRE(rb != nullptr);
    CHECK(rb->size == 1);
    CHECK(rb->value[0] == 'x');

    biu_ptr dict = moduleVarRaw(mod, "d");
    REQUIRE(dict != nullptr);
    biu_ptr sz = biu_dict_size(&f.ctx, dict);
    REQUIRE(sz != nullptr);
    pinGCItem(f.state, sz);
    const biu_int_impl *si = biu_int_impl_of(&f.ctx, sz);
    REQUIRE(si != nullptr);
    REQUIRE(si->size == 1);
    CHECK(si->limbs[0] == 2);
}


TEST_CASE("ExpLowering.JitListDictLiterals", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_list_dict_literals");
    CHECK(f.ctx.exception == nullptr);
    biu_ptr a = moduleVarRaw(mod, "a");
    REQUIRE(a != nullptr);
    size_t an = 99;
    CHECK(biu_list_size_of(&f.ctx, a, &an));
    CHECK(an == 0);
    biu_ptr b = moduleVarRaw(mod, "b");
    REQUIRE(b != nullptr);
    size_t n = 0;
    CHECK(biu_list_size_of(&f.ctx, b, &n));
    CHECK(n == 3);
    biu_ptr e = moduleVarRaw(mod, "e");
    REQUIRE(e != nullptr);
    biu_ptr es = biu_dict_size(&f.ctx, e);
    REQUIRE(es != nullptr);
    pinGCItem(f.state, es);
    const biu_int_impl *ei = biu_int_impl_of(&f.ctx, es);
    REQUIRE(ei != nullptr);
    REQUIRE(ei->size == 1);
    CHECK(ei->limbs[0] == 2);
    biu_ptr nest = moduleVarRaw(mod, "nest");
    REQUIRE(nest != nullptr);
    size_t nn = 0;
    CHECK(biu_list_size_of(&f.ctx, nest, &nn));
    CHECK(nn == 2);
}


TEST_CASE("ExpLowering.JitListDictLiteralsError", "[ExpLowering]")
{
    ExpFixture f;
    (void)jitRunExample(f, "demo_list_dict_literals_error");
    CHECK(f.ctx.exception != nullptr);
}


TEST_CASE("ExpLowering.JitExceptionBasic", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_basic");
    CHECK(f.ctx.exception == nullptr);
    biu_ptr result = moduleVarRaw(mod, "result");
    REQUIRE(result != nullptr);
    const biu_int_impl *ri = biu_int_impl_of(&f.ctx, result);
    REQUIRE(ri != nullptr);
    REQUIRE(ri->size == 1);
    CHECK(ri->limbs[0] == 1);
}


static int64_t intValueOf(ExpFixture &f, biu_ptr p)
{
    const biu_int_impl *i = biu_int_impl_of(&f.ctx, p);
    REQUIRE(i != nullptr);
    REQUIRE(i->size <= 1);
    return i->size == 0 ? 0 : static_cast<int64_t>(i->limbs[0]);
}

TEST_CASE("ExpLowering.JitExceptionFinally", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_finally", true);
    // 未捕获异常由入口边界报告并清空
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "log")) == 7);
}

TEST_CASE("ExpLowering.JitExceptionNone", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_none");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "result")) == 3);
}

TEST_CASE("ExpLowering.JitExceptionLegacy", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_legacy");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "result")) == 5);
}


TEST_CASE("ExpLowering.JitExceptionReturn", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_return");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "log")) == 7);
    CHECK(intValueOf(f, moduleVarRaw(mod, "result")) == 1);
}

TEST_CASE("ExpLowering.JitExceptionBreak", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_break");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "log")) == 7);
}

TEST_CASE("ExpLowering.JitExceptionContinue", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_continue");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "log")) == 7);
}


TEST_CASE("ExpLowering.JitExceptionChain", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_chain");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "result")) == 2);
}


TEST_CASE("ExpLowering.JitExceptionFinallyNormal", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_finally_normal");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "log")) == 7);
}


TEST_CASE("ExpLowering.JitExceptionNested", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_exception_nested");
    CHECK(f.ctx.exception == nullptr);
    CHECK(intValueOf(f, moduleVarRaw(mod, "result")) == 2);
}

TEST_CASE("ExpLowering.JitSetLiterals", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_set_literals");
    CHECK(f.ctx.exception == nullptr);
    biu_ptr s = moduleVarRaw(mod, "s");
    REQUIRE(s != nullptr);
    CHECK(biu_set_is(&f.ctx, s));
    CHECK(intValueOf(f, biu_set_size(&f.ctx, s)) == 3);
    CHECK(biu_set_has(&f.ctx, s, biu_int_from_i64(&f.ctx, 2)) ==
          biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(biu_set_has(&f.ctx, s, biu_int_from_i64(&f.ctx, 9)) ==
          biu_builtin_var_at(&f.ctx, BIU_BUILTIN_FALSE));

    biu_ptr s1 = moduleVarRaw(mod, "s1");
    REQUIRE(s1 != nullptr);
    CHECK(intValueOf(f, biu_set_size(&f.ctx, s1)) == 1);
    biu_ptr sTrail = moduleVarRaw(mod, "sTrail");
    REQUIRE(sTrail != nullptr);
    CHECK(intValueOf(f, biu_set_size(&f.ctx, sTrail)) == 2);

    biu_ptr iter = biu_set_iter(&f.ctx, s);
    if (iter != nullptr)
        pinGCItem(f.state, iter);
    REQUIRE(iter != nullptr);
    CHECK(intValueOf(f, biu_set_iter_next(&f.ctx, iter)) == 3);
    CHECK(intValueOf(f, biu_set_iter_next(&f.ctx, iter)) == 1);
    CHECK(intValueOf(f, biu_set_iter_next(&f.ctx, iter)) == 2);
    CHECK(biu_set_iter_done(&f.ctx, iter));
}

TEST_CASE("ExpLowering.JitSetLiteralsError", "[ExpLowering]")
{
    ExpFixture f;
    (void)jitRunExample(f, "demo_set_literals_error");
    CHECK(f.ctx.exception != nullptr);
}

TEST_CASE("ExpLowering.JitDictDuplicateKey", "[ExpLowering]")
{
    ExpFixture f;
    (void)jitRunExample(f, "demo_dict_duplicate");
    CHECK(f.ctx.exception != nullptr);
}


TEST_CASE("ExpLowering.JitSet", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_set");
    CHECK(f.ctx.exception == nullptr);
    auto asInt = [&](const char *name) {
        biu_ptr p = moduleVarRaw(mod, name);
        REQUIRE(p != nullptr);
        const biu_int_impl *i = biu_int_impl_of(&f.ctx, p);
        REQUIRE(i != nullptr);
        REQUIRE(i->size <= 1);
        return i->size == 0 ? 0 : static_cast<int64_t>(i->limbs[0]);
    };
    CHECK(moduleVarRaw(mod, "h") == biu_builtin_var_at(&f.ctx, BIU_BUILTIN_TRUE));
    CHECK(asInt("n") == 2);
    CHECK(asInt("f") == 2);
    CHECK(asInt("r") == 1);
    CHECK(asInt("total") == 2);
    biu_ptr s = moduleVarRaw(mod, "s");
    REQUIRE(s != nullptr);
    CHECK(asInt("n") == 2);
}

TEST_CASE("ExpLowering.JitSetOperators", "[ExpLowering]")
{
    ExpFixture f;
    biu_object *mod = jitRunExample(f, "demo_set_operators");
    CHECK(f.ctx.exception == nullptr);
    auto collect = [&](const char *name) {
        biu_ptr s = moduleVarRaw(mod, name);
        REQUIRE(s != nullptr);
        CHECK(biu_set_is(&f.ctx, s));
        std::vector<int64_t> out;
        biu_ptr iter = biu_set_iter(&f.ctx, s);
        REQUIRE(iter != nullptr);
        while (!biu_set_iter_done(&f.ctx, iter))
            out.push_back(intValueOf(f, biu_set_iter_next(&f.ctx, iter)));
        return out;
    };
    CHECK(collect("inter") == std::vector<int64_t>{3, 2});
    CHECK(collect("diff") == std::vector<int64_t>{1});
    CHECK(collect("uni") == std::vector<int64_t>{1, 2, 3});
    CHECK(collect("sym") == std::vector<int64_t>{1, 3});
    CHECK(collect("empty").empty());
}
