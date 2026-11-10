// 单元测试：赋值语句（src/biuc/assign.hpp + src/biu_rt/ops.h §11）
//
// oracle：docs/grammar/assign.md（§1 语法、§2 AST 与 $IR、§3 三条赋值通路、
// §5 运行期原语、§6 非目标）。
//
// 覆盖：
//   1. 文法：`a = 1` / `a.b = 1` / `ref(g, s) = 1` / `f() = 1` / 无空格 `a=1`；
//      失败形态（`a =`、`= 1`、`a.b =`）
//   2. 与表达式语句的边界：`a == b` 仍是 `expression-stmt`（不得被赋值规则吞掉）
//   3. AST 形状：`builtin/assignStmt` + 根 SeqNode = [目标, '=' token, 值]
//   4. $IR/assign：两个**直接**表达式子节点（目标 / 值）；括号剥与 ref 组件规整
//
// 运行期原语（biu_frame_var_set / biu_closure_var_set / biu_ref_assign）的契约测试在
// test/ops_test.cpp（`[ops][assign]`）；MLIR 结构与 JIT 真实执行在
// test/exp_lowering_test.cpp（`[ExpLowering][assign]`）。
//
// 测试框架：Catch2 v3；链接 biu_rt + biuc_core。

#include <catch2/catch_all.hpp>

#include <string>
#include <vector>

#include "grammar_test_util.hpp" // parseAll / parseError / makeStream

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

    // 语句的根 SeqNode（StmtRule 把 rootNode 的结果放进 subNodes[0]）
    const AST *assignSeq(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    bool isAssignStmt(const AST &node)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET && std::get<1>(node.rule) == u8"assignStmt";
    }

    bool isExpressionStmt(const AST &node)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET && std::get<1>(node.rule) == u8"expression-stmt";
    }

    bool isExpId(const AST &node, CommonExpId id)
    {
        return node.rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"expression-stmt"} &&
               node.subId == static_cast<size_t>(id);
    }

    // 承载 block 里按源码顺序的 `$IR/assign` 节点
    std::vector<const AST *> assignsOf(const AST &root)
    {
        std::vector<const AST *> out;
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
                if (std::get<0>(s.rule) == IR_RULE_SET && std::get<1>(s.rule) == u8"assign")
                    out.push_back(&s);
            }
        }
        return out;
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 文法（assign.md §1）
// ---------------------------------------------------------------------------
TEST_CASE("Assign.ParseForms", "[assign]")
{
    // 左侧 Var、右侧字面量：根 SeqNode = [目标 AST, '=' token, 值 AST]
    {
        const AST root = parseTop("a = 1\n");
        const AST &stmt = firstStmt(root);
        REQUIRE(isAssignStmt(stmt));
        const AST *seq = assignSeq(stmt);
        REQUIRE(seq != nullptr);
        REQUIRE(seq->subNodes.size() == 3);
        REQUIRE(subAst(*seq, 0) != nullptr);
        CHECK(isExpId(*subAst(*seq, 0), CommonExpId::Var));
        REQUIRE(subToken(*seq, 1) != nullptr);
        CHECK(subToken(*seq, 1)->data == u8"=");
        REQUIRE(subAst(*seq, 2) != nullptr);
        CHECK(subAst(*seq, 2)->subId == static_cast<size_t>(CommonExpId::Int));
    }

    // 左侧 Member：`a.b = 1`
    {
        const AST root = parseTop("a.b = 1\n");
        const AST &stmt = firstStmt(root);
        REQUIRE(isAssignStmt(stmt));
        const AST &target = *subAst(*assignSeq(stmt), 0);
        CHECK(isExpId(target, CommonExpId::Member));
    }

    // 左侧 FuncCall：合法（是否可写由运行期的「目标求值结果是不是 ref」判定）
    {
        const AST root = parseTop("f() = 1\n");
        CHECK(isAssignStmt(firstStmt(root)));
    }

    // 无空格写法同样成立（`=` 是独立符号 token）
    {
        const AST root = parseTop("a=1\n");
        CHECK(isAssignStmt(firstStmt(root)));
    }

    // 右侧可以是完整表达式（含具名实参等列表槽位的 `=`，两者不冲突）
    {
        const AST root = parseTop("a = f(1, y = 2)\n");
        const AST &stmt = firstStmt(root);
        REQUIRE(isAssignStmt(stmt));
        CHECK(isExpId(*subAst(*assignSeq(stmt), 2), CommonExpId::FuncCall));
    }
}

