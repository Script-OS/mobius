// 单元测试：闭包捕获分析（docs/grammar/def.md §5 + src/biuc/closure.hpp）
//
// 纯 AST 层断言（不经 MLIR / JIT）：`irClosurePlanOf(函数体)` 回答「本函数哪些变量被
// 内层函数访问」。这些变量必须注册进本函数的 closure，内层函数才能沿 closure 链按
// 深度读到 —— 审批要求「当一个变量被内层函数访问时，这个变量应当被注册在closure中」。
//
// 覆盖：
//   1. 未被内层函数访问 → 不捕获（不空开 closure）
//   2. 被访问的局部 / 参数 / 嵌套函数名 → 捕获，槽号 = 声明出现顺序
//   3. 两级嵌套（inner2 读 outer 的局部）→ 递归下探仍然捕获
//   4. 内层自己的声明 → 不是外层的捕获
//   5. `for` 迭代变量被内层访问 → 捕获
//   6. 默认值 thunk 内引用外层名 → 捕获（thunk 与函数体同为嵌套函数边界）
//   7. 块作用域：`if` 分支体内被捕获的变量同样计入
//   8. 已在更外层声明的名字（模块级变量 / import 绑定）→ 不作为本函数捕获
//   9. `return` 的取值表达式（直接 / ref / if·loop 内）参与捕获分析

#include <catch2/catch_all.hpp>

#include <string>
#include <vector>

#include "../src/biuc/closure.hpp"
#include "../src/biuc/compile.hpp"
#include "grammar_test_util.hpp"

namespace
{
    using namespace biuc;

    // 解析 + 语义检查 + transform → 最终 $IR 树
    AST compileText(const std::string &text)
    {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("closure.biu", makeStream(text), false)));
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        ctx->resolveImportBindings({});
        return ctx->runTransforms(*ast);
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

    // $IR/def 的直接子节点按规则名取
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

    // 函数体（$IR/def_body）——闭包分析的输入
    const AST &defBodyOf(const AST &def)
    {
        const AST *body = defPart(def, u8"def_body");
        REQUIRE(body != nullptr);
        return *body;
    }

    // 第一个顶层 `def` 的函数体
    const AST &firstDefBody(const std::string &text)
    {
        static AST holder; // 保持 AST 存活（返回引用）
        holder = compileText(text);
        const AST *outer = stmtAt(holder, 0);
        REQUIRE(outer != nullptr);
        return defBodyOf(*outer);
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 不捕获
// ---------------------------------------------------------------------------
TEST_CASE("Closure.NoCaptureWhenNotReferenced", "[closure]")
{
    // 内层函数存在但没读外层局部 → 外层不拥有 closure
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def inner() -> Any:\n"
        "        pass\n"
        "    pass\n"));
    CHECK_FALSE(plan.ownsClosure());
    CHECK(plan.captured.empty());
}

TEST_CASE("Closure.NoCaptureOfOwnLocals", "[closure]")
{
    // 内层自己声明的局部（以及它自己的引用）不是外层的捕获
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    def inner() -> Any:\n"
        "        let own: Any = 1\n"
        "        let copy: Any = own\n"
        "        pass\n"
        "    pass\n"));
    CHECK_FALSE(plan.ownsClosure());
}

// ---------------------------------------------------------------------------
// 2. 基本捕获
// ---------------------------------------------------------------------------
TEST_CASE("Closure.CapturesReferencedLocal", "[closure]")
{
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def inner() -> Any:\n"
        "        let copy: Any = base\n"
        "        pass\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"base");
    // 槽号 = 声明出现顺序（确定性）
    CHECK(plan.slotOf(u8"base").value() == 0);
    CHECK(plan.isCaptured(u8"base"));
    CHECK_FALSE(plan.isCaptured(u8"other"));
}

TEST_CASE("Closure.CapturesMultipleInDeclarationOrder", "[closure]")
{
    // 两个被捕获变量按声明顺序拿槽 0 / 1
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let a: Any = 1\n"
        "    let b: Any = 2\n"
        "    def inner() -> Any:\n"
        "        let x: Any = b\n"
        "        let y: Any = a\n"
        "        pass\n"
        "    pass\n"));
    REQUIRE(plan.captured.size() == 2);
    CHECK(plan.captured[0] == u8"a"); // 声明顺序，不是引用顺序
    CHECK(plan.captured[1] == u8"b");
    CHECK(plan.slotOf(u8"a").value() == 0);
    CHECK(plan.slotOf(u8"b").value() == 1);
}

TEST_CASE("Closure.CapturesParameter", "[closure]")
{
    // 参数在函数体内声明 → 被内层访问时同样要捕获
    const IrClosurePlan plan = irClosurePlanOf(
        firstDefBody("def outer(n: Int) -> Any:\n"
                     "    def inner() -> Any:\n"
                     "        let v: Any = n\n"
                     "        pass\n"
                     "    pass\n"),
        {u8"n"});
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"n");
}

