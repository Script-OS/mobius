// 单元测试：变量定义与初始化语句（src/biuc/var.hpp + src/biu_rt/layout.h / ops.h §7.2）
//
// oracle：docs/grammar/var.md（§1 语法、§3 三阶段、§4 控制流级词法作用域、§5 $IR/var_def、
// §6 帧槽与 var_desc）+ docs/runtime/layout.md §4（var_desc 三槽）。
//
// 覆盖：
//   1. 文法（builtin/letStmt、builtin/constStmt）：两种形式的全展开与各种省略组合、歧义
//      （`:` 与 commonExp 层 13 的 Range、`=` 的截断）、缺 `=` 的 const / 缺名的报错
//   2. 语义：当前控制流级词法作用域内不重名；import 绑定名与同名 let 共存（帧优先遮蔽）
//   3. transform：$IR/var_def 的 subId（0 = let / 1 = const）与三个载荷子节点的**存在性
//      组合**（省略的部分不伪造空节点）
//   4. 运行期原语：biu_var_def / biu_frame_var_value——三槽内容、const 的 FIELD_TAG_CONST、
//      类型约束（**类型槽 NULL 恒为 builtin.None，不是 Any**）、槽越界 / 非 var_desc / 名类型
//   5. 初始化槽的 refExp 组件优先（var.md §1 / ref.md §7）：`ref(...)` 与普通表达式都
//      能作初始化值，且两者在 $IR 里可区分（组件节点的语法细节见 test/ref_test.cpp）
//
// MLIR 结构与 JIT 真实执行另见 test/exp_lowering_test.cpp 里带 `[var]` 标签的用例
//（那里的 ExpFixture 已具备 generateIR + ExecutionEngine 夹具，避免重复搭建）。
//
// 测试框架：Catch2 v3；链接 biu_rt + biuc_core。

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "grammar_test_util.hpp" // parseAll / parseError / CompileContext

#include "../src/biu_rt/ops.h" // biu_var_def / biu_frame_var_value / biu_scope_define

// 标准模块入口声明（layout.md §6.3）：前置声明携带 asm 标签绑定导出符号
extern "C" biu_ptr BIU_MODULE_INIT_FN(builtin)(runtime_ctx *ctx, biu_ptr callee, biu_ptr args)
    asm(BIU_MODULE_INIT_SYMBOL(builtin));

namespace
{
    using namespace biuc;

    // ---------------------------------------------------------------------
    // 编译辅助
    // ---------------------------------------------------------------------

    std::unique_ptr<CompileContext> makeTextContext(const std::string &text)
    {
        return std::make_unique<CompileContext>(TokenStream(Tokenizer("test.biu", makeStream(text), false)));
    }

    // 解析 + 语义检查 + transform → 最终 $IR 树
    AST compileSource(const std::string &text)
    {
        auto ctx = makeTextContext(text);
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        ctx->resolveImportBindings({});
        return ctx->runTransforms(*ast);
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

    // $IR/var_def 的载荷子节点（按规则名找；省略的部分没有节点）
    const AST *payloadOf(const AST &node, std::u8string_view ruleName)
    {
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub) && std::get<1>(std::get<AST>(sub).rule) == ruleName)
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 只含 token 的节点的首 token 文本（本文件只取名字）
    std::u8string tokenText(const AST &node, size_t index)
    {
        size_t seen = 0;
        for (const auto &sub : node.subNodes)
        {
            if (!std::holds_alternative<TokenStream::Token>(sub))
                continue;
            if (seen++ == index)
                return std::get<TokenStream::Token>(sub).data;
        }
        return u8"";
    }

    // 语句级解析结果的 rule 名（"letStmt" / "constStmt"）
    std::string stmtRuleOf(const AST &stmt) { return std::string(std::get<1>(stmt.rule).begin(), std::get<1>(stmt.rule).end()); }

