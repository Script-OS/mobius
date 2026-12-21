// 单元测试：ref 表达式组件（src/biuc/ref.hpp + src/biu_rt/ops.h §10）
//
// oracle：docs/grammar/ref.md（§1 语法、§2 语义、§3 AST 与规整、§4 代码生成、
// §5 运行期原语、§6 默认解 ref、§7 与 let/const 接线、§8 非目标）。
//
// 覆盖：
//   1. 文法（组件 refExp）：1 参数 / 2 参数 / 缺 ')' / 缺 '(' / 多余逗号 /
//      `ref` 作为标识符被拒（保留关键字）
//   2. AST 规整：normalizeRefExp 把无 rule 的组合子节点改写为
//      `builtin/expression-stmt` + subId = CommonExpId::Ref，只留 [getter, setter?]
//   3. 与 letStmt / constStmt 接线：初始化槽 `refExp / commonExp` —— ref 形式与
//      普通表达式（回退分支）都解析；$IR/var_init 载荷里出现 Ref 节点
//   4. 非目标守卫：组件当前只接在初始化槽，故 `ref(x) + 1` / `f(ref(x))` 解析期失败
//      （ref.md §8 记录在案的行为，不是缺陷）
//
// 运行期原语（biu_ref_new / resolve / check / *_keep_ref）的契约测试在
// test/ops_test.cpp（`[ops][ref]`）；MLIR 结构与 JIT 真实执行在
// test/exp_lowering_test.cpp（`[ExpLowering][ref]`）。
//
// 测试框架：Catch2 v3；链接 biu_rt + biuc_core。

#include <catch2/catch_all.hpp>

#include <string>
#include <vector>

#include "grammar_test_util.hpp" // parseAll / parseError / makeTextContext

namespace
{
    using namespace biuc;

    // 解析 + 语义检查 + transform → 最终 $IR 树
    AST compileSource(const std::string &text)
    {
        CompileContext ctx(TokenStream(Tokenizer("test.biu", makeStream(text), false)));
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        ctx.semanticCheck(*ast);
        ctx.resolveImportBindings({});
        return ctx.runTransforms(*ast);
    }

    // 只解析（含 CompileContext 的完整装配），返回 builtin/moduleRoot 树
    AST parseTop(const std::string &text)
    {
        CompileContext ctx(TokenStream(Tokenizer("test.biu", makeStream(text), false)));
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        return *ast;
    }

    // moduleRoot 子 0 = 文件根 block；第一个语句
    const AST &firstStmt(const AST &moduleRoot)
    {
        REQUIRE(!moduleRoot.subNodes.empty());
        const AST &block = std::get<AST>(moduleRoot.subNodes[0]);
        REQUIRE(!block.subNodes.empty());
        REQUIRE(std::holds_alternative<AST>(block.subNodes[0]));
        return std::get<AST>(block.subNodes[0]);
    }

    // 语句 → letStmt / constStmt 的初始化表达式（varStmtInfo 是 var.hpp 的公开提取器）
    const AST &initExprOf(const AST &stmt)
    {
        const auto info = varStmtInfo(stmt);
        REQUIRE(info.has_value());
        REQUIRE(info->initExpr != nullptr);
        return *info->initExpr;
    }

