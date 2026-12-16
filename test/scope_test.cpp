// 编译期词法作用域解析（src/biuc/scope.hpp）单元测试。
//
// oracle：docs/grammar/exp.md §9.8「词法作用域与变量位置分配」+ docs/grammar/var.md §4——
//   查找顺序固定为 当前帧（块作用域栈由内向外）→ 当前 closure → 逐层父 closure →
//   builtin 导出变量 → 失败；
//   位置类别 + 下标即运行期访问坐标（ops.h §7：biu_frame_var_value / biu_closure_var_at /
//   biu_builtin_var_at），运行期不再做任何名字查找。
//
// 两层作用域的区别（var.md §4）：
//   * 函数级（closure 层）——运行期有实体；
//   * 控制流级（block 层）——**仅编译期存在**，可嵌套（内可见外、外不可见内），其变量
//     统一由函数级帧承载，因此槽号是**函数级**序数而不是每块重新编号。
//
// 本节只测编译期数据与纯函数，不涉及 MLIR / runtime。

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "catch2/catch_test_macros.hpp"

#include "../src/biuc/scope.hpp" // LexicalScope（编译期词法作用域解析）

using namespace biuc;

namespace
{
    std::u8string u8(const char *text)
    {
        return std::u8string(reinterpret_cast<const char8_t *>(text));
    }

    // 断言辅助：解析结果的位置类别 / 下标 / 层数
    void checkPlace(const LexicalScope &scope, const char *name, VarPlace place, size_t index, size_t depth)
    {
        const std::optional<VarBinding> binding = scope.resolve(u8(name));
        REQUIRE(binding.has_value());
        CHECK(binding->place == place);
        CHECK(binding->index == index);
        CHECK(binding->depth == depth);
    }
} // namespace

// ---------------------------------------------------------------------------
// 1. 帧优先于 closure（局部变量遮蔽同名作用域变量）
// ---------------------------------------------------------------------------
TEST_CASE("Scope.FrameBeatsClosure", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();          // 模块作用域
    scope.pushBlockScope();            // 函数体（控制流级作用域）
    REQUIRE(scope.bindClosureVar(u8("x"), 3));
    REQUIRE(scope.bindFrameVar(u8("x"), 7)); // 同名局部变量

    // 帧内命中 → Frame（closure 里的同名项被遮蔽）
    checkPlace(scope, "x", VarPlace::Frame, 7, 0);
    CHECK(scope.frameVarCount() == 1);
}

// ---------------------------------------------------------------------------
// 2. closure 链：由内向外，深度即层数
// ---------------------------------------------------------------------------
TEST_CASE("Scope.ClosureChainOrder", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope(); // 外层（模块作用域）
    scope.pushClosureScope(); // 内层（后 push 的更内层）

    REQUIRE(scope.bindClosureVar(u8("inner"), 0)); // 绑定到最内层
    CHECK(scope.closureDepth() == 2);
    checkPlace(scope, "inner", VarPlace::Closure, 0, 0); // 最内层 → depth 0

    // 再 push 一层（更内层），原 inner 变成 depth 1
    scope.pushClosureScope();
    checkPlace(scope, "inner", VarPlace::Closure, 0, 1);
    CHECK(scope.closureVarCount() == 0); // 新的最内层尚未绑定任何变量
    CHECK(scope.closureDepth() == 3);
}

// ---------------------------------------------------------------------------
// 3. builtin 兜底：16 个导出变量按 biu_builtin_var_index 解析
// ---------------------------------------------------------------------------
TEST_CASE("Scope.BuiltinFallback", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    REQUIRE(scope.bindClosureVar(u8("mine"), 0));

    // 未在帧 / closure 绑定的名字 → Builtin，下标即 biu_builtin_var_index
    checkPlace(scope, "Int", VarPlace::Builtin, BIU_BUILTIN_INT, 0);
    checkPlace(scope, "True", VarPlace::Builtin, BIU_BUILTIN_TRUE, 0);
    checkPlace(scope, "False", VarPlace::Builtin, BIU_BUILTIN_FALSE, 0);
    checkPlace(scope, "Operator", VarPlace::Builtin, BIU_BUILTIN_OPERATOR, 0);
    checkPlace(scope, "None", VarPlace::Builtin, BIU_BUILTIN_NONE, 0);
    checkPlace(scope, "Module", VarPlace::Builtin, BIU_BUILTIN_MODULE, 0);

    // 名字表与枚举一致（builtin_var_enum.h 是唯一定义）
    CHECK(LexicalScope::builtinIndex(u8("Any")) == (size_t)BIU_BUILTIN_ANY);
    CHECK(LexicalScope::builtinIndex(u8("TypeVar")) == (size_t)BIU_BUILTIN_TYPE_VAR);
    CHECK_FALSE(LexicalScope::builtinIndex(u8("Union")).has_value()); // 非 16 个导出变量之一
}

