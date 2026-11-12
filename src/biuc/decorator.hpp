#ifndef BIUC_DECORATOR_HPP
#define BIUC_DECORATOR_HPP

// 装饰器语句（docs/grammar/decorator.md）与 `$IR/decorated` 的形状。
//
// 产生式（macro stmt 表示法，见 docs/grammar/decorator.md §1 与 macro.md §2）：
//   macro stmt decoratorStmt None Symbol("@") + commonExp
//
// 四点语义（decorator.md §1/§3）：
//   ① 装饰器与它装饰的**定义**（`def` / `enum` / `interface`）同属 category 1 的
//      **一个分组**：装饰器在前、定义在后。属性
//      `{category=1, head=true, next=true, tail=false, tailable=false}` 恰好表达这条约束 ——
//      `tailable=false` 表示「装饰器后面必须还有语句」，定义自带的 `tail=true` 表示
//      「定义是分组的最后一条」，两者都由 BlockCategory 的通用校验完成，
//      本文件与 block_category.hpp 都不需要额外的顺序检查代码。
//   ② 可叠加多层，**求值顺序为源码顺序（外 → 内），应用顺序为自下而上**（与 Python 一致）：
//        @outer(a)
//        @inner
//        def foo(): …
//      ⇒  foo = outer(a)(inner(<foo 的定义对象>))
//   ③ 装饰器的生效方式：以**定义构造出的对象**为唯一实参调用装饰器函数，**返回值**即装饰后
//      的对象（绑定到定义名，仍为 const）。
//   ④ `@` 已是合法符号 token（constants.cpp 的 SymbolRE 字符类含 `@`）—— 词法层零改动；
//      也不新增关键字。
//
// `$IR` 形状（decorator.md §2）：分组出口（compile.hpp 的 category 1 分支）把
// 「N 个装饰器 + 1 个定义」组装成
//
//   $IR/decorated
//   ├─ $IR/decorator { <commonExp AST> } × N   ← 源码顺序（外 → 内），载荷 no-op
//   └─ $IR/def | $IR/enum | $IR/interface      ← 唯一被装饰的定义
//
// 三阶段回调（docs/compile.md §5）：
//   * SemanticCheck  —— 结构校验（`@` token + 一个表达式）。
//   * VarRegister    —— **不设置**：装饰器不引入新名字（定义名由定义自身的规则登记）。
//   * SyntaxConvert  —— 就地转换为 $IR/decorator（载荷：1 个表达式子节点）。
//
// 装配入口 initDecoratorStmt 在 CompileContext::CompileContext 中于 initInterfaceStmt
// **之后**调用：BlockRule::parse 按子规则**逆序**匹配，故装饰器最先被尝试。首 token 是
// 符号 `@`，不是任何表达式/语句的起始 token，与既有规则无歧义。
// test/grammar_test_util.hpp 的 makeStandardBlock 同步调用（装配双点纪律）。

#include "exp.hpp"     // normalizeCommonExpVarLike（VarLike 节点规整）
#include "parser.hpp"
#include "transform.hpp"

