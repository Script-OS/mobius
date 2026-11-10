// 单元测试：条件控制语句 if / elif / else（src/biuc/control.hpp）
//
// oracle：docs/grammar/if.md（§1 文法与属性 / §2 AST 与 $IR / §3 分组与合法性）。
//
// 覆盖：
//   1. 解析形状（if/elif/else 各自的 AST：条件 + 子块）
//   2. 分组：if-elif-else → 单个 category 2 分组；相邻两个 if → 两个分组
//   3. 合法性：elif / else 打头、两个 else、else 之后再 elif 全部编译报错
//   4. $IR 形状：$IR/if + N×$IR/if_branch（前 N-1 支含 $IR/if_cond，else 支只有 if_body）
//   5. 语句体与嵌套 if 的降级；$IR 组装的结构校验
//
// 测试框架：Catch2 v3；链接 biuc_core。

#include <catch2/catch_all.hpp>

#include <string>
#include <vector>

#include "grammar_test_util.hpp" // makeStream

namespace
{
    using namespace biuc;

    struct Fixture
    {
        CompileContext ctx;
        AST root;

        explicit Fixture(const std::string &text)
            : ctx(TokenStream(Tokenizer("test.biu", makeStream(text), false)))
        {
            auto ast = ctx.parseTopLevel();
            REQUIRE(ast.has_value());
            root = std::move(*ast);
            linkParents(root);
        }

        // 文件根 block（moduleRoot 的子 0）
        AST &fileBlock()
        {
            REQUIRE(!root.subNodes.empty());
            REQUIRE(std::holds_alternative<AST>(root.subNodes[0]));
            return std::get<AST>(root.subNodes[0]);
        }

        // 文件根 block 的第 i 个 AST 子节点
        AST &child(size_t index)
        {
            size_t seen = 0;
            for (auto &sub : fileBlock().subNodes)
            {
                if (!std::holds_alternative<AST>(sub))
                    continue;
                if (seen == index)
                    return std::get<AST>(sub);
                ++seen;
            }
            FAIL("子节点下标越界");
            throw std::runtime_error("oob");
        }

        size_t childCount()
        {
            size_t n = 0;
            for (const auto &sub : fileBlock().subNodes)
                if (std::holds_alternative<AST>(sub))
                    ++n;
            return n;
        }

        // 只跑 BlockCategory 阶段（分组与合法性检查在此发生）
        void runCategoryStage() { ctx.runNodeDriven(root, TransformStage::BlockCategory); }

        // 完整流水线：语义检查 → transform（BlockCategory 也在这里面）
        AST compile()
        {
            ctx.semanticCheck(root);
            ctx.resolveImportBindings({});
            return ctx.runTransforms(root);
        }

        // 完整流水线的错误消息（未抛错 → "<no exception>"）
        std::string compileError()
        {
            try
            {
                compile();
            }
            catch (const std::exception &e)
            {
                return e.what();
            }
            return "<no exception>";
        }
    };