// ---------------------------------------------------------------------------
// 4. 作用域变量遮蔽 builtin 同名变量（编译器默认可见 ≠ 不可遮蔽）
// ---------------------------------------------------------------------------
TEST_CASE("Scope.ShadowBuiltin", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    REQUIRE(scope.bindClosureVar(u8("Int"), 5));

    checkPlace(scope, "Int", VarPlace::Closure, 5, 0); // 遮蔽 builtin.Int
    checkPlace(scope, "Bool", VarPlace::Builtin, BIU_BUILTIN_BOOL, 0);
}

// ---------------------------------------------------------------------------
// 5. 完全未定义 → 解析失败（调用方报编译错误，docs/grammar/exp.md §9.8）
// ---------------------------------------------------------------------------
TEST_CASE("Scope.Unknown", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    scope.pushBlockScope();
    REQUIRE(scope.bindClosureVar(u8("known"), 0));
    REQUIRE(scope.bindFrameVar(u8("local"), 1));

    CHECK_FALSE(scope.resolve(u8("missing")).has_value());
    CHECK_FALSE(scope.resolve(u8("")).has_value());

    // 未 pushClosureScope 的空作用域表：builtin 兜底仍成立、其余失败、不崩
    LexicalScope empty;
    checkPlace(empty, "Int", VarPlace::Builtin, BIU_BUILTIN_INT, 0);
    CHECK_FALSE(empty.resolve(u8("missing")).has_value());
    CHECK(empty.closureVarCount() == 0);
    CHECK(empty.frameVarCount() == 0);
}

// ---------------------------------------------------------------------------
// 6. needsClosure：本函数作用域是否有 closure 变量（入口按需创建 closure 的判据）
// ---------------------------------------------------------------------------
TEST_CASE("Scope.NeedsClosure", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    CHECK_FALSE(scope.needsClosure()); // 默认 false：不生成 biu_frame_open_closure

    scope.setNeedsClosure(true);
    CHECK(scope.needsClosure());

    // 帧局部变量不影响 needsClosure（它在帧里，不需要 closure）
    scope.pushBlockScope();
    REQUIRE(scope.bindFrameVar(u8("local"), 0));
    CHECK(scope.needsClosure());
}

// ---------------------------------------------------------------------------
// 7. 同层不重名：bind 返回 false（编译器保证函数级词法作用域内不重名）
// ---------------------------------------------------------------------------
TEST_CASE("Scope.RebindSameLevel", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    scope.pushBlockScope();
    CHECK(scope.bindClosureVar(u8("x"), 0));
    CHECK_FALSE(scope.bindClosureVar(u8("x"), 1)); // 同层重名 → 拒绝
    checkPlace(scope, "x", VarPlace::Closure, 0, 0); // 保留首次绑定

    CHECK(scope.bindFrameVar(u8("y"), 0));
    CHECK_FALSE(scope.bindFrameVar(u8("y"), 2));

    // 不同层可以同名（内层遮蔽外层），解析到内层
    scope.pushClosureScope();
    CHECK(scope.bindClosureVar(u8("x"), 9));
    checkPlace(scope, "x", VarPlace::Closure, 9, 0);
}

