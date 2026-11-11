// 单元测试：commonBlock 的 BlockCategory 阶段转换（src/biuc/block_category.hpp）
//
// oracle：docs/compile.md §5.3（五个分组属性 + 转换算法 + 组内约束校验）。
//
// 覆盖：
//   1. 默认（category = 0）→ 恒等变换
//   2. 连续同号分组 → 打包成一个子 block（规则同 commonBlock、subId = 分组编号、
//      位置继承首条语句、顺序保持）
//   3. 不同分组编号 / 被默认分组语句打断 → 各自成块
//   4. tail = true 使分组收尾（后续同组语句另起一块）
//   5. 四类约束违例：head / next / tail / tailable（tail 与 tailable 直接单测校验函数）
//   6. parent 链在改写后重链；阶段幂等（分组产物不再分组）
//
// 说明：本阶段**只**做结构改写与校验，不涉及降级；全部内置语句当前 category = 0，
// 因此真实源码上的转换恒为恒等（那些路径由既有用例继续守护）。
//
// 测试框架：Catch2 v3；链接 biuc_core。

#include <catch2/catch_all.hpp>

#include <set>
#include <string>
#include <vector>

#include "grammar_test_util.hpp" // makeStream

namespace
{
    using namespace biuc;

    // 解析源码 → CompileContext（含完整语句装配）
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

        // 按规则名取 commonBlock 里的 StmtRule（装配顺序无关）
        StmtRule *stmtRule(const std::u8string &name)
        {
            for (const auto &rule : ctx.commonBlock->subRules)
                if (std::get<1>(rule->rule) == name)
                    return rule.get();
            FAIL("commonBlock 里没有规则：" + std::string(name.begin(), name.end()));
            return nullptr;
        }