    // 只解析、不跑 transform：走 CompileContext::parseTopLevel（与编译器同一套装配，
    // 含 commonExp->rule），返回 builtin/moduleRoot 树。
    AST parseTop(const std::string &text)
    {
        auto ctx = makeTextContext(text);
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        return *ast;
    }

    // moduleRoot 子 0 = 文件根 block；它的第一个子节点就是第一个语句。
    const AST *firstStmt(const AST &moduleRoot)
    {
        REQUIRE(!moduleRoot.subNodes.empty());
        const AST &block = std::get<AST>(moduleRoot.subNodes[0]);
        REQUIRE(!block.subNodes.empty());
        REQUIRE(std::holds_alternative<AST>(block.subNodes[0]));
        return &std::get<AST>(block.subNodes[0]);
    }

    // ---------------------------------------------------------------------
    // 运行期夹具（与 ops_test 同款：pin 全部对象、ctx.callerFrame = 帧）
    // ---------------------------------------------------------------------

    static bool bytesEqCStr(biu_ptr p, const char *s)
    {
        if (p == nullptr || ((biu_bytes *)p)->head.type != GC_TYPE_BYTES)
            return false;
        biu_bytes *b = (biu_bytes *)p;
        const size_t len = strlen(s);
        return b->size == len && memcmp(b->value, s, len) == 0;
    }

    static biu_bytes *makeBytes(GCState *state, const std::string &text)
    {
        biu_bytes *b = createGCBytes(state, true, text.size());
        if (!text.empty())
            memcpy(b->value, text.data(), text.size());
        return b;
    }

    struct VarRuntimeFixture
    {
        GCState *state;
        biu_tuple *frame;
        runtime_ctx ctx;

        VarRuntimeFixture() : state(createGCState()), frame(biu_frame_create(state, true, 16)), ctx()
        {
            biu_runtime_ctx_init(&ctx, state);
            ctx.callerFrame = frame;
            REQUIRE(loadBuiltin());
        }

        ~VarRuntimeFixture() { releaseGCState(state); }

        // builtin 锚点（类型约束检查经 ctx->builtins 解析 Any / None / Int …）
        bool loadBuiltin()
        {
            biu_object *mod = createGCObject(state, true, nullptr, nullptr, 2);
            mod->extendType = BIU_MODULE_EXTEND_TYPE;
            object_set_field(mod, BIU_MODULE_NAME_FIELD, (biu_ptr)makeBytes(state, "builtin"),
                             FIELD_TAG_COMMON);
            biu_ptr r = BIU_MODULE_INIT_FN(builtin)(&ctx, (biu_ptr)mod, (biu_ptr)state->emptyTuple);
            return r == (biu_ptr)mod && ctx.exception == nullptr;
        }

        biu_ptr builtinVar(const char *name) { return biu_builtin_var(&ctx, name); }
    };
} // namespace

// ---------------------------------------------------------------------------
// 1. 文法：let 的四种组合
// ---------------------------------------------------------------------------
TEST_CASE("VarGrammar.LetForms", "[var]")
{
    // `let x: Int = 5` —— 四个部分齐全
    {
        const AST root = parseTop("let x: Int = 5\n");
        const AST *stmt = firstStmt(root);
        REQUIRE(stmt != nullptr);
        CHECK(stmtRuleOf(*stmt) == "letStmt");
        const std::optional<VarStmtInfo> info = varStmtInfo(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->kind == VarKind::Let);
        CHECK(info->name == u8"x");
        CHECK(info->typeExpr != nullptr);
        CHECK(info->initExpr != nullptr);
    }
    // `let x: Any` —— 只有名字 + 约束（初始化省略）。**约束不可省略**：
    // 源码 `let x` 现在解析失败（见 VarGrammar.ConstraintRequired）。
    {
        const AST root = parseTop("let x: Any\n");
        const AST *stmt = firstStmt(root);
        REQUIRE(stmt != nullptr);
        const std::optional<VarStmtInfo> info = varStmtInfo(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->name == u8"x");
        CHECK(info->typeExpr != nullptr);
        CHECK(info->initExpr == nullptr);
    }
    // `let x: Int` —— 有约束、无初始化
    {
        const AST root = parseTop("let x: Int\n");
        const AST *stmt = firstStmt(root);
        REQUIRE(stmt != nullptr);
        const std::optional<VarStmtInfo> info = varStmtInfo(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->typeExpr != nullptr);
        CHECK(info->initExpr == nullptr);
    }
    // `let x: Any = 5` —— 约束 + 初始化（约束必写，`Any` 由源码显式给出）
    {
        const AST root = parseTop("let x: Any = 5\n");
        const AST *stmt = firstStmt(root);
        REQUIRE(stmt != nullptr);
        const std::optional<VarStmtInfo> info = varStmtInfo(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->typeExpr != nullptr);
        CHECK(info->initExpr != nullptr);
    }
}

