// transform 规则表组件（③，docs/compile.md §2 组件③ / §5）：按 RuleKey 索引、
// 五阶段可扩展回调的 transform 规则类型与规则集常量。
//
// 本头文件供 compile.hpp（编译上下文持有 transforms 表并驱动 runTransforms）与
// macro.hpp（initMacrosStmt 注册内置 macro 语句的语义检查规则）共用——macro.hpp
// 不能包含 compile.hpp（compile.hpp 包含 macro.hpp，循环依赖），故独立成头。
//
// CompileContext 仅需前置声明：TransformRule 的回调签名按引用使用它，
// 无需完整定义（完整定义见 compile.hpp）。

#ifndef BIUC_TRANSFORM_HPP
#define BIUC_TRANSFORM_HPP

#include "parser.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

namespace biuc
{
    struct CompileContext;

    // 最底层语法层规则集：完全由该规则集构成的 AST 树可直接转换为 MLIR
    //（docs/compile.md §1 流程⑤ / §3）。
    inline constexpr std::u8string_view IR_RULE_SET = u8"$IR";

    // 内置规则集：C++ 硬编码注册的语法条目归属该规则集（docs/compile.md §3）。
    inline constexpr std::u8string_view BUILTIN_RULE_SET = u8"builtin";

    // transform 五阶段（docs/compile.md §5）：一个语法条目可为各阶段指定不同行为。
    enum class TransformStage : std::uint8_t
    {
        SemanticCheck, // 语义检查（如 await 是否在 async 上下文中）
        BlockCategory, // block/category 转换（如 if-elif-else 打包为子语法块）
        VarRegister,   // 变量名注册（名称汇总，供统计、引用、分配索引）
        VarAnalysis,   // 变量分析（定义前使用、闭包需求等）
        SyntaxConvert, // 语法转换（当前规则集 AST → 其他规则集 AST，按注册逆序直至 $IR）
    };

    // 一条 transform 规则（docs/compile.md §5）：按 RuleKey 索引，
    // 五个阶段各有一个可选回调（未设置则跳过该阶段）。
    struct TransformRule
    {
        RuleKey rule;
        std::optional<std::function<void(CompileContext &, AST &)>> semanticCheck;
        std::optional<std::function<void(CompileContext &, AST &)>> blockCategory;
        std::optional<std::function<void(CompileContext &, AST &)>> varRegister;
        std::optional<std::function<void(CompileContext &, AST &)>> varAnalysis;
        std::optional<std::function<std::vector<AST>(CompileContext &, AST &)>> syntaxConvert;
    };
} // namespace biuc

#endif // BIUC_TRANSFORM_HPP