// ---------------------------------------------------------------------------
// 8. 控制流级作用域栈：push / pop 与嵌套深度
// ---------------------------------------------------------------------------
TEST_CASE("Scope.BlockScopeStack", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    CHECK(scope.blockDepth() == 0);
    CHECK_FALSE(scope.bindFrameVar(u8("x"), 0)); // 必须先 pushBlockScope

    scope.pushBlockScope(); // 函数体
    CHECK(scope.blockDepth() == 1);
    REQUIRE(scope.bindFrameVar(u8("x"), 0));

    scope.pushBlockScope(); // 嵌套 block
    CHECK(scope.blockDepth() == 2);
    REQUIRE(scope.bindFrameVar(u8("y"), 1));

    scope.popBlockScope();
    CHECK(scope.blockDepth() == 1);
    CHECK(scope.frameVarCount() == 1); // 内层变量随块消失
}

// ---------------------------------------------------------------------------
// 9. 内层遮蔽外层：同一控制流级作用域链上同名只解析到最内层
// ---------------------------------------------------------------------------
TEST_CASE("Scope.BlockScopeShadowing", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    scope.pushBlockScope();
    REQUIRE(scope.bindFrameVar(u8("x"), 0));

    scope.pushBlockScope();
    REQUIRE(scope.bindFrameVar(u8("x"), 3)); // 内层同名，占用**不同**帧槽
    checkPlace(scope, "x", VarPlace::Frame, 3, 0);
    CHECK(scope.frameVarCount() == 2); // 函数级槽位不复用

    scope.popBlockScope();
    checkPlace(scope, "x", VarPlace::Frame, 0, 0); // 回到外层绑定
}

// ---------------------------------------------------------------------------
// 10. 外层不可见内层：pop 之后内层名字不再可解析
// ---------------------------------------------------------------------------
TEST_CASE("Scope.BlockScopeOuterInvisible", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    scope.pushBlockScope();

    scope.pushBlockScope();
    REQUIRE(scope.bindFrameVar(u8("inner"), 5));
    checkPlace(scope, "inner", VarPlace::Frame, 5, 0);

    scope.popBlockScope();
    CHECK_FALSE(scope.resolve(u8("inner")).has_value()); // 外层看不到内层变量
    // 内层也未落进 closure 链 / builtin 兜底
    CHECK(LexicalScope::builtinIndex(u8("inner")) == std::nullopt);
}

// ---------------------------------------------------------------------------
// 11. 同块重名拒绝、不同块同名允许（内层遮蔽，C++ if-block 语义）
// ---------------------------------------------------------------------------
TEST_CASE("Scope.BlockScopeRebind", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    scope.pushBlockScope();
    CHECK(scope.bindFrameVar(u8("x"), 0));
    CHECK_FALSE(scope.bindFrameVar(u8("x"), 1)); // 同块重名 → 拒绝
    checkPlace(scope, "x", VarPlace::Frame, 0, 0);

    scope.pushBlockScope();
    CHECK(scope.bindFrameVar(u8("x"), 2)); // 嵌套块内同名 → 允许
    checkPlace(scope, "x", VarPlace::Frame, 2, 0);
}

// ---------------------------------------------------------------------------
// 12. closureVarIndexOf：只查最内层 closure 层（模块级 let / const 的槽号来源）
//
// generateIR 的预扫描（irBindModuleScope）把模块级名字按源码顺序绑定到模块 closure，
// irGenerateVarDef 生成时用本函数查回槽号。它**只**看 closure，不经帧层与 builtin
// 兜底——避免把「函数局部变量」或 builtin 导出误当成模块 closure 槽。
// ---------------------------------------------------------------------------
TEST_CASE("Scope.ClosureVarIndexOf", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    scope.bindClosureVar(u8("a"), 0);
    scope.bindClosureVar(u8("builtin"), 1);
    scope.pushBlockScope();
    REQUIRE(scope.bindFrameVar(u8("local"), 0));

    // 命中：闭包槽号原样返回，与 block 层 / 生成顺序无关
    CHECK(scope.closureVarIndexOf(u8("a")) == 0);
    CHECK(scope.closureVarIndexOf(u8("builtin")) == 1);

    // 未命中：帧变量与 builtin 导出都**不**在 closure 层（后者靠 builtinIndex 兜底，
    // 但不在 closure 里）
    CHECK_FALSE(scope.closureVarIndexOf(u8("local")).has_value());
    CHECK_FALSE(scope.closureVarIndexOf(u8("Int")).has_value());
    CHECK_FALSE(scope.closureVarIndexOf(u8("absent")).has_value());

    // 无 closure 层（构造后未 push）→ 恒 nullopt，不崩
    LexicalScope empty;
    CHECK_FALSE(empty.closureVarIndexOf(u8("a")).has_value());
}

