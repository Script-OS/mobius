// 单元测试：返回语句 returnStmt（docs/grammar/return.md）
//
// 覆盖：
//   1. 文法：`return` / `return expr` / `return ref(x)` / `return f(a)` 的形状；
//      `return` 是保留关键字
//   2. 分组属性：category = 0 → **不被分组**（`$IR/return` 是正文块的直接子节点）
//   3. $IR 形状：0 或 1 个取值子节点（裸 return 不伪造空节点）、ref 组件 subId 规整
//   4. 语义检查：只允许出现在 `def` 函数体内（顶层拒、`if` 内但无 `def` 祖先拒、
//      `def` 内嵌 `if` 合法）
//   5. 代码生成：`llvm.return` + `biu_frame_leave`；生成代码里**没有**返回值校验调用
//      （校验在调用协议，docs/runtime/call.md §4 第 9 步）
//
// 行为（JIT）用例在 def_test.cpp 的 `[return]` 段：复用那里的 DefFixture（编译 + JIT +
// 调用 + 模块变量直读），避免在此重复搭建同一套夹具。

#include <catch2/catch_all.hpp>

#include <map>
#include <string>
#include <vector>

#include "../src/biuc/def.hpp"
#include "../src/biuc/mlir_gen.hpp" // generateIR（$IR → MLIR）
#include "../src/biuc/return.hpp"
#include "grammar_test_util.hpp"

#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