#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace biuc
{
    struct CompileContext; // 完整定义见 compile.hpp

    // ---- 结构提取 ----

    // 一条装饰器语句的解析结果。
    struct DecoratorStmtInfo
    {
        const AST *expr = nullptr; // 装饰器表达式（commonExp）
    };

    // 语句节点 → 唯一子节点（StmtRule 把 rootNode 的解析结果放进 subNodes[0]）
    inline const AST *decoratorSeqOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 形状：[SeqNode{ '@' symbol token, 装饰器表达式 }]，两个子节点顺序不可换。
    inline std::optional<DecoratorStmtInfo> decoratorStmtInfo(const AST &stmt)
    {
        const AST *seq = decoratorSeqOf(stmt);
        if (seq == nullptr || seq->subNodes.size() != 2)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(seq->subNodes[0]))
            return std::nullopt;
        const TokenStream::Token &at = std::get<TokenStream::Token>(seq->subNodes[0]);
        if (at.type != Tokenizer::TokenType::Symbol || at.data != u8"@")
            return std::nullopt;
        if (!std::holds_alternative<AST>(seq->subNodes[1]))
            return std::nullopt;

        DecoratorStmtInfo info;
        info.expr = &std::get<AST>(seq->subNodes[1]);
        return info;
    }

    // ---- $IR 访问器（compile.hpp / mlir_gen.hpp / mlir_exp.hpp 共用）----

    inline bool irIsDecoratorNode(const AST &node)
    {
        return std::get<0>(node.rule) == IR_RULE_SET && std::get<1>(node.rule) == u8"decorator";
    }

    inline bool irIsDecoratedNode(const AST &node)
    {
        return std::get<0>(node.rule) == IR_RULE_SET && std::get<1>(node.rule) == u8"decorated";
    }

    // $IR/decorated → 全部 $IR/decorator 子节点（源码顺序：外 → 内）
    inline std::vector<const AST *> irDecoratorsOf(const AST &decorated)
    {
        std::vector<const AST *> out;
        for (const auto &sub : decorated.subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                const AST &part = std::get<AST>(sub);
                if (irIsDecoratorNode(part))
                    out.push_back(&part);
            }
        return out;
    }

    // $IR/decorated → 唯一被装饰的定义节点（$IR/def | $IR/enum | $IR/interface）；缺 → nullptr
    inline const AST *irDecoratedDefinitionOf(const AST &decorated)
    {
        for (const auto &sub : decorated.subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                const AST &part = std::get<AST>(sub);
                if (!irIsDecoratorNode(part))
                    return &part;
            }
        return nullptr;
    }

    // $IR/decorator → 装饰器表达式（载荷的 subNodes[0]）
    inline const AST *irDecoratorExpressionOf(const AST &decorator)
    {
        for (const auto &sub : decorator.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // ---- 分组出口：N 个装饰器 + 恰一条定义 → $IR/decorated（decorator.md §2）----
    //
    // 调用点在 compile.hpp 的 commonBlock SyntaxConvert（category 1 分支）。到这一步，
    // 子节点已经各自降级完毕：装饰器 → `$IR/decorator`（decoratorStmt 的 SyntaxConvert 注册
    // 更晚 → 应用更早），定义 → `$IR/def` / `$IR/enum` / `$IR/interface`。
    inline AST irMakeDecoratedFromGroup(const AST &group)
    {
        std::vector<const AST *> decorators;
        const AST *definition = nullptr;

        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (irIsDecoratorNode(part))
            {
                // 定义之后不允许再出现装饰器（正常已被 tail / tailable 拦下，这里防御）
                if (definition != nullptr)
                    throw error(*part.filename, part.position,
                                "装饰器必须写在被装饰的定义之前"
                                "（docs/grammar/decorator.md §1）");
                decorators.push_back(&part);
                continue;
            }
            if (definition != nullptr)
                throw error(*part.filename, part.position,
                            "分组 block（category = 1）只能含一条定义（def / enum / interface）"
                            "（docs/grammar/decorator.md §1）");
            definition = &part;
        }

        if (definition == nullptr)
            throw error(*group.filename, group.position,
                        "分组 block（category = 1）缺少 def / enum / interface 语句"
                        "（docs/grammar/decorator.md §1）");
        if (decorators.empty())
            throw error(*group.filename, group.position,
                        "generateIR：$IR/decorated 至少需要一个装饰器");

        AST out;
        out.rule = RuleKey{std::u8string(IR_RULE_SET), u8"decorated"};
        out.subId = 0;
        out.filename = group.filename;
        out.position = group.position;
        for (const AST *dec : decorators)
        {
            AST copy = *dec;
            copy.parent = nullptr; // 父链由后续 linkParents 重建
            out.subNodes.push_back(std::move(copy));
        }
        AST body = *definition;
        body.parent = nullptr;
        out.subNodes.push_back(std::move(body));
        return out;
    }

    // ---- 装配入口（compile.hpp ctor 与 test/grammar_test_util.hpp 双点同步）----

    inline void initDecoratorStmt(BlockRule::Ptr &commonBlock,
                                  const Expression::Ptr &commonExp,
                                  std::shared_ptr<std::set<std::u8string>> &keywords,
                                  std::vector<TransformRule> &transforms)
    {
        (void)keywords; // 不新增关键字：`@` 是符号 token

        // macro stmt decoratorStmt None Symbol("@") + commonExp
        // subBlock = nullptr（第二栏 None）→ 装饰器必须独占一行。
        auto decoratorStmt = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"decoratorStmt"},
            1, // category = 1：与 def / enum / interface 同组
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"@"},
                commonExp,
            }},
            nullptr);
        // tail = false：装饰器不封口（后面还有定义）；
        // tailable = false：装饰器**不能**作为分组/子块的最后一条 —— 「后面必须有定义」。
        decoratorStmt->attr = StmtAttr{
            /*category=*/1, /*head=*/true, /*next=*/true, /*tail=*/false, /*tailable=*/false};
        commonBlock->subRules.push_back(decoratorStmt);

        // ---- SemanticCheck：结构校验 ----
        auto decoratorSemanticCheck = [](CompileContext &, AST &node) {
            if (!decoratorStmtInfo(node).has_value())
                throw error(*node.filename, node.position, "装饰器语句结构非法");
        };

        // ---- SyntaxConvert：就地转换为 $IR/decorator（返回 1 个节点 → 原位置替换）----
        auto decoratorSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = decoratorStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "装饰器语句结构非法");

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"decorator"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;

            AST copy = *info->expr;
            copy.parent = nullptr; // 父链由后续 linkParents 重建
            normalizeCommonExpVarLike(copy);
            ir.subNodes.push_back(std::move(copy));
            return {std::move(ir)};
        };

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"decoratorStmt"},
            decoratorSemanticCheck,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            decoratorSyntaxConvert});
    }
} // namespace biuc

#endif // BIUC_DECORATOR_HPP
