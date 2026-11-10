// 单元测试：循环 / 块区域控制语句（docs/grammar/loop.md + src/biuc/loop.hpp）
//
// 覆盖：
//   1. 六条语句规则的解析（whileStmt / forStmt / blockStmt / labelStmt / breakStmt /
//      continueStmt）与分组属性（category / head / next / tail / tailable）
//   2. BlockCategory 分组：标签与循环同组、连续两个循环各自成组、只有标签 → 报错
//   3. $IR 形状：语句 → $IR/loop_* 载荷（第一跳）→ $IR/loop（分组第二跳）
//   4. $IR 访问器（irLoopKindOf / irLoopCondOf / irLoopIterableOf / irLoopVarNameOf /
//      irLoopLabelNameOf / irLoopBodyOf）与 LoopKind
//   5. 非法写法：标签独占分组、循环变量与体内 let 重名、结构非法
//
// 测试框架：Catch2 v3；文法装配与 macro_test / control_test 共用 grammar_test_util.hpp。

#include <catch2/catch_all.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <set>
#include <string>

#include "grammar_test_util.hpp"

using namespace biuc;
using Catch::Matchers::ContainsSubstring;

namespace
{
    using namespace biuc;

    // 完整流水线：解析 → 语义检查 → transform（BlockCategory + SyntaxConvert）→ $IR 树。
    // 与 control_test / 真实编译路径同款（CompileContext 构造内置环境）。
    struct LoopFixture
    {
        CompileContext ctx;
        AST root;

        explicit LoopFixture(const std::string &text)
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

        // 只跑 BlockCategory 阶段（分组与合法性检查在此发生）
        void runCategoryStage() { ctx.runNodeDriven(root, TransformStage::BlockCategory); }

        // 完整流水线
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

        // 在 commonBlock 的语句规则表里按 RuleKey 查（属性断言用）
        std::shared_ptr<StmtRule> stmtRule(const std::u8string &name)
        {
            for (const auto &rule : ctx.blocks[0]->subRules)
                if (rule != nullptr && std::get<1>(rule->rule) == name)
                    return rule;
            return nullptr;
        }
    };

    bool isIr(const AST &node, const char8_t *name)
    {
        return std::get<0>(node.rule) == IR_RULE_SET && std::get<1>(node.rule) == name;
    }

    // 承载 block 下按规则名过滤的 $IR 子节点
    std::vector<const AST *> bodyNodes(const AST &body, const std::u8string &ruleName)
    {
        std::vector<const AST *> out;
        for (const auto &sub : body.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &node = std::get<AST>(sub);
            if (std::get<0>(node.rule) == IR_RULE_SET && std::get<1>(node.rule) == ruleName)
                out.push_back(&node);
        }
        return out;
    }

