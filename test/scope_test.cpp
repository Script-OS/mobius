// 编译期词法作用域解析（src/biuc/scope.hpp）单元测试。
//
// oracle：docs/grammar/exp.md §9.8「词法作用域与变量位置分配」——
//   查找顺序固定为 当前帧 → 当前 closure → 逐层父 closure → builtin 导出变量 → 失败；
//   位置类别 + 下标即运行期访问坐标（ops.h §7：biu_frame_read / biu_closure_var_at /
//   biu_builtin_var_at），运行期不再做任何名字查找。
//
// 本节只测编译期数据与纯函数，不涉及 MLIR / runtime。

#include <cstddef>
#include <optional>
#include <string>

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
    REQUIRE(scope.bindClosureVar(u8("known"), 0));
    scope.bindFrameVar(u8("local"), 1);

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