namespace
{
    using namespace biuc;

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
            TokenStream(Tokenizer("return.biu", makeStream(text), false)));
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

    // `$IR/def` 的正文块（$IR/def_body）
    const AST *defBodyOf(const AST &def)
    {
        for (const auto &sub : def.subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                const AST &part = std::get<AST>(sub);
                if (std::get<0>(part.rule) == IR_RULE_SET && std::get<1>(part.rule) == u8"def_body")
                    return &part;
            }
        return nullptr;
    }

    bool isIrReturn(const AST &node)
    {
        return node.rule == RuleKey{IR_RULE_SET, u8"return"};
    }

    // ---- MLIR 层 ----
    mlir::MLIRContext &mlirContext()
    {
        static mlir::DialectRegistry registry = [] {
            mlir::DialectRegistry reg;
            reg.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
            reg.insert<mlir::scf::SCFDialect, mlir::cf::ControlFlowDialect>();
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
} // namespace

// ===========================================================================
// 1. 文法
// ===========================================================================
TEST_CASE("Return.ParseShapes", "[return]")
{
    // def 体内三种形态都能解析：裸 return / 带值 / ref 组件 / 调用表达式
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    return\n"));
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    return 1\n"));
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    return ref(a)\n"));
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    return ref(a, b)\n"));
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    return g(1, 2)\n"));
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    return (1 + 2)\n"));
    // 与其它语句混排（return 不是缩进语句：其后必须换行）
    CHECK_NOTHROW(parseAll("def f() -> Any:\n    let x: Any = 1\n    return x\n"));
    // 顶层也能**解析**（位置限制由 SemanticCheck 报错，见 §4）
    CHECK_NOTHROW(parseAll("return 1\n"));
}

TEST_CASE("Return.KeywordReserved", "[return]")
{
    // `return` 被登记为保留关键字 → 不能再作标识符（let 名字 / 参数名）
    CHECK(parseError("let return: Any = 1\n") != "<no exception>");
    CHECK(parseError("def f(return: Int) -> Any:\n    pass\n") != "<no exception>");
    // `returned` 这类前缀相同的标识符不受影响
    CHECK_NOTHROW(parseAll("let returned: Any = 1\n"));
    CHECK_NOTHROW(parseAll("def returned() -> Any:\n    return\n"));
}

TEST_CASE("Return.StmtInfo", "[return]")
{
    // returnStmtInfo 直接作用于**返回语句节点**（returnSeqOf 自己找第一个 AST 子节点 =
    // 该语句的根 SeqNode）。parseAll 返回的**就是**文件根 block（commonBlock，不再有
    // moduleRoot 包装），defStmt 的 subNodes = [根 SeqNode, 缩进正文 commonBlock]，
    // 返回语句位于正文块里。
    auto returnStmtIn = [](const AST &root) -> const AST * {
        const AST *def = subAst(root, 0); // 文件根 block 的唯一语句 = defStmt
        if (def == nullptr)
            return nullptr;
        const AST *body = subAst(*def, 1); // subNodes[1] = 缩进正文块
        if (body == nullptr)
            return nullptr;
        return subAst(*body, 0); // 正文块里第一条语句 = returnStmt
    };

    SECTION("裸 return → value == nullptr")
    {
        const AST root = parseAll("def f() -> Any:\n    return\n");
        const AST *stmt = returnStmtIn(root);
        REQUIRE(stmt != nullptr);
        REQUIRE(std::get<1>(stmt->rule) == u8"returnStmt");
        auto info = returnStmtInfo(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->value == nullptr);
    }

    SECTION("带值 return → 取出表达式")
    {
        const AST root = parseAll("def f() -> Any:\n    return 1\n");
        const AST *stmt = returnStmtIn(root);
        REQUIRE(stmt != nullptr);
        REQUIRE(std::get<1>(stmt->rule) == u8"returnStmt");
        auto info = returnStmtInfo(*stmt);
        REQUIRE(info.has_value());
        REQUIRE(info->value != nullptr);
        // 值是从文法产生的表达式节点（尚未规整，规则名为空）
        CHECK(std::get<1>(info->value->rule).empty());
    }
}

// ===========================================================================
// 2. 分组属性：category = 0（不参与分组）
// ===========================================================================
TEST_CASE("Return.CategoryZeroNotGrouped", "[return]")
{
    // 连续两条 return：若 category != 0，BlockCategory 会把它们打包成同号分组 block，
    // $IR/return 就会藏在 commonBlock(subId=1) 里。category = 0 → 原样留在正文块。
    const AST root = compileText("def f() -> Any:\n    return 1\n    return 2\n");
    const AST *def = stmtAt(root, 0);
    REQUIRE(def != nullptr);
    REQUIRE(std::get<1>(def->rule) == u8"def");

    const AST *body = defBodyOf(*def);
    REQUIRE(body != nullptr);
    const std::vector<const AST *> stmts = astParts(*body);
    REQUIRE(stmts.size() == 2); // 两个 return 各自独立，没有被并进分组 block
    CHECK(isIrReturn(*stmts[0]));
    CHECK(isIrReturn(*stmts[1]));
}

TEST_CASE("Return.NotGluedAcrossIf", "[return]")
{
    // return 位于 if 链之前：category 0 → 不会把后随的 if 链粘进同一分组
    const AST root = compileText(
        "def f(a: Any) -> Any:\n"
        "    return a\n"
        "    if a:\n"
        "        return 1\n");
    const AST *def = stmtAt(root, 0);
    REQUIRE(def != nullptr);
    const AST *body = defBodyOf(*def);
    REQUIRE(body != nullptr);
    const std::vector<const AST *> stmts = astParts(*body);
    REQUIRE(stmts.size() == 2);
    CHECK(isIrReturn(*stmts[0]));
    CHECK(std::get<1>(stmts[1]->rule) == u8"if"); // if 链仍是独立的一项
}

// ===========================================================================
// 3. $IR 形状
// ===========================================================================
TEST_CASE("Return.IrShapes", "[return]")
{
    SECTION("裸 return 没有子节点")
    {
        const AST root = compileText("def f() -> Any:\n    return\n");
        const AST *def = stmtAt(root, 0);
        REQUIRE(def != nullptr);
        const AST *body = defBodyOf(*def);
        REQUIRE(body != nullptr);
        const std::vector<const AST *> stmts = astParts(*body);
        REQUIRE(stmts.size() == 1);
        CHECK(isIrReturn(*stmts[0]));
        CHECK(stmts[0]->subNodes.empty()); // 不伪造空载荷节点
    }

    SECTION("带值 return 直接挂表达式子节点")
    {
        const AST root = compileText("def f() -> Any:\n    return 1 + 2\n");
        const AST *def = stmtAt(root, 0);
        REQUIRE(def != nullptr);
        const AST *body = defBodyOf(*def);
        REQUIRE(body != nullptr);
        const std::vector<const AST *> stmts = astParts(*body);
        REQUIRE(stmts.size() == 1);
        CHECK(isIrReturn(*stmts[0]));
        REQUIRE(stmts[0]->subNodes.size() == 1);
        CHECK(std::holds_alternative<AST>(stmts[0]->subNodes[0]));
    }

    SECTION("ref(...) 组件被规整为 CommonExpId::Ref")
    {
        const AST root = compileText("def f() -> Any:\n    return ref(a)\n");
        const AST *def = stmtAt(root, 0);
        REQUIRE(def != nullptr);
        const AST *body = defBodyOf(*def);
        REQUIRE(body != nullptr);
        const std::vector<const AST *> stmts = astParts(*body);
        REQUIRE(stmts.size() == 1);
        REQUIRE(stmts[0]->subNodes.size() == 1);
        const AST *value = std::get_if<AST>(&stmts[0]->subNodes[0]);
        REQUIRE(value != nullptr);
        // refExp 组件节点：builtin/expression-stmt + subId = CommonExpId::Ref
        CHECK(std::get<1>(value->rule) == u8"expression-stmt");
        CHECK(value->subId == static_cast<size_t>(CommonExpId::Ref));
    }
}

// ===========================================================================
// 4. 语义检查（位置限制）
// ===========================================================================
TEST_CASE("Return.OnlyInsideDefBody", "[return]")
{
    // 顶层 return → 编译错误（模块入口的契约是返回 module 对象）
    const std::string topLevel = compileErrorText("return 1\n");
    CHECK(topLevel != "<no exception>");
    CHECK(topLevel.find("def") != std::string::npos);

    // 模块级 if 分支里的 return 同样没有 def 祖先 → 拒
    CHECK(compileErrorText("if True:\n    return 1\n") != "<no exception>");

    // 模块级 while 体内 → 拒
    CHECK(compileErrorText("while True:\n    return 1\n") != "<no exception>");

    // def 体内直接 return → 合法
    CHECK_NOTHROW(compileText("def f() -> Any:\n    return 1\n"));
    // def 体内嵌 if / while / block 里 return → 合法（祖先链上仍有 defStmt）
    CHECK_NOTHROW(compileText("def f(a: Any) -> Any:\n    if a:\n        return 1\n"));
    CHECK_NOTHROW(compileText("def f() -> Any:\n    while True:\n        return 1\n"));
    CHECK_NOTHROW(compileText("def f() -> Any:\n    block:\n        return 1\n"));
    // 嵌套 def：内层与外层各自的 return 都合法
    CHECK_NOTHROW(compileText(
        "def f() -> Any:\n"
        "    def g() -> Any:\n"
        "        return 2\n"
        "    return 1\n"));
}

// ===========================================================================
// 5. 代码生成结构
// ===========================================================================
TEST_CASE("Return.MlirStructure", "[return]")
{
    SECTION("带值 return：llvm.return + biu_frame_leave，且生成代码里没有返回值校验调用")
    {
        AST finalAst = compileText("def f() -> Any:\n    return 1\n");
        auto module = generateModule(finalAst, "return_demo.value");
        const std::string text = moduleText(*module);

        // def 体是 llvm.func，其返回用 llvm.return（模块 init 入口是 func.func +
        // func.return，两者不混淆）：正常返回 1 个 + 表达式异常出口 1 个。落空路径仍被剪。
        CHECK(countOf(text, "llvm.return") == 2);
        CHECK(text.find("biu_frame_leave") != std::string::npos);
        // 返回值类型校验在调用协议（docs/runtime/call.md §4 第 9 步），不在函数体
        CHECK(text.find("biu_func_ret_check") == std::string::npos);
    }

    SECTION("裸 return：同样 1 个 llvm.return")
    {
        AST finalAst = compileText("def f() -> Any:\n    return\n");
        auto module = generateModule(finalAst, "return_demo.bare");
        const std::string text = moduleText(*module);
        CHECK(countOf(text, "llvm.return") == 1);
        CHECK(text.find("biu_func_ret_check") == std::string::npos);
    }

    SECTION("分支内 return + 落空路径：两条 llvm.return")
    {
        AST finalAst = compileText(
            "def f(a: Any) -> Any:\n"
            "    if a:\n"
            "        return 1\n");
        auto module = generateModule(finalAst, "return_demo.branch");
        const std::string text = moduleText(*module);
        // 分支里 1 条 + 落空路径 1 条（汇合块可达，不被剪）+ 表达式异常出口 1 条
        CHECK(countOf(text, "llvm.return") == 3);
    }

    SECTION("无 return 的函数：落空路径返回 None")
    {
        AST finalAst = compileText("def f() -> Any:\n    pass\n");
        auto module = generateModule(finalAst, "return_demo.fallthrough");
        const std::string text = moduleText(*module);
        CHECK(countOf(text, "llvm.return") == 1);
    }

    SECTION("return 之后的死代码被剪除")
    {
        AST finalAst = compileText(
            "def f() -> Any:\n"
            "    return 1\n"
            "    return 2\n");
        auto module = generateModule(finalAst, "return_demo.dead");
        const std::string text = moduleText(*module);
        // 第二条 return 落在无前驱死块 → irFinishFunctionBody 剪掉；
        // 落空路径也在死块里 → 只剩正常 return 1 条 + 表达式异常出口 1 条
        CHECK(countOf(text, "llvm.return") == 2);
    }
}