// ---------------------------------------------------------------------------
// 2. 文法：const 的两种组合（初始化是**必需**的第四部分）
// ---------------------------------------------------------------------------
TEST_CASE("VarGrammar.ConstForms", "[var]")
{
    // `const k: Int = 5`
    {
        const AST root = parseTop("const k: Int = 5\n");
        const AST *stmt = firstStmt(root);
        REQUIRE(stmt != nullptr);
        CHECK(stmtRuleOf(*stmt) == "constStmt");
        const std::optional<VarStmtInfo> info = varStmtInfo(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->kind == VarKind::Const);
        CHECK(info->name == u8"k");
        CHECK(info->typeExpr != nullptr);
        CHECK(info->initExpr != nullptr);
    }
    // `const k: Any = 5` —— 约束必写（`const k = 5` 现在解析失败），初始化必须存在
    {
        const AST root = parseTop("const k: Any = 5\n");
        const AST *stmt = firstStmt(root);
        REQUIRE(stmt != nullptr);
        const std::optional<VarStmtInfo> info = varStmtInfo(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->kind == VarKind::Const);
        CHECK(info->typeExpr != nullptr);
        CHECK(info->initExpr != nullptr);
    }
}

// ---------------------------------------------------------------------------
// 3. 文法：畸形语句 → 解析期失败（与 import 的畸形语句同款约定）
// ---------------------------------------------------------------------------
TEST_CASE("VarGrammar.Malformed", "[var]")
{
    // const 缺初始化：语法层 `=` 组 min = 1 → 无规则匹配 → block parse failed.
    CHECK_THAT(parseError("const k: Int\n"),
               Catch::Matchers::ContainsSubstring("block parse failed."));
    // 缺变量名
    CHECK_THAT(parseError("let = 5\n"),
               Catch::Matchers::ContainsSubstring("block parse failed."));
    CHECK_THAT(parseError("const = 5\n"),
               Catch::Matchers::ContainsSubstring("block parse failed."));
    // **缺类型约束**（`:` 组 min = max = 1，docs/grammar/var.md §1）：
    // `let x` / `let x = 5` / `const k = 5` 一律解析失败 —— 约束必须显式书写。
    CHECK_THAT(parseError("let x\n"),
               Catch::Matchers::ContainsSubstring("block parse failed."));
    CHECK_THAT(parseError("let x = 5\n"),
               Catch::Matchers::ContainsSubstring("block parse failed."));
    CHECK_THAT(parseError("const k = 5\n"),
               Catch::Matchers::ContainsSubstring("block parse failed."));
    // 写了约束即合法（`let` 可无初始化、`const` 仍必须有）
    CHECK_NOTHROW(parseTop("let x: Any\n"));
    CHECK_NOTHROW(parseTop("let x: Int\n"));
    CHECK_NOTHROW(parseTop("let x: Any = 5\n"));
    CHECK_NOTHROW(parseTop("const k: Any = 5\n"));
}