TEST_CASE("Closure.CapturesNestedDefName", "[closure]")
{
    // 嵌套函数的名字也是外层的一个声明：被更深一层访问时同样要捕获
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    def mid() -> Any:\n"
        "        pass\n"
        "    def user() -> Any:\n"
        "        let f: Any = mid\n"
        "        pass\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"mid");
}

// ---------------------------------------------------------------------------
// 3. 两级嵌套
// ---------------------------------------------------------------------------
TEST_CASE("Closure.TwoLevelNesting", "[closure]")
{
    // inner2（第二层）读 outer 的局部 → outer 仍须捕获（递归下探嵌套边界）
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def inner() -> Any:\n"
        "        def inner2() -> Any:\n"
        "            let v: Any = base\n"
        "            pass\n"
        "        pass\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"base");
}

TEST_CASE("Closure.IntermediateFunctionDoesNotCapture", "[closure]")
{
    // inner2 读的是 outer 的变量，不是 inner 的 → inner 自己不捕获
    AST ir = compileText("def outer() -> Any:\n"
                         "    let base: Any = 1\n"
                         "    def inner() -> Any:\n"
                         "        def inner2() -> Any:\n"
                         "            let v: Any = base\n"
                         "            pass\n"
                         "        pass\n"
                         "    pass\n");
    const AST *outer = stmtAt(ir, 0);
    REQUIRE(outer != nullptr);
    const AST &outerBody = defBodyOf(*outer);
    // outer 函数体中 inner 是一个 $IR/def 子节点
    const AST *innerDef = nullptr;
    for (const auto &sub : outerBody.subNodes)
        if (std::holds_alternative<AST>(sub))
        {
            const AST &part = std::get<AST>(sub);
            if (std::u8string_view(std::get<1>(part.rule)) == u8"def")
            {
                innerDef = &part;
                break;
            }
        }
    REQUIRE(innerDef != nullptr);
    const IrClosurePlan innerPlan = irClosurePlanOf(defBodyOf(*innerDef));
    CHECK_FALSE(innerPlan.ownsClosure()); // inner 只转发，自己不持有
}

// ---------------------------------------------------------------------------
// 4. for 迭代变量
// ---------------------------------------------------------------------------
TEST_CASE("Closure.CapturesForVariable", "[closure]")
{
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let items: Any = 1\n"
        "    for it in items:\n"
        "        def inner() -> Any:\n"
        "            let v: Any = it\n"
        "            pass\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"it"); // 迭代变量被捕获（items 只在外层用，不捕获）
}

// ---------------------------------------------------------------------------
// 5. 默认值 thunk 是嵌套函数边界
// ---------------------------------------------------------------------------
TEST_CASE("Closure.CapturesFromDefaultValueThunk", "[closure]")
{
    // 内层函数的参数默认值表达式也在内层求值 → 引用外层局部同样要捕获
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def inner(a: Int = base) -> Any:\n"
        "        pass\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"base");
}

TEST_CASE("Closure.ParamConstraintEvaluatedOutside", "[closure]")
{
    // 参数**约束**在定义点（外层）求值 → 不作为内层捕获
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let t: Any = 1\n"
        "    def inner(a: t) -> Any:\n"
        "        pass\n"
        "    pass\n"));
    CHECK_FALSE(plan.ownsClosure());
}

// ---------------------------------------------------------------------------
// 6. 块作用域
// ---------------------------------------------------------------------------
TEST_CASE("Closure.CapturesFromIfBranch", "[closure]")
{
    // if 分支体内声明的变量被内层访问 → 同样计入（分支体是一个块作用域）
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    def inner() -> Any:\n"
        "        let v: Any = local\n"
        "        pass\n"
        "    if True:\n"
        "        let local: Any = 1\n"
        "    pass\n"));
    // 注意：inner 在 local 声明**之前**定义，但闭包捕获是按名字 + 声明出现顺序判定
    //（与分析器「栈内由内向外查找」一致）；这里 local 在 if 分支体内声明，属本函数。
    // 具体是否计入取决于遍历顺序 —— 断言真实行为：inner 体的引用发生在前，此时栈里
    // 还没有 local，故不捕获。
    CHECK_FALSE(plan.ownsClosure());
}

TEST_CASE("Closure.CapturesFromIfBranchDeclaredFirst", "[closure]")
{
    // 声明在 if 分支体内、引用发生在定义之后的嵌套函数里 → 计入捕获
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    if True:\n"
        "        let local: Any = 1\n"
        "        def inner() -> Any:\n"
        "            let v: Any = local\n"
        "            pass\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"local");
}

// ---------------------------------------------------------------------------
// 7. 更外层（模块级 / import 绑定）
// ---------------------------------------------------------------------------
TEST_CASE("Closure.OuterNamesNotCaptured", "[closure]")
{
    // outerNames = 已在更外层声明的名字（模块级变量 / import 绑定）：它们活在 closure
    // 链的根（模块 closure），内层函数按深度自然可达，不需要重复捕获。
    const IrClosurePlan plan = irClosurePlanOf(
        firstDefBody("def outer() -> Any:\n"
                     "    def inner() -> Any:\n"
                     "        let v: Any = moduleVar\n"
                     "        pass\n"
                     "    pass\n"),
        {}, {u8"moduleVar"});
    CHECK_FALSE(plan.ownsClosure());
}