    bool isGroupBlock(const AST &node)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET &&
               std::get<1>(node.rule) == u8"commonBlock" && node.subId != 0;
    }

    bool isIr(const AST &node, const char8_t *name)
    {
        return std::get<0>(node.rule) == IR_RULE_SET && std::get<1>(node.rule) == name;
    }

    // 深度优先找到第一个 $IR/<name> 节点
    const AST *findIr(const AST &node, const char8_t *name)
    {
        if (isIr(node, name))
            return &node;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                if (const AST *found = findIr(std::get<AST>(sub), name))
                    return found;
        return nullptr;
    }

    std::vector<std::u8string> ruleNames(const AST &node)
    {
        std::vector<std::u8string> out;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(std::get<1>(std::get<AST>(sub).rule));
        return out;
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 解析形状
// ---------------------------------------------------------------------------
TEST_CASE("Control.ParseIf", "[control]")
{
    Fixture f("if True:\n    pass\n");

    REQUIRE(f.childCount() == 1);
    AST &stmt = f.child(0);
    CHECK(isIr(stmt, u8"x") == false); // 仍是 builtin 规则
    CHECK(std::get<0>(stmt.rule) == BUILTIN_RULE_SET);
    CHECK(std::get<1>(stmt.rule) == u8"ifStmt");

    // 子节点 = [rootNode 结果（条件）, 语句体子块]
    const auto info = controlStmtInfo(stmt);
    REQUIRE(info.has_value());
    CHECK(info->hasCond);
    REQUIRE(info->cond != nullptr);
    REQUIRE(info->body != nullptr);
    CHECK(std::get<1>(info->body->rule) == u8"commonBlock");
    CHECK(ruleNames(*info->body) == std::vector<std::u8string>{u8"pass"});
}

TEST_CASE("Control.ParseChain", "[control]")
{
    Fixture f("if True:\n    pass\nelif False:\n    pass\nelse:\n    pass\n");

    REQUIRE(f.childCount() == 3);
    CHECK(std::get<1>(f.child(0).rule) == u8"ifStmt");
    CHECK(std::get<1>(f.child(1).rule) == u8"elifStmt");
    CHECK(std::get<1>(f.child(2).rule) == u8"elseStmt");

    // elif 有条件；else 只有语句体
    const auto elifInfo = controlStmtInfo(f.child(1));
    REQUIRE(elifInfo.has_value());
    CHECK(elifInfo->hasCond);
    const auto elseInfo = controlStmtInfo(f.child(2));
    REQUIRE(elseInfo.has_value());
    CHECK_FALSE(elseInfo->hasCond);
    CHECK(elseInfo->cond == nullptr);
    REQUIRE(elseInfo->body != nullptr);
}

// ---------------------------------------------------------------------------
// 2. 分组
// ---------------------------------------------------------------------------
TEST_CASE("Control.GroupedByCategory", "[control]")
{
    Fixture f("if True:\n    pass\nelif False:\n    pass\nelse:\n    pass\n");
    f.runCategoryStage();

    REQUIRE(f.childCount() == 1);
    const AST &group = f.child(0);
    REQUIRE(isGroupBlock(group));
    CHECK(group.subId == 2);
    CHECK(ruleNames(group) ==
          std::vector<std::u8string>{u8"ifStmt", u8"elifStmt", u8"elseStmt"});
}

TEST_CASE("Control.AdjacentIfsSeparateGroups", "[control]")
{
    // ifStmt 的 next = false → 合并不成立 → 两个独立的 if 链
    Fixture f("if True:\n    pass\nif False:\n    pass\n");
    f.runCategoryStage();

    REQUIRE(f.childCount() == 2);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(isGroupBlock(f.child(1)));
    CHECK(f.child(0).subNodes.size() == 1);
    CHECK(f.child(1).subNodes.size() == 1);
}

// ---------------------------------------------------------------------------
// 3. 合法性
// ---------------------------------------------------------------------------
TEST_CASE("Control.ElifWithoutIf", "[control]")
{
    Fixture f("elif True:\n    pass\n");
    CHECK_THROWS_WITH(f.runCategoryStage(),
                      Catch::Matchers::ContainsSubstring("第一条语句不允许作为开头"));
}

TEST_CASE("Control.ElseWithoutIf", "[control]")
{
    Fixture f("else:\n    pass\n");
    CHECK_THROWS_WITH(f.runCategoryStage(),
                      Catch::Matchers::ContainsSubstring("第一条语句不允许作为开头"));
}

TEST_CASE("Control.TwoElses", "[control]")
{
    Fixture f("if True:\n    pass\nelse:\n    pass\nelse:\n    pass\n");
    CHECK_THAT(f.compileError(),
               Catch::Matchers::ContainsSubstring("第一条语句不允许作为开头"));
}

TEST_CASE("Control.ElifAfterElse", "[control]")
{
    Fixture f("if True:\n    pass\nelse:\n    pass\nelif True:\n    pass\n");
    CHECK_THAT(f.compileError(),
               Catch::Matchers::ContainsSubstring("第一条语句不允许作为开头"));
}

// ---------------------------------------------------------------------------
// 4. $IR 形状
// ---------------------------------------------------------------------------
TEST_CASE("Control.IrShape", "[control]")
{
    Fixture f("if True:\n    pass\nelif False:\n    pass\nelse:\n    pass\n");
    AST tree = f.compile();

    const AST *ifNode = findIr(tree, u8"if");
    REQUIRE(ifNode != nullptr);

    const std::vector<const AST *> branches = irIfBranches(*ifNode);
    REQUIRE(branches.size() == 3);
    for (const AST *branch : branches)
        CHECK(isIr(*branch, u8"if_branch"));

    // 前两支有条件，else 支没有
    CHECK(irIfCondOf(*branches[0]) != nullptr);
    CHECK(irIfCondOf(*branches[1]) != nullptr);
    CHECK(irIfCondOf(*branches[2]) == nullptr);

    // 每支都有语句体，体内语句已降级（pass → $IR/pass）
    CHECK(ruleNames(irIfBodyOf(*branches[0])) == std::vector<std::u8string>{u8"pass"});
    CHECK(ruleNames(irIfBodyOf(*branches[2])) == std::vector<std::u8string>{u8"pass"});
}

TEST_CASE("Control.IrBodyKeepsStatements", "[control]")
{
    // 体内的 let / 表达式语句 / 嵌套 if 都在后续 SyntaxConvert 轮次降级
    Fixture f("if True:\n    let y: Any = 1\n    y\n    if False:\n        pass\n");
    AST tree = f.compile();

    const AST *outer = findIr(tree, u8"if");
    REQUIRE(outer != nullptr);
    const std::vector<const AST *> branches = irIfBranches(*outer);
    REQUIRE(branches.size() == 1);
    const AST &body = irIfBodyOf(*branches[0]);
    const std::vector<std::u8string> names = ruleNames(body);
    REQUIRE(names.size() == 3);
    CHECK(names[0] == u8"var_def");  // let y: Any = 1
    CHECK(names[1] == u8"exp");      // 表达式语句 y
    CHECK(names[2] == u8"if");       // 嵌套 if 也已成 $IR/if

    // 嵌套 if 的语句体仍在
    const AST *inner = findIr(body, u8"if");
    REQUIRE(inner != nullptr);
    REQUIRE(irIfBranches(*inner).size() == 1);
}

TEST_CASE("Control.IrChainBranchOrder", "[control]")
{
    // 分支顺序即源码顺序；条件表达式已规整（builtin/expression-stmt 子树）
    Fixture f("if 1 < 2:\n    pass\nelse:\n    pass\n");
    AST tree = f.compile();

    const AST *ifNode = findIr(tree, u8"if");
    REQUIRE(ifNode != nullptr);
    const std::vector<const AST *> branches = irIfBranches(*ifNode);
    REQUIRE(branches.size() == 2);
    const AST *cond = irIfCondOf(*branches[0]);
    REQUIRE(cond != nullptr);
    CHECK(std::get<1>(cond->rule) == u8"expression-stmt");
    CHECK(irIfCondOf(*branches[1]) == nullptr);
}

// ---------------------------------------------------------------------------
// 5. 结构校验与装配
// ---------------------------------------------------------------------------
TEST_CASE("Control.BadShapeRejected", "[control]")
{
    // 手工构造缺语句体的 ifStmt → controlStmtInfo 判非法（解析器不会产出这种树）
    Fixture f("if True:\n    pass\n");
    AST stmt = f.child(0);
    stmt.subNodes.pop_back(); // 去掉语句体子块
    const auto info = controlStmtInfo(stmt);
    CHECK_FALSE(info.has_value());
}

TEST_CASE("Control.MakeIfFromGroupRejectsNonBranch", "[control]")
{
    // 分组 block 里混入非 $IR/if_branch 子节点 → 明确报错（docs/grammar/if.md §3）
    Fixture f("if True:\n    pass\n");
    f.runCategoryStage();
    REQUIRE(isGroupBlock(f.child(0)));

    AST group = f.child(0); // builtin 规则的子节点，尚未降级
    CHECK_THROWS_WITH(irMakeIfFromGroup(group),
                      Catch::Matchers::ContainsSubstring("只能承载控制流分支语句"));
}

TEST_CASE("Control.KeywordsRegistered", "[control]")
{
    // 三个关键字进词表（tokenizer 据此把 if / elif / else 判为关键字 token）
    Fixture f("pass\n");
    CHECK(f.ctx.keywords->count(u8"if") == 1);
    CHECK(f.ctx.keywords->count(u8"elif") == 1);
    CHECK(f.ctx.keywords->count(u8"else") == 1);
}

TEST_CASE("Control.TransformRulesRegistered", "[control]")
{
    // 三条语句规则各注册一条 TransformRule：语义检查 + 语法转换（无 block-category /
    // 变量名注册 / 变量分析）
    Fixture f("pass\n");
    size_t seen = 0;
    for (const auto &tr : f.ctx.transforms)
    {
        const std::u8string &name = std::get<1>(tr.rule);
        if (name != u8"ifStmt" && name != u8"elifStmt" && name != u8"elseStmt")
            continue;
        ++seen;
        CHECK(tr.semanticCheck.has_value());
        CHECK(!tr.blockCategory.has_value());
        CHECK(!tr.varRegister.has_value());
        CHECK(!tr.varAnalysis.has_value());
        CHECK(tr.syntaxConvert.has_value());
    }
    CHECK(seen == 3);

    // 语句规则的属性与规格一致
    for (const auto &rule : f.ctx.commonBlock->subRules)
    {
        const std::u8string &name = std::get<1>(rule->rule);
        if (name == u8"ifStmt")
        {
            CHECK(rule->attr.category == 2);
            CHECK(rule->attr.head);
            CHECK_FALSE(rule->attr.next);
            CHECK_FALSE(rule->attr.tail);
            CHECK(rule->subBlock == f.ctx.commonBlock); // 语句体自递归
        }
        else if (name == u8"elifStmt")
        {
            CHECK(rule->attr.category == 2);
            CHECK_FALSE(rule->attr.head);
            CHECK(rule->attr.next);
            CHECK_FALSE(rule->attr.tail);
            CHECK(rule->subBlock == f.ctx.commonBlock);
        }
        else if (name == u8"elseStmt")
        {
            CHECK(rule->attr.category == 2);
            CHECK_FALSE(rule->attr.head);
            CHECK(rule->attr.next);
            CHECK(rule->attr.tail);
            CHECK(rule->subBlock == f.ctx.commonBlock);
        }
    }
}

// ---------------------------------------------------------------------------
// 6. 条件表达式与 `:` 的冲突（docs/grammar/if.md §1）
// ---------------------------------------------------------------------------
TEST_CASE("Control.CondExpRangeNeedsParens", "[control]")
{
    // 条件表达式是「commonExp 去掉 Range（`:`）」，因为 `:` 要留给语句块。
    // 括号内仍走完整 commonExp，所以 Range 加括号可以用。
    REQUIRE_NOTHROW(Fixture("if (1:2):\n    pass\n"));
    REQUIRE_NOTHROW(Fixture("if (1:2):\n    pass\nelse:\n    pass\n"));

    // 裸 Range 不成立：`if 1:2:` 里 `1` 是条件，`:` 之后同一行还有 `2` → 语句规则要求
    // `: EOL`，解析失败（`if.md` §1 的非目标）。
    CHECK_THAT(parseError("if 1:2:\n    pass\n"),
               Catch::Matchers::ContainsSubstring("block parse failed"));
}