    // 顶层的 $IR/func 的承载 block（subId 0 = init 入口）
    const AST *initCarrier(const AST &moduleRoot)
    {
        for (const auto &sub : moduleRoot.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &func = std::get<AST>(sub);
            if (!isIr(func, u8"func") || func.subId != 0)
                continue;
            return &std::get<AST>(func.subNodes[0]);
        }
        return nullptr;
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 语句规则与分组属性（loop.md §1/§3、compile.md §5.3.1）
// ---------------------------------------------------------------------------
TEST_CASE("Loop.RuleAttributes", "[loop]")
{
    LoopFixture f("pass\n");

    struct Expected
    {
        std::u8string name;
        size_t category;
        bool head;
        bool next;
        bool tail;
        bool tailable;
    };
    const std::vector<Expected> expected = {
        {u8"whileStmt", 3, true, true, true, true},
        {u8"forStmt", 3, true, true, true, true},
        {u8"blockStmt", 3, true, true, true, true},
        // 标签：自成一组（next = false）、不能结尾（tailable = false）
        {u8"labelStmt", 3, true, false, false, false},
        // break / continue 不参与分组
        {u8"breakStmt", 0, true, true, false, true},
        {u8"continueStmt", 0, true, true, false, true},
    };
    for (const auto &e : expected)
    {
        INFO("rule: " << std::string(e.name.begin(), e.name.end()));
        auto rule = f.stmtRule(e.name);
        REQUIRE(rule != nullptr);
        CHECK(rule->attr.category == e.category);
        CHECK(rule->attr.head == e.head);
        CHECK(rule->attr.next == e.next);
        CHECK(rule->attr.tail == e.tail);
        CHECK(rule->attr.tailable == e.tailable);
        // 前三条带缩进子块（commonBlock 自递归），后三条无子块
        CHECK((rule->subBlock != nullptr) == (e.name == u8"whileStmt" || e.name == u8"forStmt" ||
                                             e.name == u8"blockStmt"));
    }
}

TEST_CASE("Loop.ParseShapes", "[loop]")
{
    // 六条语句各自能解析出来（语句层的规则名）
    const std::vector<std::pair<std::string, std::u8string>> cases = {
        {"while True:\n    pass\n", u8"whileStmt"},
        {"for v in items:\n    pass\n", u8"forStmt"},
        {"block:\n    pass\n", u8"blockStmt"},
        {"~> L\nblock:\n    pass\n", u8"labelStmt"},
        {"~> L\nblock:\n    break L\n", u8"labelStmt"},
        {"while True:\n    break\n", u8"whileStmt"},
        {"while True:\n    continue\n", u8"whileStmt"},
    };
    for (const auto &[text, ruleName] : cases)
    {
        INFO("source: " << text);
        LoopFixture f(text);
        AST &root = f.fileBlock();
        REQUIRE(!root.subNodes.empty());
        // 标签 + 循环是**两条**顶层语句（分组发生在 BlockCategory 阶段），故这里只要求
        // 「第一层语句里出现期望的规则名」
        bool found = false;
        for (size_t i = 0; i < root.subNodes.size(); ++i)
            if (const AST *stmt = subAst(root, i))
                if (std::get<1>(stmt->rule) == ruleName)
                    found = true;
        CHECK(found);
    }

    // 语句体是缩进子块（subBlock = commonBlock 自递归）
    LoopFixture f("while True:\n    pass\n    pass\n");
    const AST *stmt = subAst(f.fileBlock(), 0);
    REQUIRE(stmt != nullptr);
    const AST *body = nullptr;
    for (size_t i = 0; i < stmt->subNodes.size(); ++i)
        if (const AST *part = subAst(*stmt, i))
            if (std::get<1>(part->rule) == u8"commonBlock")
                body = part;
    REQUIRE(body != nullptr);
    CHECK(body->subNodes.size() == 2);
}

// ---------------------------------------------------------------------------
// 2. BlockCategory 分组（loop.md §3）
// ---------------------------------------------------------------------------
TEST_CASE("Loop.LabelAttachesToLoop", "[loop]")
{
    // 标签 + 循环 → 同一分组 block（category = 3、subId = 3），两条语句
    LoopFixture f("~> L\nwhile True:\n    break L\n");
    // BlockCategory 阶段单独跑一遍，观察分组产物
    AST &root = f.fileBlock();
    f.runCategoryStage();
    // 文件根 block 下应只有 1 个分组 block
    REQUIRE(root.subNodes.size() == 1);
    const AST *group = subAst(root, 0);
    REQUIRE(group != nullptr);
    CHECK(std::get<1>(group->rule) == u8"commonBlock");
    CHECK(group->subId == 3); // 分组编号 = category
    REQUIRE(group->subNodes.size() == 2);
    CHECK(std::get<1>(subAst(*group, 0)->rule) == u8"labelStmt");
    CHECK(std::get<1>(subAst(*group, 1)->rule) == u8"whileStmt");
}

TEST_CASE("Loop.ConsecutiveLoopsSplit", "[loop]")
{
    // 循环的 tail = true → 一组一个循环；连续两个 while 各自成组
    LoopFixture f("while True:\n    break\nwhile False:\n    pass\n");
    AST &root = f.fileBlock();
    f.runCategoryStage();
    REQUIRE(root.subNodes.size() == 2);
    for (size_t i = 0; i < 2; ++i)
    {
        const AST *group = subAst(root, i);
        REQUIRE(group != nullptr);
        CHECK(group->subId == 3);
        REQUIRE(group->subNodes.size() == 1);
        CHECK(std::get<1>(subAst(*group, 0)->rule) == u8"whileStmt");
    }
}

TEST_CASE("Loop.LabelAloneRejected", "[loop]")
{
    // tailable = false → 标签不能是分组的最后一条 → 「~> L」后面必须有循环/块
    LoopFixture f("~> L\npass\n");
    CHECK_THAT(f.compileError(), ContainsSubstring("不允许作为结尾出现（tailable = false）"));
}

TEST_CASE("Loop.LabelBeforeOtherStmtRejected", "[loop]")
{
    // 标签只能贴在循环/块区域上：`~> L` 后紧跟 if（category 2，不并入 category 3 分组）
    // → 标签独自成为分组末条 → 与上一用例同一条 tailable 约束报错。
    //（irMakeLoopFromGroup 里「标签必须应用在 while/for/block 上」是同一情形的兜底检查，
    // 源码路径上已由 block-category 阶段先行拦下。）
    LoopFixture f("~> L\nif True:\n    pass\n");
    CHECK_THAT(f.compileError(), ContainsSubstring("不允许作为结尾出现（tailable = false）"));
}

// ---------------------------------------------------------------------------
// 3/4. $IR 形状与访问器（loop.md §2）
// ---------------------------------------------------------------------------
TEST_CASE("Loop.IrShapeWhile", "[loop]")
{
    LoopFixture f("while cond:\n    pass\n");
    const AST root = f.compile();
    const AST *body = initCarrier(root);
    REQUIRE(body != nullptr);
    const auto loops = bodyNodes(*body, u8"loop");
    REQUIRE(loops.size() == 1);
    const AST &loop = *loops[0];
    CHECK(irLoopKindOf(loop) == static_cast<size_t>(LoopKind::While));
    REQUIRE(irLoopCondOf(loop) != nullptr);   // $IR/loop_cond 内的条件表达式
    CHECK(irLoopIterableOf(loop) == nullptr); // while 没有迭代对象
    CHECK(irLoopVarNameOf(loop).empty());     // 也没有迭代变量
    CHECK(irLoopLabelNameOf(loop).empty());   // 无标签
    CHECK(irLoopPartOf(loop, u8"loop_body") != nullptr);
}

TEST_CASE("Loop.IrShapeFor", "[loop]")
{
    LoopFixture f("for item in items:\n    pass\n");
    const AST root = f.compile();
    const AST *body = initCarrier(root);
    REQUIRE(body != nullptr);
    const auto loops = bodyNodes(*body, u8"loop");
    REQUIRE(loops.size() == 1);
    const AST &loop = *loops[0];
    CHECK(irLoopKindOf(loop) == static_cast<size_t>(LoopKind::For));
    CHECK(irLoopCondOf(loop) == nullptr);
    REQUIRE(irLoopIterableOf(loop) != nullptr); // 迭代对象表达式
    CHECK(irLoopVarNameOf(loop) == u8"item");
    CHECK(irLoopLabelNameOf(loop).empty());
}

TEST_CASE("Loop.IrShapeBlockWithLabel", "[loop]")
{
    LoopFixture f("~> L\nblock:\n    break L\n");
    const AST root = f.compile();
    const AST *body = initCarrier(root);
    REQUIRE(body != nullptr);
    const auto loops = bodyNodes(*body, u8"loop");
    REQUIRE(loops.size() == 1);
    const AST &loop = *loops[0];
    CHECK(irLoopKindOf(loop) == static_cast<size_t>(LoopKind::Block));
    CHECK(irLoopLabelNameOf(loop) == u8"L");
    CHECK(irLoopCondOf(loop) == nullptr);
    CHECK(irLoopIterableOf(loop) == nullptr);
    // 体里是 $IR/break（名字 token 就是标签名）
    const AST &loopBody = irLoopBodyOf(loop);
    const auto breaks = bodyNodes(loopBody, u8"break");
    REQUIRE(breaks.size() == 1);
    CHECK(irLoopNameOf(*breaks[0], u8"break") == u8"L");
}

TEST_CASE("Loop.IrShapeBreakContinue", "[loop]")
{
    // 无名 break / continue：$IR/break 与 $IR/continue 无名字 token
    LoopFixture f("while True:\n    break\n    continue\n");
    const AST root = f.compile();
    const AST *body = initCarrier(root);
    REQUIRE(body != nullptr);
    const auto loops = bodyNodes(*body, u8"loop");
    REQUIRE(loops.size() == 1);
    const AST &loopBody = irLoopBodyOf(*loops[0]);
    const auto breaks = bodyNodes(loopBody, u8"break");
    const auto continues = bodyNodes(loopBody, u8"continue");
    REQUIRE(breaks.size() == 1);
    REQUIRE(continues.size() == 1);
    CHECK(irLoopNameOf(*breaks[0], u8"break").empty());
    CHECK(irLoopNameOf(*continues[0], u8"continue").empty());
}

TEST_CASE("Loop.BodyStatementsLowered", "[loop]")
{
    // 体内语句各自降级（let → $IR/var_def、表达式语句 → $IR/exp、嵌套 while → $IR/loop）
    LoopFixture f("while True:\n    let x: Any = 1\n    cap(x)\n    while False:\n        pass\n");
    const AST root = f.compile();
    const AST *body = initCarrier(root);
    REQUIRE(body != nullptr);
    const auto loops = bodyNodes(*body, u8"loop");
    REQUIRE(loops.size() == 1);
    const AST &outerBody = irLoopBodyOf(*loops[0]);
    CHECK(bodyNodes(outerBody, u8"var_def").size() == 1);
    CHECK(bodyNodes(outerBody, u8"exp").size() == 1);
    CHECK(bodyNodes(outerBody, u8"loop").size() == 1); // 嵌套 while
}

// ---------------------------------------------------------------------------
// 5. 非法写法
// ---------------------------------------------------------------------------
TEST_CASE("Loop.ForVarShadowRejected", "[loop]")
{
    // for 的迭代变量在体内可见 → 体内同名的 let 是重复定义（SemanticCheck 阶段报错）
    LoopFixture f("for v in items:\n    let v: Any = 1\n    cap(v)\n");
    CHECK_THAT(f.compileError(), ContainsSubstring("变量名在当前词法作用域中已定义：v"));
}

TEST_CASE("Loop.ForVarShadowNestedAllowed", "[loop]")
{
    // 体内**嵌套块**里的同名 let 不算重名（内层遮蔽外层）：不抛错
    LoopFixture f("for v in items:\n    if True:\n        let v: Any = 1\n        cap(v)\n");
    CHECK(f.compileError() == "<no exception>");
}

TEST_CASE("Loop.BreakOutsideLoopRejected", "[loop]")
{
    // 不在任何循环/块区域里的 break：代码生成阶段（循环栈为空）报错
    LoopFixture f("break\n");
    // 生成阶段才有循环栈；这里断言 $IR 树里确实生成了 $IR/break（延迟到生成期判定）
    const AST root = f.compile();
    const AST *body = initCarrier(root);
    REQUIRE(body != nullptr);
    CHECK(bodyNodes(*body, u8"break").size() == 1);
}

TEST_CASE("Loop.KeywordReserved", "[loop]")
{
    // while / for / in / block / break / continue 都是关键字，不能作变量名
    for (const char *text : {"let while: Any = 1\n", "let for: Any = 1\n", "let block: Any = 1\n", "let break: Any = 1\n"})
    {
        INFO("source: " << text);
        CHECK(parseError(text) != "<no exception>");
    }
}