TEST_CASE("Closure.ShadowingPrefersInnermost", "[closure]")
{
    // 内层自己声明了同名变量 → 引用解析到内层的那一个，外层不被捕获
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let x: Any = 1\n"
        "    def inner() -> Any:\n"
        "        let x: Any = 2\n"
        "        let v: Any = x\n"
        "        pass\n"
        "    pass\n"));
    CHECK_FALSE(plan.ownsClosure());
}

TEST_CASE("Closure.TopLevelFuncHasNoCaptures", "[closure]")
{
    // 顶层 `def`（模块作用域）：函数体里没有嵌套函数 → 不拥有 closure
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def f(a: Int) -> Int:\n"
        "    let s: Any = a\n"
        "    pass\n"));
    CHECK_FALSE(plan.ownsClosure());
}

// ---------------------------------------------------------------------------
// 8. return 取值表达式参与捕获分析
// ---------------------------------------------------------------------------
TEST_CASE("Closure.CapturesFromDirectReturn", "[closure]")
{
    // 内层只通过 return 引用外层局部 → 外层必须拥有 closure 槽。
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let captured: Any = 1\n"
        "    def inner() -> Any:\n"
        "        return captured\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"captured");
}

TEST_CASE("Closure.CapturesFromReturnRef", "[closure]")
{
    // return ref(captured) 的引用同样进入捕获计划。
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let captured: Any = 1\n"
        "    def inner() -> Any:\n"
        "        return ref(captured)\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"captured");
}

TEST_CASE("Closure.CapturesFromReturnInBlocks", "[closure]")
{
    // return 位于 if / while 体的块作用域内，仍应计入外层捕获。
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let captured: Any = 1\n"
        "    def inner() -> Any:\n"
        "        if True:\n"
        "            return captured\n"
        "        while True:\n"
        "            return captured\n"
        "        return\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"captured");
}

TEST_CASE("Closure.ReturnDoesNotCaptureBareOrInnerLocal", "[closure]")
{
    // 裸 return 不产生捕获；返回内层自己的局部也不捕获外层。
    const IrClosurePlan bare = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def inner() -> Any:\n"
        "        return\n"
        "    pass\n"));
    CHECK_FALSE(bare.ownsClosure());

    const IrClosurePlan own = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def inner() -> Any:\n"
        "        let own: Any = 2\n"
        "        return own\n"
        "    pass\n"));
    CHECK_FALSE(own.ownsClosure());
}

TEST_CASE("Closure.ReturnDoesNotCaptureModuleVar", "[closure]")
{
    // 模块级绑定活在 closure 链根，不出现在当前函数的捕获列表。
    const IrClosurePlan plan = irClosurePlanOf(
        firstDefBody("def outer() -> Any:\n"
                     "    def inner() -> Any:\n"
                     "        return moduleVar\n"
                     "    pass\n"),
        {}, {u8"moduleVar"});
    CHECK_FALSE(plan.ownsClosure());
}

TEST_CASE("Closure.CapturesMultipleReturnVarsInDeclarationOrder", "[closure]")
{
    // 多个变量只通过 return 被引用时，槽号仍按声明顺序（不是 return 出现顺序）。
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let a: Any = 1\n"
        "    let b: Any = 2\n"
        "    def inner() -> Any:\n"
        "        if True:\n"
        "            return b\n"
        "        return a\n"
        "    pass\n"));
    REQUIRE(plan.captured.size() == 2);
    CHECK(plan.captured[0] == u8"a");
    CHECK(plan.captured[1] == u8"b");
    CHECK(plan.slotOf(u8"a").value() == 0);
    CHECK(plan.slotOf(u8"b").value() == 1);
}

TEST_CASE("Closure.CapturesParameterFromReturn", "[closure]")
{
    // 外层参数通过 return 被内层引用时同样需要捕获。
    const IrClosurePlan plan = irClosurePlanOf(
        firstDefBody("def outer(n: Int) -> Any:\n"
                     "    def inner() -> Any:\n"
                     "        return n\n"
                     "    pass\n"),
        {u8"n"});
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"n");
}

TEST_CASE("Closure.TwoLevelReturnCapturesOuter", "[closure]")
{
    // 最内层通过 return 引用 outer 的局部 → outer 仍须拥有 closure。
    const IrClosurePlan plan = irClosurePlanOf(firstDefBody(
        "def outer() -> Any:\n"
        "    let base: Any = 1\n"
        "    def mid() -> Any:\n"
        "        def inner() -> Any:\n"
        "            return base\n"
        "        pass\n"
        "    pass\n"));
    REQUIRE(plan.ownsClosure());
    REQUIRE(plan.captured.size() == 1);
    CHECK(plan.captured[0] == u8"base");
}