// ---------------------------------------------------------------------------
// 4. 文法：类型约束里的 `:` 不与 commonExp 的 Range 混淆
// ---------------------------------------------------------------------------
TEST_CASE("VarGrammar.TypeExpressionBoundaries", "[var]")
{
    // 类型约束自己是 commonExp：`a : b` 在约束内部是 Range 二元运算，外层 `=` 被正确截断
    const AST root = parseTop("let x: a : b = 1\n");
    const AST *stmt = firstStmt(root);
    REQUIRE(stmt != nullptr);
    const std::optional<VarStmtInfo> info = varStmtInfo(*stmt);
    REQUIRE(info.has_value());
    REQUIRE(info->typeExpr != nullptr);
    CHECK(std::get<1>(info->typeExpr->rule) == u8"expression-stmt");
    CHECK(info->typeExpr->subId == static_cast<size_t>(CommonExpId::Range));
    CHECK(info->initExpr != nullptr); // `= 1` 未被类型表达式吞掉
}

// ---------------------------------------------------------------------------
// 5. 语义：当前控制流级词法作用域内不重名
// ---------------------------------------------------------------------------
TEST_CASE("VarSemantic.DuplicateInScope", "[var]")
{
    // 同块先后定义同名（let→let / let→const / const→let 一视同仁）
    CHECK_THROWS_WITH(compileSource("let x: Any = 1\nlet x: Any = 2\n"),
                      Catch::Matchers::ContainsSubstring("变量名在当前词法作用域中已定义：x"));
    CHECK_THROWS_WITH(compileSource("let x: Any = 1\nconst x: Any = 2\n"),
                      Catch::Matchers::ContainsSubstring("变量名在当前词法作用域中已定义：x"));
    CHECK_THROWS_WITH(compileSource("const x: Any = 1\nlet x: Any = 2\n"),
                      Catch::Matchers::ContainsSubstring("变量名在当前词法作用域中已定义：x"));
    // 不同名字不冲突
    CHECK_NOTHROW(compileSource("let x: Any = 1\nlet y: Any = 2\n"));
}

// ---------------------------------------------------------------------------
// 6. 语义：模块级 let / const 与 import 绑定**共用同一个模块 closure** → 重名报错
// ---------------------------------------------------------------------------
TEST_CASE("VarSemantic.ConflictsWithImportBinding", "[var]")
{
    // 模块级变量与 import 绑定同域（模块 closure），一条名字只能有一条 var_desc
    //（docs/grammar/var.md §2/§4）。两种源码顺序都必须查出来：
    //   (a) import 先 → 其 VarRegister 已登记 rootScope → let 查到
    CHECK_THROWS_WITH(compileSource("import builtin\nlet builtin: Any = 1\n"),
                      Catch::Matchers::ContainsSubstring("模块作用域变量名与已定义的名字冲突：builtin"));
    //   (b) let 先 → 它把名字登记进 rootScope → import 自己的查重抓到
    CHECK_THROWS_WITH(compileSource("let builtin: Any = 1\nimport builtin\n"),
                      Catch::Matchers::ContainsSubstring("import 名字与当前模块根 scope"));
    // 不同名照常共存，且 $IR 里两条语句都在
    const AST root = compileSource("import builtin\nlet mine: Any = 1\n");
    REQUIRE(varDefsOf(root).size() == 1);
}

// ---------------------------------------------------------------------------
// 6b. 非导出（下划线开头）变量同样分配，且不进 publics
// ---------------------------------------------------------------------------
TEST_CASE("VarSemantic.NonExportedStillRegistered", "[var]")
{
    auto ctx = makeTextContext("let _p: Any = 1\nconst _k: Int = 2\nlet pub: Any = 3\n");
    auto ast = ctx->parseTopLevel();
    REQUIRE(ast.has_value());
    ctx->semanticCheck(*ast);
    ctx->resolveImportBindings({});
    AST root = ctx->runTransforms(*ast);

    // 三个变量都落进 $IR（非导出 ≠ 不分配）
    REQUIRE(varDefsOf(root).size() == 3);
    // 非导出名不进模块根 scope 的公开名表；pub 按命名约定进入。
    bool hasPub = false;
    for (const auto &entry : ctx->publics)
    {
        CHECK(entry.name != u8"_p");
        CHECK(entry.name != u8"_k");
        if (entry.name == u8"pub")
        {
            hasPub = true;
            CHECK(entry.rule == RuleKey{BUILTIN_RULE_SET, u8"letStmt"});
        }
    }
    CHECK(hasPub);
    // 三者在模块根 scope 里都已登记（与 import 绑定同一张表）
    const auto &rootScope = ctx->importState.rootScope;
    REQUIRE(rootScope.size() == 3);
    CHECK(rootScope[0].name == u8"_p");
    CHECK_FALSE(rootScope[0].isConst);
    CHECK(rootScope[1].name == u8"_k");
    CHECK(rootScope[1].isConst); // const
    CHECK(rootScope[2].name == u8"pub");
}