    // $IR/var_def 的载荷子节点（按规则名找）
    const AST *payloadOf(const AST &node, std::u8string_view ruleName)
    {
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub) && std::get<1>(std::get<AST>(sub).rule) == ruleName)
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 承载 block（$IR/func 的 subNodes[0]）里按源码顺序的 `$IR/var_def` 节点
    std::vector<const AST *> varDefsOf(const AST &root)
    {
        std::vector<const AST *> defs;
        for (const auto &sub : root.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &func = std::get<AST>(sub);
            if (std::get<1>(func.rule) != u8"func" || func.subNodes.empty())
                continue;
            if (!std::holds_alternative<AST>(func.subNodes[0]))
                continue;
            for (const auto &stmt : std::get<AST>(func.subNodes[0]).subNodes)
            {
                if (!std::holds_alternative<AST>(stmt))
                    continue;
                const AST &s = std::get<AST>(stmt);
                if (std::get<0>(s.rule) == IR_RULE_SET && std::get<1>(s.rule) == u8"var_def")
                    defs.push_back(&s);
            }
        }
        return defs;
    }

    bool isRefExp(const AST &node)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET &&
               std::get<1>(node.rule) == u8"expression-stmt" &&
               node.subId == static_cast<size_t>(CommonExpId::Ref);
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 文法：组件 refExp 的两种形态与错误路径（ref.md §1）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.ParseTwoArgs", "[ref]")
{
    // ref(getter, setter)：SeqNode 结果 = ['ref', '(', getter, 逗号组, ')']
    // 注意：parseTop 返回**值**，先落成局部变量再取子树引用（否则引用悬垂）。
    const AST root = parseTop("let r: Any = ref(a, b)\n");
    const AST &init = initExprOf(firstStmt(root));
    REQUIRE(subToken(init, 0) != nullptr);
    CHECK(subToken(init, 0)->data == u8"ref");
    CHECK(subToken(init, 0)->subtype == KeywordTokenId); // 保留关键字
    REQUIRE(subToken(init, 1) != nullptr);
    CHECK(subToken(init, 1)->data == u8"(");
    REQUIRE(init.subNodes.size() == 5);
    CHECK(subToken(init, 2) == nullptr); // 第 3 个位置是 getter（AST，不是 token）
    REQUIRE(subAst(init, 2) != nullptr);
    // getter 位置是普通表达式（此例 = 标识符原子 Var）
    CHECK(subAst(init, 2)->subId == static_cast<size_t>(CommonExpId::Var));
    REQUIRE(subAst(init, 3) != nullptr); // 逗号组（RepeatNode 结果）
    REQUIRE(subAst(init, 3)->subNodes.size() == 1);
    CHECK(subToken(init, 4)->data == u8")");
}

TEST_CASE("Ref.ParseOneArg", "[ref]")
{
    // ref(x)：逗号组为空（RepeatNode 0 次）→ 语义上只有 getter
    const AST root = parseTop("const r: Any = ref(f)\n");
    const AST &init = initExprOf(firstStmt(root));
    REQUIRE(subToken(init, 0) != nullptr);
    CHECK(subToken(init, 0)->data == u8"ref");
    REQUIRE(init.subNodes.size() == 5);
    REQUIRE(subAst(init, 3) != nullptr);
    CHECK(subAst(init, 3)->subNodes.empty()); // 没有第二个参数
}

TEST_CASE("Ref.ParseErrors", "[ref]")
{
    // 缺 ')'：ref 分支在 ')' 处失败 → 回退 commonExp 也失败（ref 是关键字，不是原子）
    CHECK(parseError("let r: Any = ref(a\n") != "<no exception>");
    // 缺 '('：`ref` 后直接跟标识符
    CHECK(parseError("let r: Any = ref a\n") != "<no exception>");
    // 多余逗号：ref(a, b, c)
    CHECK(parseError("let r: Any = ref(a, b, c)\n") != "<no exception>");
    // 空参数列表
    CHECK(parseError("let r: Any = ref()\n") != "<no exception>");
    // `ref` 是保留关键字，不能作标识符 / 变量名
    CHECK(parseError("let ref: Any = 1\n") != "<no exception>");
}

// ---------------------------------------------------------------------------
// 2. AST 规整：normalizeRefExp（ref.md §3）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.Normalize", "[ref]")
{
    // 2 参数 → subId = Ref、rule = builtin/expression-stmt、subNodes = [getter, setter]
    const AST root2 = compileSource("let r: Any = ref(a, b)\n");
    const auto defs2 = varDefsOf(root2);
    REQUIRE(defs2.size() == 1);
    const AST *init2 = payloadOf(*defs2[0], u8"var_init");
    REQUIRE(init2 != nullptr);
    REQUIRE(init2->subNodes.size() == 1);
    REQUIRE(std::holds_alternative<AST>(init2->subNodes[0]));
    const AST &ref2 = std::get<AST>(init2->subNodes[0]);
    CHECK(isRefExp(ref2));
    CHECK(ref2.subNodes.size() == 2); // 标点与可选组包装已剥掉
    CHECK(subToken(ref2, 0) == nullptr);
    REQUIRE(subAst(ref2, 0) != nullptr);
    REQUIRE(subAst(ref2, 1) != nullptr);

    // 1 参数 → subNodes 只有 getter
    const AST root1 = compileSource("let r: Any = ref(a)\n");
    const auto defs1 = varDefsOf(root1);
    REQUIRE(defs1.size() == 1);
    const AST *init1 = payloadOf(*defs1[0], u8"var_init");
    REQUIRE(init1 != nullptr);
    REQUIRE(std::holds_alternative<AST>(init1->subNodes[0]));
    const AST &ref1 = std::get<AST>(init1->subNodes[0]);
    CHECK(isRefExp(ref1));
    CHECK(ref1.subNodes.size() == 1);
    REQUIRE(subAst(ref1, 0) != nullptr);
}