// ---------------------------------------------------------------------------
// 13. semantic highlighting 元数据：绑定类别 / builtin 默认库，随 parent 层保留；
//     内层遮蔽时同时遮蔽 category，closure 层可跨函数保留声明类别。
// ---------------------------------------------------------------------------
TEST_CASE("Scope.HighlightBindingMetadata", "[Scope]")
{
    LexicalScope scope;
    scope.pushClosureScope();
    scope.pushBlockScope();
    REQUIRE(scope.bindFrameVar(u8("v"), 0, false, HighlightTokenKind::Variable));
    REQUIRE(scope.bindFrameVar(u8("p"), 1, false, HighlightTokenKind::Parameter));
    REQUIRE(scope.bindFrameVar(u8("f"), 2, true, HighlightTokenKind::Function));
    REQUIRE(scope.bindFrameVar(u8("C"), 3, true, HighlightTokenKind::Class));
    REQUIRE(scope.bindFrameVar(u8("E"), 4, true, HighlightTokenKind::Enum));
    REQUIRE(scope.bindFrameVar(u8("I"), 5, true, HighlightTokenKind::Interface));

    for (auto [name, kind] : std::vector<std::pair<const char *, HighlightTokenKind>>{
             {"v", HighlightTokenKind::Variable},
             {"p", HighlightTokenKind::Parameter},
             {"f", HighlightTokenKind::Function},
             {"C", HighlightTokenKind::Class},
             {"E", HighlightTokenKind::Enum},
             {"I", HighlightTokenKind::Interface}})
    {
        const auto binding = scope.resolve(u8(name));
        REQUIRE(binding.has_value());
        CHECK(binding->kind == kind);
        CHECK_FALSE(binding->defaultLibrary);
    }

    // 内层同名变量遮蔽类别与元数据；pop 后外层恢复。
    scope.pushBlockScope();
    REQUIRE(scope.bindFrameVar(u8("v"), 8, true, HighlightTokenKind::Property));
    CHECK(scope.resolve(u8("v"))->kind == HighlightTokenKind::Property);
    CHECK(scope.resolve(u8("v"))->isConst);
    scope.popBlockScope();
    CHECK(scope.resolve(u8("v"))->kind == HighlightTokenKind::Variable);

    // closure 层带类别；内层 closure 同名遮蔽后仍能按 depth 命中并保留元数据。
    scope.bindClosureVar(u8("ns"), 10, true, HighlightTokenKind::Namespace);
    scope.pushClosureScope();
    scope.bindClosureVar(u8("fn"), 11, true, HighlightTokenKind::Function);
    CHECK(scope.resolve(u8("ns"))->kind == HighlightTokenKind::Namespace);
    CHECK(scope.resolve(u8("ns"))->depth == 1);
    CHECK(scope.resolve(u8("fn"))->kind == HighlightTokenKind::Function);
    CHECK(scope.resolve(u8("fn"))->depth == 0);

    // builtin 兜底：类别来自 builtin 表，并带 defaultLibrary 元数据。
    const auto builtinInt = scope.resolve(u8("Int"));
    REQUIRE(builtinInt.has_value());
    CHECK(builtinInt->place == VarPlace::Builtin);
    CHECK(builtinInt->kind == HighlightTokenKind::Class);
    CHECK(builtinInt->defaultLibrary);
    CHECK(builtinInt->isConst);

    const auto builtinTrue = scope.resolve(u8("True"));
    REQUIRE(builtinTrue.has_value());
    CHECK(builtinTrue->kind == HighlightTokenKind::EnumMember);
    CHECK(builtinTrue->defaultLibrary);

    const auto builtinOp = scope.resolve(u8("op"));
    REQUIRE(builtinOp.has_value());
    CHECK(builtinOp->kind == HighlightTokenKind::Function);
    CHECK(builtinOp->defaultLibrary);
}