// ---------------------------------------------------------------------------
// 7. transform：$IR/var_def 的结构与 subId
// ---------------------------------------------------------------------------
TEST_CASE("VarTransform.IrShape", "[var]")
{
    const AST root = compileSource("let a: Any = 1\nconst b: Int = 2\nlet c: Any\nlet d: Int\n");
    const std::vector<const AST *> defs = varDefsOf(root);
    REQUIRE(defs.size() == 4);

    // 0 = let，1 = const
    CHECK(defs[0]->subId == 0);
    CHECK(defs[1]->subId == 1);
    CHECK(defs[2]->subId == 0);
    CHECK(defs[3]->subId == 0);

    // 载荷子节点：[var_name] + [var_type]（**恒有**：约束必写） (+ [var_init])
    // 省略的部分不伪造空节点 —— 现在只有 `var_init` 可以省略。
    auto payloadRules = [](const AST &node) {
        std::vector<std::u8string> out;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(std::get<1>(std::get<AST>(sub).rule));
        return out;
    };
    CHECK(payloadRules(*defs[0]) == std::vector<std::u8string>{u8"var_name", u8"var_type", u8"var_init"});
    CHECK(payloadRules(*defs[1]) == std::vector<std::u8string>{u8"var_name", u8"var_type", u8"var_init"});
    CHECK(payloadRules(*defs[2]) == std::vector<std::u8string>{u8"var_name", u8"var_type"});
    CHECK(payloadRules(*defs[3]) == std::vector<std::u8string>{u8"var_name", u8"var_type"});

    // 名字 token
    CHECK(tokenText(*payloadOf(*defs[0], u8"var_name"), 0) == u8"a");
    CHECK(tokenText(*payloadOf(*defs[1], u8"var_name"), 0) == u8"b");
    CHECK(tokenText(*payloadOf(*defs[2], u8"var_name"), 0) == u8"c");
    CHECK(tokenText(*payloadOf(*defs[3], u8"var_name"), 0) == u8"d");

    // 位置：来自语句节点（第一行起）
    CHECK(defs[0]->position.row == 1);
    CHECK(defs[1]->position.row == 2);
    CHECK(defs[2]->position.row == 3);
    CHECK(defs[3]->position.row == 4);
}