// ---------------------------------------------------------------------------
// 2.1 成员目标：ref(a.b) 的单参数形态（ref.md §4.2）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.MemberTarget", "[ref]")
{
    const AST root = compileSource("let r: Any = ref(a.b)\n");
    const auto defs = varDefsOf(root);
    REQUIRE(defs.size() == 1);
    const AST *init = payloadOf(*defs[0], u8"var_init");
    REQUIRE(init != nullptr);
    REQUIRE(init->subNodes.size() == 1);
    REQUIRE(std::holds_alternative<AST>(init->subNodes[0]));
    const AST &ref = std::get<AST>(init->subNodes[0]);
    CHECK(isRefExp(ref));
    CHECK(ref.subNodes.size() == 1);
    const AST *member = subAst(ref, 0);
    REQUIRE(member != nullptr);
    CHECK(std::get<0>(member->rule) == BUILTIN_RULE_SET);
    CHECK(std::get<1>(member->rule) == u8"expression-stmt");
    CHECK(member->subId == static_cast<size_t>(CommonExpId::Member));

    // ref 仍在既有表达式位置：初始化槽与 return 槽都接受成员目标。
    CHECK_NOTHROW(compileSource("let m: Any = ref(a.b)\n"));
    CHECK_NOTHROW(compileSource("def f() -> Any:\n    return ref(a.b)\n"));
}

// ---------------------------------------------------------------------------
// 3. 与 letStmt / constStmt 接线：初始化槽 = refExp / commonExp（ref.md §7）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.InVarInitSlot", "[ref]")
{
    // ref 形式：let / const 都接受（const 的初始化必备，ref(...) 满足）
    CHECK_NOTHROW(compileSource("let r: Any = ref(a, b)\n"));
    CHECK_NOTHROW(compileSource("const k: Any = ref(f)\n"));

    // 回退分支：普通表达式仍是原样（不是 Ref 节点）
    const AST root = compileSource("let n: Any = 1\n");
    const auto defs = varDefsOf(root);
    REQUIRE(defs.size() == 1);
    const AST *init = payloadOf(*defs[0], u8"var_init");
    REQUIRE(init != nullptr);
    REQUIRE(init->subNodes.size() == 1);
    REQUIRE(std::holds_alternative<AST>(init->subNodes[0]));
    const AST &plain = std::get<AST>(init->subNodes[0]);
    CHECK_FALSE(isRefExp(plain));
    CHECK(plain.subId == static_cast<size_t>(CommonExpId::Int));

    // ref(...) 的两个参数位置是 **commonExp**（不是 refExp）：嵌套 ref 不合法
    // （ref.md §8 记录在案；组件只占据初始化槽这一个位置）
    CHECK(parseError("let nested: Any = ref(ref(a), b)\n") != "<no exception>");

    // ref 作成员名不可（关键字）——`a.ref` 解析失败
    CHECK(parseError("let x: Any = a.ref\n") != "<no exception>");
}

// ---------------------------------------------------------------------------
// 4. 非目标守卫：组件只接在初始化槽（ref.md §8）
// ---------------------------------------------------------------------------
TEST_CASE("Ref.NotAnExpressionOperand", "[ref]")
{
    // ref(...) 目前不是 commonExp 的一部分：不能作运算符操作数 / 函数实参 / 下标。
    // 这些形状解析期失败，是 ref.md §8 记录在案的行为。
    CHECK(parseError("let x: Any = ref(a) + 1\n") != "<no exception>");
    CHECK(parseError("let x: Any = ref(a.b) + 1\n") != "<no exception>");
    CHECK(parseError("let x: Any = f(ref(a))\n") != "<no exception>");
    CHECK(parseError("let x: Any = a[ref(b)]\n") != "<no exception>");
}
