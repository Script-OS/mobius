// MLIR 生成测试：纯 $IR 规则集 AST → MLIR（src/biuc/mlir_gen.hpp）
//
// 独立于 unit_test（非 Catch2，单独注册 ctest 用例，仿 mlir_smoke_test）：
// 本用例包含 mlir_gen.hpp（header-only），需链接 libMLIR.so + 系统 libLLVM-20.so
//（C++ API 实现全部位于 libMLIR.so）并持有 MLIR 头路径。
//
// 覆盖（docs/compile.md §3/§9、docs/runtime/layout.md §6.2、docs/runtime/runtime.h）：
// - generateIR 输入一个新的 MLIR 上下文（C++ API：DialectRegistry 注册 func/llvm 方言
//   后构造 MLIRContext），返回 OwningOpRef<ModuleOp>（builtin.module）；
// - 表驱动：$IR 规则 → 生成回调（irGenTable，RuleKey → IrGenHandler），子节点经
//   irDispatch 通用分派；$IR/module 的子节点（$IR/func）生成的 MLIR 节点被添加到
//   当前创建的 MLIR module 中（body 内恰 2 个 func.func）；
// - $IR/func 的 sym_name 按 subId 区分 biu_module$init$<名> / biu_module$macro$<名>
//   （名 = 模块名逐段 mangle：纯 ASCII 段原样（'.' 保留）、含非 ASCII 段整体 base64
//   （b64$ 前缀、'+'→'_'、'/'→'$'、无填充），见 mlir_gen.hpp irMangleModuleName），
//   function_type = (ptr, ptr, ptr) -> ptr（BIU_FN）；
// - 错误路径：根非 $IR/module、未知 $IR 节点、$IR/module 子节点非 AST、$IR/func
//   subId 非法 → 抛 error。

#include "../src/biuc/mlir_gen.hpp"

#include <cstdio>
#include <string>

using namespace biuc;

namespace
{
    int failures = 0;

#define CHECK(cond)                                                                      \
    do                                                                                   \
    {                                                                                    \
        if (!(cond))                                                                     \
        {                                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

    // 手构 $IR/module：子0 = $IR/func（subId 0，init）承载空 commonBlock、
    // 子1 = $IR/func（subId 1，macro）承载空 commonBlock（本轮不降级函数体）。
    AST makeModule()
    {
        AST module;
        module.rule = RuleKey{IR_RULE_SET, u8"module"};
        module.subId = 0;
        module.filename = std::make_shared<std::string>("test.biu");

        auto makeFunc = [&module](size_t subId) {
            AST func;
            func.rule = RuleKey{IR_RULE_SET, u8"func"};
            func.subId = subId;
            func.filename = module.filename;
            AST block;
            block.rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"};
            block.filename = module.filename;
            func.subNodes = {std::move(block)};
            return func;
        };
        module.subNodes = {makeFunc(0), makeFunc(1)};
        return module;
    }

    // 断言 op 为 func.func 且 sym_name / function_type 符合 BIU_FN 契约。
    void checkFuncOp(mlir::func::FuncOp op, const char *expectSymName)
    {
        // op 名 = "func.func"
        CHECK(op->getName().getStringRef() == "func.func");
        // sym_name == 期望入口符号
        CHECK(op.getSymName() == expectSymName);
        // function_type：FunctionType，3 入 1 出，全部为 llvm.ptr（BIU_FN 签名）
        mlir::FunctionType ft = op.getFunctionType();
        CHECK(ft.getNumInputs() == 3);
        CHECK(ft.getNumResults() == 1);
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getInput(0)));
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getInput(1)));
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getInput(2)));
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getResult(0)));
        // 函数体：本轮为空（1 个 region，含 1 个空 block、无 block 参数）
        CHECK(op.getBody().getBlocks().size() == 1);
        CHECK(op.getBody().front().empty());
    }
} // namespace