// ---------------------------------------------------------------------------
// 8. 运行期：biu_var_def 写三槽，biu_frame_var_value 按槽读回
// ---------------------------------------------------------------------------
TEST_CASE("VarRuntime.DefAndRead", "[var]")
{
    VarRuntimeFixture f;
    // 原语收的是**求值栈相对槽号**（ops_frame_slot 内部再加 BIU_FRAME_VAR_BASE）——
    // 与生成代码的 frameVarBase + n 同一坐标系
    const size_t slot = 0;

    biu_ptr value = f.builtinVar("Int");
    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, slot, (biu_ptr)makeBytes(f.state, "x"),
                        f.builtinVar("Any"), value, /*isConst=*/false));
    CHECK(f.ctx.exception == nullptr);

    // 帧槽内是 var_desc：恒 3 槽（名 / 类型约束 / 值）
    biu_tuple *vd = (biu_tuple *)f.frame->value[BIU_FRAME_VAR_BASE + slot];
    REQUIRE(vd != nullptr);
    REQUIRE(vd->head.type == GC_TYPE_TUPLE);
    REQUIRE(vd->size == BIU_VAR_SIZE);
    CHECK(bytesEqCStr(vd->value[BIU_VAR_NAME_FIELD], "x"));
    CHECK(vd->value[BIU_VAR_TYPE_FIELD] == f.builtinVar("Any"));
    // 非 const → 值槽 tag 为 COMMON（裸指针）
    CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_COMMON);

    // 读回
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, slot) == value);
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// 9. 运行期：const 的值槽带 FIELD_TAG_CONST（biu_set 因此拒绝覆盖）
// ---------------------------------------------------------------------------
TEST_CASE("VarRuntime.ConstIsReadOnly", "[var]")
{
    VarRuntimeFixture f;
    const size_t slot = 1;
    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, slot, (biu_ptr)makeBytes(f.state, "k"),
                        f.builtinVar("Any"), f.builtinVar("Int"), /*isConst=*/true));
    biu_tuple *vd = (biu_tuple *)f.frame->value[BIU_FRAME_VAR_BASE + slot];
    REQUIRE(vd != nullptr);
    CHECK(biu_field_get_tag(vd->value[BIU_VAR_VALUE_FIELD]) == FIELD_TAG_CONST);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, slot) == f.builtinVar("Int"));
}

// ---------------------------------------------------------------------------
// 10. 运行期：类型约束真的生效；**NULL 类型槽 = builtin.None，不是 Any**
// ---------------------------------------------------------------------------
TEST_CASE("VarRuntime.TypeConstraint", "[var]")
{
    VarRuntimeFixture f;
    biu_ptr intType = f.builtinVar("Int");
    biu_ptr someValue = f.builtinVar("Int"); // 任意非 NULL 值对象
    REQUIRE(intType != nullptr);
    REQUIRE(someValue != nullptr);
    const size_t slot = 2;

    // (a) 显式 Any → 恒真
    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, slot, (biu_ptr)makeBytes(f.state, "a"),
                        f.builtinVar("Any"), someValue, false));
    CHECK(f.ctx.exception == nullptr);

    // (b) 值 = NULL（None）对任意类型恒真 → `let x: Int`（无初始化）合法
    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, slot, (biu_ptr)makeBytes(f.state, "b"),
                        intType, nullptr, false));
    CHECK(f.ctx.exception == nullptr);
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, slot) == nullptr);

    // (c) 类型槽 NULL（= builtin.None 约束）+ 值非 NULL → 拒绝。这条用例正是
    //     「运行期没有 type == NULL → Any 特判」的反向守护。
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_var_def(&f.ctx, (biu_ptr)f.frame, slot, (biu_ptr)makeBytes(f.state, "c"),
                            nullptr, someValue, false));
    CHECK(f.ctx.exception != nullptr);

    // (d) 类型槽 NULL + 值 NULL → 通过（None 约束只接受 None）
    f.ctx.exception = nullptr;
    REQUIRE(biu_var_def(&f.ctx, (biu_ptr)f.frame, slot, (biu_ptr)makeBytes(f.state, "d"),
                        nullptr, nullptr, false));
    CHECK(f.ctx.exception == nullptr);
}