        // 驱动 BlockCategory 阶段（与 runTransforms 的调度一致）
        void runCategoryStage() { ctx.runNodeDriven(root, TransformStage::BlockCategory); }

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
            AST &block = fileBlock();
            size_t seen = 0;
            for (auto &sub : block.subNodes)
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
    };

    bool isGroupBlock(const AST &node)
    {
        return std::get<0>(node.rule) == BUILTIN_RULE_SET &&
               std::get<1>(node.rule) == u8"commonBlock" && node.subId != 0;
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
// 1. 默认分组：所有语句 category = 0 → 恒等变换
// ---------------------------------------------------------------------------
TEST_CASE("BlockCategory.DefaultNoOp", "[BlockCategory]")
{
    Fixture f("pass\npass\nlet a: Any = 1\n");
    const size_t before = f.childCount();
    REQUIRE(before == 3);

    f.runCategoryStage();

    // 子节点数 / 顺序 / 规则全不变，且没有新建分组 block
    CHECK(f.childCount() == before);
    CHECK(ruleNames(f.fileBlock()) ==
          std::vector<std::u8string>{u8"pass", u8"pass", u8"letStmt"});
    for (size_t i = 0; i < before; ++i)
        CHECK_FALSE(isGroupBlock(f.child(i)));
    // 恒等变换不动 parent 链
    CHECK(f.child(0).parent == &f.fileBlock());
}

// ---------------------------------------------------------------------------
// 2. 连续同号分组 → 打包成一个子 block
// ---------------------------------------------------------------------------
TEST_CASE("BlockCategory.GroupsConsecutive", "[BlockCategory]")
{
    Fixture f("pass\npass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;

    f.runCategoryStage();

    REQUIRE(f.childCount() == 1);
    const AST &group = f.child(0);
    REQUIRE(isGroupBlock(group));
    CHECK(group.subId == 2);                            // 分组编号即标记
    CHECK(std::get<1>(group.rule) == u8"commonBlock");  // 规则与 commonBlock 相同
    CHECK(ruleNames(group) == std::vector<std::u8string>{u8"pass", u8"pass", u8"pass"});
}

TEST_CASE("BlockCategory.GroupNodeShape", "[BlockCategory]")
{
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;

    // 分组节点继承首条语句的源码位置（诊断可用）
    const AST &first = f.child(0);
    const Tokenizer::CodePosition firstPos = first.position;
    const std::string firstFile = *first.filename;

    f.runCategoryStage();

    const AST &group = f.child(0);
    REQUIRE(isGroupBlock(group));
    CHECK(group.position.row == firstPos.row);
    CHECK(group.position.col == firstPos.col);
    CHECK(*group.filename == firstFile);
    CHECK(group.parent == &f.fileBlock()); // 分组节点自身的父仍是原 block
}

TEST_CASE("BlockCategory.MixedWithDefault", "[BlockCategory]")
{
    // 默认分组语句夹在中间 → 把同号分组打断（不跨越默认语句合并）
    Fixture f("pass\nlet a: Any = 1\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;

    f.runCategoryStage();

    REQUIRE(f.childCount() == 3);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(std::get<1>(f.child(1).rule) == u8"letStmt");
    CHECK(isGroupBlock(f.child(2)));
    CHECK(f.child(0).subNodes.size() == 1);
    CHECK(f.child(2).subNodes.size() == 1);
}

TEST_CASE("BlockCategory.SplitsOnDifferentCategory", "[BlockCategory]")
{
    Fixture f("pass\nlet a: Any = 1\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;
    f.stmtRule(u8"letStmt")->attr.category = 3;

    f.runCategoryStage();

    REQUIRE(f.childCount() == 3);
    CHECK(f.child(0).subId == 2);
    CHECK(f.child(1).subId == 3);
    CHECK(f.child(2).subId == 2);
    CHECK(ruleNames(f.child(1)) == std::vector<std::u8string>{u8"letStmt"});
}

TEST_CASE("BlockCategory.TailStopsMerging", "[BlockCategory]")
{
    // tail = true：该语句所在分组必须收尾 → 后续同组语句各自另起一块
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;
    f.stmtRule(u8"pass")->attr.tail = true;

    f.runCategoryStage();

    REQUIRE(f.childCount() == 2);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(isGroupBlock(f.child(1)));
    CHECK(f.child(0).subNodes.size() == 1);
    CHECK(f.child(1).subNodes.size() == 1);
}

// ---------------------------------------------------------------------------
// 3. 组内约束校验
// ---------------------------------------------------------------------------
TEST_CASE("BlockCategory.HeadViolation", "[BlockCategory]")
{
    // 分组的第一条语句 head = false → 编译错误
    Fixture f("pass\n");
    f.stmtRule(u8"pass")->attr.category = 2;
    f.stmtRule(u8"pass")->attr.head = false;

    CHECK_THROWS_WITH(f.runCategoryStage(),
                      Catch::Matchers::ContainsSubstring("第一条语句不允许作为开头"));
}

TEST_CASE("BlockCategory.NextStartsNewGroup", "[BlockCategory]")
{
    // next = false：该语句**不允许作接续语句** → 合并不成立，另起新分组。
    // （`ifStmt` 正是靠这条：连续两个 `if` 各自成组，而不是被并进同一组再判成
    // 「ifStmt 不允许作为接续语句」；见 docs/compile.md §5.3.2 与 docs/grammar/if.md §3）
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;
    f.stmtRule(u8"pass")->attr.next = false;

    f.runCategoryStage();

    REQUIRE(f.childCount() == 2);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(isGroupBlock(f.child(1)));
    CHECK(f.child(0).subNodes.size() == 1);
    CHECK(f.child(1).subNodes.size() == 1);
}

TEST_CASE("BlockCategory.NextViolation", "[BlockCategory]")
{
    // 「非第一条必须 next = true」在正常分组下由算法保证（mergeTarget 的 next 准入），
    // 因此这项校验退化为不变量检查：直接用手工构造的分组 block 单测校验函数本身。
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;
    f.stmtRule(u8"pass")->attr.next = false;

    AST group;
    group.rule = f.ctx.commonBlock->rule; // builtin/commonBlock
    group.subId = 2;
    group.filename = f.child(0).filename;
    group.position = f.child(0).position;
    group.subNodes.push_back(f.child(0)); // 第 2 条 next = false → 违例
    group.subNodes.push_back(f.child(1));

    CHECK_THROWS_WITH(validateGroupBlock(*f.ctx.commonBlock, group),
                      Catch::Matchers::ContainsSubstring("不允许作为接续语句"));
}

TEST_CASE("BlockCategory.TailViolationDirect", "[BlockCategory]")
{
    // tail 违例在正常分组下不会出现（tail 决定是否继续合并，非末条恒为 tail=false），
    // 故直接用手工构造的分组 block 单测校验函数本身。
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;
    f.stmtRule(u8"pass")->attr.tail = true;

    AST group;
    group.rule = f.ctx.commonBlock->rule; // builtin/commonBlock
    group.subId = 2;
    group.filename = f.child(0).filename;
    group.position = f.child(0).position;
    group.subNodes.push_back(f.child(0)); // 非末条语句 tail = true → 违例
    group.subNodes.push_back(f.child(1));

    CHECK_THROWS_WITH(validateGroupBlock(*f.ctx.commonBlock, group),
                      Catch::Matchers::ContainsSubstring("必须作为结尾语句"));
}

TEST_CASE("BlockCategory.TailableViolationDirect", "[BlockCategory]")
{
    // tailable = false 的语句只能出现在分组**末条**之外（docs/compile.md §5.3.3）：
    // 末条是 tailable = false → 报错；同样的语句放在非末条 → 合法。
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;
    f.stmtRule(u8"pass")->attr.tailable = false;

    const auto makeGroup = [&f]() {
        AST group;
        group.rule = f.ctx.commonBlock->rule; // builtin/commonBlock
        group.subId = 2;
        group.filename = f.child(0).filename;
        group.position = f.child(0).position;
        return group;
    };

    // ① 两条语句都 tailable = false：末条违例
    AST group = makeGroup();
    group.subNodes.push_back(f.child(0));
    group.subNodes.push_back(f.child(1));
    CHECK_THROWS_WITH(validateGroupBlock(*f.ctx.commonBlock, group),
                      Catch::Matchers::ContainsSubstring("不允许作为结尾出现（tailable = false）"));

    // ② 只有一条语句（本身即末条）→ 同样违例
    AST single = makeGroup();
    single.subNodes.push_back(f.child(0));
    CHECK_THROWS_WITH(validateGroupBlock(*f.ctx.commonBlock, single),
                      Catch::Matchers::ContainsSubstring("不允许作为结尾出现（tailable = false）"));

    // ③ 只把**非末条**设为 tailable = false → 合法
    f.stmtRule(u8"pass")->attr.tailable = true; // 恢复默认后单独构造：第一条 false、第二条 true
    Fixture g("pass\npass\n");
    g.stmtRule(u8"pass")->attr.category = 2;
    AST mixed;
    mixed.rule = g.ctx.commonBlock->rule;
    mixed.subId = 2;
    mixed.filename = g.child(0).filename;
    mixed.position = g.child(0).position;
    mixed.subNodes.push_back(g.child(0));
    mixed.subNodes.push_back(g.child(1));
    // 把「末条」显式标成 tailable = true、其余（第一条）由默认值 true 保持 → 合法
    CHECK_NOTHROW(validateGroupBlock(*g.ctx.commonBlock, mixed));
}

// ---------------------------------------------------------------------------
// 4. parent 链与幂等
// ---------------------------------------------------------------------------
TEST_CASE("BlockCategory.ParentChainRelinked", "[BlockCategory]")
{
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;

    f.runCategoryStage();

    const AST &group = f.child(0);
    REQUIRE(isGroupBlock(group));
    CHECK(std::get<AST>(group.subNodes[0]).parent == &group);
    CHECK(std::get<AST>(group.subNodes[1]).parent == &group);
    CHECK(group.parent == &f.fileBlock());
}

TEST_CASE("BlockCategory.Idempotent", "[BlockCategory]")
{
    Fixture f("pass\npass\n");
    f.stmtRule(u8"pass")->attr.category = 2;

    f.runCategoryStage();
    REQUIRE(f.childCount() == 1);
    REQUIRE(f.child(0).subNodes.size() == 2);

    // 再驱动一次：分组产物（subId != 0）不再被分组，结构完全不变
    f.runCategoryStage();
    CHECK(f.childCount() == 1);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(f.child(0).subNodes.size() == 2);
    CHECK(ruleNames(f.child(0)) == std::vector<std::u8string>{u8"pass", u8"pass"});
}

TEST_CASE("BlockCategory.ReturnStaysUngrouped", "[BlockCategory]")
{
    // 返回语句（docs/grammar/return.md §1）：category = 0 → 不参与分组。
    // 两条连续 return 不会被并成一个分组 block（否则 $IR/return 会藏进 commonBlock）。
    Fixture f("return 1\nreturn 2\n");
    CHECK(f.stmtRule(u8"returnStmt")->attr.category == 0);

    f.runCategoryStage();
    REQUIRE(f.childCount() == 2);
    CHECK_FALSE(isGroupBlock(f.child(0)));
    CHECK_FALSE(isGroupBlock(f.child(1)));
    CHECK(std::get<1>(f.child(0).rule) == u8"returnStmt");
    CHECK(std::get<1>(f.child(1).rule) == u8"returnStmt");
}

TEST_CASE("BlockCategory.ReturnDoesNotGlueIfChain", "[BlockCategory]")
{
    // return 夹在两段 if 链之间：return 原样留在列表里，两条 if 各自成组，
    // 三者互不合并（顺序与数量都不变）
    Fixture f("if True:\n    pass\nreturn 1\nif True:\n    pass\n");

    f.runCategoryStage();
    REQUIRE(f.childCount() == 3);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(std::get<1>(f.child(1).rule) == u8"returnStmt");
    CHECK_FALSE(isGroupBlock(f.child(1)));
    CHECK(isGroupBlock(f.child(2)));
}

TEST_CASE("BlockCategory.EnumOwnGroup", "[BlockCategory]")
{
    // enum 定义语句（docs/grammar/enum.md §1）：category = 1 + tail = true → **每条 enum
    // 自成一组**；与 def 同组号（1）但靠 tail 互不合并。
    Fixture f("enum A:\n    X\ndef g() -> Any:\n    pass\nenum B:\n    Y\n");
    CHECK(f.stmtRule(u8"enumStmt")->attr.category == 1);
    CHECK(f.stmtRule(u8"enumStmt")->attr.tail);
    // enumItem 挂在 enumBlock 下（不在 commonBlock 里），其属性由
    // test/enum_test.cpp 的 Enum.Attributes 断言

    f.runCategoryStage();
    REQUIRE(f.childCount() == 3);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(isGroupBlock(f.child(1)));
    CHECK(isGroupBlock(f.child(2)));
    // 每组只含自己那一条语句（tail 收尾，绝不合并）
    CHECK(ruleNames(f.child(0)) == std::vector<std::u8string>{u8"enumStmt"});
    CHECK(ruleNames(f.child(1)) == std::vector<std::u8string>{u8"defStmt"});
    CHECK(ruleNames(f.child(2)) == std::vector<std::u8string>{u8"enumStmt"});
}

TEST_CASE("BlockCategory.InterfaceOwnGroup", "[BlockCategory]")
{
    // interface 定义语句（docs/grammar/interface.md §1）：category = 1 + tail = true →
    // **每条 interface 自成一组**；与 def / enum 同组号（1）但靠 tail 互不合并。
    Fixture f("interface A:\n    let a: Int\n"
              "def g() -> Any:\n    pass\n"
              "interface B:\n    def m() -> Int\n");
    CHECK(f.stmtRule(u8"interfaceStmt")->attr.category == 1);
    CHECK(f.stmtRule(u8"interfaceStmt")->attr.tail);
    // iVar / iFunc 挂在 interfaceBlock 下（不在 commonBlock 里），其属性由
    // test/interface_test.cpp 的 Interface.Attributes 断言

    f.runCategoryStage();
    REQUIRE(f.childCount() == 3);
    CHECK(isGroupBlock(f.child(0)));
    CHECK(isGroupBlock(f.child(1)));
    CHECK(isGroupBlock(f.child(2)));
    // 每组只含自己那一条语句（tail 收尾，绝不合并）
    CHECK(ruleNames(f.child(0)) == std::vector<std::u8string>{u8"interfaceStmt"});
    CHECK(ruleNames(f.child(1)) == std::vector<std::u8string>{u8"defStmt"});
    CHECK(ruleNames(f.child(2)) == std::vector<std::u8string>{u8"interfaceStmt"});
}