int main()
{
    // 输入一个新的 MLIR 上下文（C++ API：注册 func / llvm 方言后构造；调用方持有，
    // 函数只读使用。OwningOpRef 声明于其后 → 先于 ctx 析构，顺序正确）。
    mlir::DialectRegistry registry;
    registry.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
    mlir::MLIRContext ctx(registry);

    // 正常路径：$IR/module → ModuleOp
    auto module = generateIR(ctx, makeModule(), u8"test.mod");
    CHECK(module); // OwningOpRef 非空

    // module op 名 = "builtin.module"
    CHECK(module->getOperationName() == "builtin.module");

    // body 内恰 2 个 func.func：init 入口在前、macro 入口在后
    auto funcs = module->getBodyRegion().front().getOps<mlir::func::FuncOp>();
    auto it = funcs.begin();
    CHECK(it != funcs.end());
    checkFuncOp(*it, "biu_module$init$test.mod");
    ++it;
    CHECK(it != funcs.end());
    checkFuncOp(*it, "biu_module$macro$test.mod");
    ++it;
    CHECK(it == funcs.end());

    // 正常路径（UTF-8 模块名）：非 ASCII 段整体 base64（b64$ 前缀）、段间 '.' 保留。
    // 精确值：base64Encode("测试") = "5rWL6K_V"（标准 base64 "5rWL6K+V" 的 '+'→'_'）、
    //         base64Encode("模块") = "5qih5Z2X"（无 +/ 变体字符）。
    {
        auto zh = generateIR(ctx, makeModule(), u8"测试.模块");
        CHECK(zh); // OwningOpRef 非空
        auto funcs2 = zh->getBodyRegion().front().getOps<mlir::func::FuncOp>();
        auto it2 = funcs2.begin();
        CHECK(it2 != funcs2.end());
        checkFuncOp(*it2, "biu_module$init$b64$5rWL6K_V.b64$5qih5Z2X");
        ++it2;
        CHECK(it2 != funcs2.end());
        checkFuncOp(*it2, "biu_module$macro$b64$5rWL6K_V.b64$5qih5Z2X");
        ++it2;
        CHECK(it2 == funcs2.end());
        // 字符集断言：mangle 后符号仅含 [A-Za-z0-9_$.]（无 '+'、'/'、'='）
        for (auto op : funcs2)
        {
            llvm::StringRef name = op.getSymName();
            for (char c : name)
                CHECK((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
                      || c == '_' || c == '$' || c == '.');
        }
    }

    // 正常路径（混合段）：ASCII 段原样保留、非 ASCII 段单独 base64，段间 '.' 保留
    {
        auto mixed = generateIR(ctx, makeModule(), u8"a.测试");
        CHECK(mixed); // OwningOpRef 非空
        auto funcs3 = mixed->getBodyRegion().front().getOps<mlir::func::FuncOp>();
        auto it3 = funcs3.begin();
        CHECK(it3 != funcs3.end());
        checkFuncOp(*it3, "biu_module$init$a.b64$5rWL6K_V");
        ++it3;
        CHECK(it3 != funcs3.end());
        checkFuncOp(*it3, "biu_module$macro$a.b64$5rWL6K_V");
        ++it3;
        CHECK(it3 == funcs3.end());
    }

    // 错误路径 1：根非 $IR/module → 抛错
    {
        AST bad;
        bad.rule = RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"};
        bad.filename = std::make_shared<std::string>("bad.biu");
        try
        {
            generateIR(ctx, bad, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("$IR/module") != std::string::npos);
        }
    }

    // 错误路径 2：$IR/module 直接子节点为未知 $IR 节点 → 抛「未实现」
    {
        AST unknown;
        unknown.rule = RuleKey{IR_RULE_SET, u8"macro_stmt"}; // 本轮未实现运行期注册语义
        unknown.filename = std::make_shared<std::string>("u.biu");
        AST mod2;
        mod2.rule = RuleKey{IR_RULE_SET, u8"module"};
        mod2.filename = unknown.filename;
        mod2.subNodes = {std::move(unknown)};
        try
        {
            generateIR(ctx, mod2, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("未实现") != std::string::npos);
        }
    }

    // 错误路径 3：$IR/func 的 subId 非法 → 抛错
    {
        AST func;
        func.rule = RuleKey{IR_RULE_SET, u8"func"};
        func.subId = 7;
        func.filename = std::make_shared<std::string>("f.biu");
        AST mod3;
        mod3.rule = RuleKey{IR_RULE_SET, u8"module"};
        mod3.filename = func.filename;
        mod3.subNodes = {std::move(func)};
        try
        {
            generateIR(ctx, mod3, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("subId") != std::string::npos);
        }
    }

    // 错误路径 4：$IR/module 直接子节点为非 AST（Token）→ 抛「子节点必须为 AST 节点」
    {
        TokenStream::Token tok;
        tok.type = Tokenizer::TokenType::Word;
        tok.subtype = 0;
        tok.position = {};
        tok.data = u8"x";
        AST mod4;
        mod4.rule = RuleKey{IR_RULE_SET, u8"module"};
        mod4.filename = std::make_shared<std::string>("t.biu");
        mod4.subNodes = {std::move(tok)};
        try
        {
            generateIR(ctx, mod4, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("子节点必须为 AST 节点") != std::string::npos);
        }
    }

    // 结尾：module（OwningOpRef）先于 ctx 析构；MLIRContext 析构自动清理。
    if (failures != 0)
    {
        std::fprintf(stderr, "mlir_gen_test: %d failure(s)\n", failures);
        return 1;
    }
    return 0;
}