// ---------------------------------------------------------------------------
// 11. 运行期：非法入参（槽越界 / 名不是 bytes / 帧非法 / 槽内非 var_desc）
// ---------------------------------------------------------------------------
TEST_CASE("VarRuntime.InvalidArguments", "[var]")
{
    VarRuntimeFixture f;
    biu_bytes *name = makeBytes(f.state, "x");

    // 槽越界（帧容量 16 → 可用相对槽 0..12；index = BIU_FRAME_VAR_BASE + slot 须 < 16）
    CHECK_FALSE(biu_var_def(&f.ctx, (biu_ptr)f.frame, 13, (biu_ptr)name, nullptr, nullptr, false));
    CHECK(f.ctx.exception != nullptr);

    // 名字不是 biu_bytes
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_var_def(&f.ctx, (biu_ptr)f.frame, 0, nullptr, nullptr, nullptr, false));
    CHECK(f.ctx.exception != nullptr);
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_var_def(&f.ctx, (biu_ptr)f.frame, 0, (biu_ptr)f.builtinVar("Int"),
                            nullptr, nullptr, false));
    CHECK(f.ctx.exception != nullptr);

    // 帧非法（非 tuple）
    f.ctx.exception = nullptr;
    CHECK_FALSE(biu_var_def(&f.ctx, (biu_ptr)f.builtinVar("Int"), 0, (biu_ptr)name,
                            nullptr, nullptr, false));
    CHECK(f.ctx.exception != nullptr);

    // 读：槽未填充 / 槽内不是 var_desc / 越界
    f.ctx.exception = nullptr;
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 5) == nullptr);
    CHECK(f.ctx.exception != nullptr);

    f.ctx.exception = nullptr;
    f.frame->value[BIU_FRAME_VAR_BASE + 5] = (biu_ptr)createGCTuple(f.state, true, 2); // 非 3 槽
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 5) == nullptr);
    CHECK(f.ctx.exception != nullptr);
    f.frame->value[BIU_FRAME_VAR_BASE + 5] = nullptr;

    f.ctx.exception = nullptr;
    CHECK(biu_frame_var_value(&f.ctx, (biu_ptr)f.frame, 13) == nullptr);
    CHECK(f.ctx.exception != nullptr);
}

// ---------------------------------------------------------------------------
// VarInit.RefComponent：初始化槽 = `refExp / commonExp`（var.md §1、ref.md §7）
// ---------------------------------------------------------------------------
TEST_CASE("VarInit.RefComponent", "[var][ref]")
{
    // ref 形式：$IR/var_init 的载荷是 Ref 组件节点（subId = CommonExpId::Ref）
    {
        const AST root = compileSource("let r: Any = ref(getter, setter)\n");
        const auto defs = varDefsOf(root);
        REQUIRE(defs.size() == 1);
        const AST *init = payloadOf(*defs[0], u8"var_init");
        REQUIRE(init != nullptr);
        REQUIRE(init->subNodes.size() == 1);
        REQUIRE(std::holds_alternative<AST>(init->subNodes[0]));
        const AST &expr = std::get<AST>(init->subNodes[0]);
        CHECK(std::get<1>(expr.rule) == u8"expression-stmt");
        CHECK(expr.subId == static_cast<size_t>(CommonExpId::Ref));
        CHECK(expr.subNodes.size() == 2); // getter + setter（标点已剥离）
    }

    // 回退分支：普通表达式仍是 Int 原子（refExp 只占据 `ref(` 起首的位置）
    {
        const AST root = compileSource("let n: Any = 42\n");
        const auto defs = varDefsOf(root);
        REQUIRE(defs.size() == 1);
        const AST *init = payloadOf(*defs[0], u8"var_init");
        REQUIRE(init != nullptr);
        REQUIRE(std::holds_alternative<AST>(init->subNodes[0]));
        const AST &expr = std::get<AST>(init->subNodes[0]);
        CHECK(expr.subId == static_cast<size_t>(CommonExpId::Int));
    }

    // const 的初始化同样接受 refExp（const 要求必须有初始化）
    {
        const AST root = compileSource("const c: Any = ref(r)\n");
        const auto defs = varDefsOf(root);
        REQUIRE(defs.size() == 1);
        const AST *init = payloadOf(*defs[0], u8"var_init");
        REQUIRE(init != nullptr);
        REQUIRE(std::holds_alternative<AST>(init->subNodes[0]));
        const AST &expr = std::get<AST>(init->subNodes[0]);
        CHECK(expr.subId == static_cast<size_t>(CommonExpId::Ref));
        CHECK(expr.subNodes.size() == 1); // 只有 getter
    }
}