TEST_CASE("Assign.ParseErrors", "[assign]")
{
    // 缺右侧：`a =` 行尾即结束 → 赋值规则失败，expression-stmt 在 `=` 处也失败
    CHECK(parseError("a =\n") != "<no exception>");
    // 缺左侧：`= 1` 首 token 不是表达式起点
    CHECK(parseError("= 1\n") != "<no exception>");
    // 左侧成员缺右侧
    CHECK(parseError("a.b =\n") != "<no exception>");
    // 链式赋值不在本轮规格内（右侧 commonExp 在第二个 `=` 处停住 → 行尾检查失败）
    CHECK(parseError("a = b = 1\n") != "<no exception>");
    // `ref(...)` 作目标暂不可写：refExp 是**组件**、当前只接在 let/const 的初始化槽
    //（docs/grammar/ref.md §8 的非目标，不是赋值语句引入的限制）——`ref` 是保留关键字，
    // commonExp 不认它作原子，故整句在解析期失败。
    CHECK(parseError("ref(g, s) = 1\n") != "<no exception>");
}

TEST_CASE("Assign.NotAnExpressionStmt", "[assign]")
{
    // `==` 是 commonExp 层的比较运算符：整句被表达式语句吃掉，赋值规则因「下一个
    // token 不是 `=`」失败回退（assign.md §1.1）
    {
        const AST root = parseTop("a == b\n");
        const AST &stmt = firstStmt(root);
        INFO("rule = " << std::string(std::get<1>(stmt.rule).begin(), std::get<1>(stmt.rule).end()));
        CHECK_FALSE(isAssignStmt(stmt));
        CHECK(isExpressionStmt(stmt));
        // 语句节点是 StmtRule 的包装（subId 恒 0），运算符身份在它的表达式子节点上
        const AST &expr = *subAst(stmt, 0);
        CHECK(isExpId(expr, CommonExpId::EQ));
    }
    // 单 `a` 仍是表达式语句
    {
        const AST root = parseTop("a\n");
        CHECK(isExpressionStmt(firstStmt(root)));
    }
}

// ---------------------------------------------------------------------------
// 2. $IR/assign（assign.md §2）
// ---------------------------------------------------------------------------
TEST_CASE("Assign.IrShape", "[assign]")
{
    const AST root = compileSource("let x: Any = 1\nx = 2\n");
    const auto assigns = assignsOf(root);
    REQUIRE(assigns.size() == 1);
    const AST &ir = *assigns[0];
    CHECK(ir.subId == 0);
    REQUIRE(ir.subNodes.size() == 2); // 直接两个表达式子节点（无载荷包装）
    const AST &target = std::get<AST>(ir.subNodes[0]);
    const AST &value = std::get<AST>(ir.subNodes[1]);
    CHECK(isExpId(target, CommonExpId::Var));
    CHECK(isExpId(value, CommonExpId::Int));
}

TEST_CASE("Assign.IrNormalize", "[assign]")
{
    // 括号目标：$IR 侧保持 SubExp（剥括号在代码生成阶段做——assign.md §3）
    {
        const AST root = compileSource("let x: Any = 1\n(x) = 2\n");
        const auto assigns = assignsOf(root);
        REQUIRE(assigns.size() == 1);
        CHECK(isExpId(std::get<AST>(assigns[0]->subNodes[0]), CommonExpId::SubExp));
    }
    // Member 目标在 $IR 里保持 Member 结构（`.名` 后缀子节点）
    {
        const AST root = compileSource("a.b = 1\n");
        const auto assigns = assignsOf(root);
        REQUIRE(assigns.size() == 1);
        const AST &target = std::get<AST>(assigns[0]->subNodes[0]);
        CHECK(isExpId(target, CommonExpId::Member));
        REQUIRE(target.subNodes.size() == 2);
    }
}
