#ifndef BIUC_RETURN_HPP
#define BIUC_RETURN_HPP

// 返回语句（docs/grammar/return.md）：从**当前用户函数**返回，可带一个返回值。
//
// 产生式（macro stmt 表示法，见 docs/grammar/return.md §1 与 macro.md §2.5；
// RuleKey 第二段 == 产生式名）：
//   macro stmt returnStmt None Keyword("return") + (refExp | commonExp)(0, 1)
//
// 四点语义（return.md §1/§5）：
//   ① 无返回值 → 返回 builtin.None；函数体自然结束（未写 return）也返回 None
//      （落空路径见 mlir_gen.hpp 的 $IR/def 出口，本文件不参与）。
//   ② **只允许出现在 `def` 函数体内**：模块根 / 模块 init 入口 / macro 入口的契约是
//      返回构造好的 module 对象（docs/runtime/layout.md §6.2），若允许 return 会破坏该
//      契约 —— SemanticCheck 用祖先链强制（见下方 returnInsideDefBody）。
//   ③ 可选取值槽 = `refExp | commonExp`：`makeRefExp` 返回的 SelectNode 首分支是
//      `ref(...)`、次分支回退 commonExp（ref.hpp），因此**一个** refExp 即等价于
//      `(refExp | commonExp)`；与 let / const 的初始化槽同构（var.hpp §1 ④）。
//   ④ 返回值**类型约束的校验不在本文件**：由调用协议 `biu_call_impl` 在调用点用
//      「消解 → biu_obj_is_type 判定」完成（docs/runtime/call.md §4 第 9 步），
//      生成代码因此只需「求值 → 断链 → llvm.return」。
//
// 分组属性（docs/compile.md §5.3）：**category = 0**，即不参与分组 ——
// BlockCategory 阶段对 category == 0 的语句原样留在父 block 的列表里
// （block_category.hpp §5.3 步骤 2a），与 assignStmt / breakStmt / continueStmt 一致。
// 因此连续两个 return 既不会被并成一组，也不会把两侧的 if 链粘在一起。
//
// 装配入口 initReturnStmt 在 CompileContext::CompileContext 中于 initDefStmt **之后**
// 调用：BlockRule::parse 按子规则**逆序**匹配，故返回语句最先被尝试。首 token 是关键字
// `return`，与任何既有语句规则都不重叠（不会误吃标识符开头的表达式语句）。
// test/grammar_test_util.hpp 的 makeStandardBlock 同步调用（装配双点纪律）。
//
// 三阶段回调（docs/compile.md §5）：
//   * SemanticCheck —— 结构校验 + 祖先链必须含 builtin/defStmt。
//   * VarRegister  —— **不设置**：返回语句不引入新名字。
//   * SyntaxConvert —— 就地转换为 $IR/return（返回 1 个节点 → convertNode 原位替换）。

#include "exp.hpp"  // normalizeCommonExpVarLike（VarLike 节点规整）
#include "ref.hpp"  // makeRefExp（refExp 组件）/ normalizeRefExp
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

    // 一条返回语句的解析结果。value == nullptr 表示**裸 return**（无返回值槽）。
    struct ReturnStmtInfo
    {
        const AST *value = nullptr; // 可选取值表达式；nullptr = 裸 return
    };

    // 语句节点 → 唯一子节点（StmtRule 把 rootNode 的解析结果放进 subNodes[0]）
    inline const AST *returnSeqOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 可选组（RepeatNode 结果：0 或 1 个元素）→ 组内表达式。
    // 组的 node 是 makeRefExp 的 **SelectNode**（不是 SeqNode），SelectNode::parse 直接
    // 返回命中分支的 AST（parser.hpp），RepeatNode 又原样收集 —— 故组内元素**就是**
    // 取值表达式本身，不再有 `=`/`:` 那种「符号 + 表达式」包裹层。
    inline const AST *returnGroupExpression(const AST &group)
    {
        if (group.subNodes.empty())
            return nullptr; // 省略（裸 return）
        if (!std::holds_alternative<AST>(group.subNodes[0]))
            return nullptr;
        return &std::get<AST>(group.subNodes[0]);
    }

    // 形状：[SeqNode{ 'return' keyword token, 可选组 }]，顺序不可换。
    // 可选组缺失（空组）→ value = nullptr，仍是**合法**的裸 return；组存在但取不出
    // 表达式 → 结构非法（返回 nullopt）。
    inline std::optional<ReturnStmtInfo> returnStmtInfo(const AST &stmt)
    {
        const AST *seq = returnSeqOf(stmt);
        if (seq == nullptr || seq->subNodes.size() != 2)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(seq->subNodes[0]) ||
            !std::holds_alternative<AST>(seq->subNodes[1]))
            return std::nullopt;
        const TokenStream::Token &kw = std::get<TokenStream::Token>(seq->subNodes[0]);
        if (kw.type != Tokenizer::TokenType::Word || kw.subtype != KeywordTokenId ||
            kw.data != u8"return")
            return std::nullopt;

        const AST &group = std::get<AST>(seq->subNodes[1]);
        ReturnStmtInfo info;
        if (group.subNodes.empty())
            return info; // 裸 return：value 保持 nullptr
        info.value = returnGroupExpression(group);
        if (info.value == nullptr)
            return std::nullopt; // 组非空却取不出表达式 → 结构非法
        return info;
    }

    // 祖先链是否位于某条 `def` 语句的**函数体**内（return.md §3 位置限制）。
    //
    // 判定只要求「链上出现过 builtin/defStmt」：正文块的父链必然是
    // defStmt → 正文 commonBlock → … → 当前语句，中间不会出现第二个 defStmt 之外的
    // 容器差异；嵌套 def 内的 return 命中的是**最近**的那个 defStmt，正是最内层函数
    // （每个 $IR/def 是独立的 llvm.func，见 def.md §4）。
    //
    // 反过来，模块根 block / 模块 init 入口 / macro 入口的链上没有任何 defStmt，
    // 因此顶层的 `return` 一定在这里被拒。
    inline bool returnInsideDefBody(const AST &node)
    {
        for (const AST *p = node.parent; p != nullptr; p = p->parent)
            if (p->rule == RuleKey{BUILTIN_RULE_SET, u8"defStmt"})
                return true;
        return false;
    }

    inline void initReturnStmt(BlockRule::Ptr &commonBlock,
                               const Expression::Ptr &commonExp,
                               std::shared_ptr<std::set<std::u8string>> &keywords,
                               std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"return"); // 保留关键字（不再可能是标识符）

        // 取值槽 = `refExp | commonExp`：makeRefExp 已把 commonExp 作为回退分支
        // （ref.hpp），故单个 refExp 即为规格里的 `(refExp | commonExp)`。
        auto refExp = makeRefExp(commonExp, keywords);

        // macro stmt returnStmt None Keyword("return") + (refExp | commonExp)(0, 1)
        // subBlock = nullptr（第二栏 None）→ `return` / `return expr` 后必须换行，
        // 不带缩进子块。
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"returnStmt"},
            0, // category = 0：不参与分组
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"return"},
                RepeatNode{refExp, 0, 1},
            }},
            nullptr));

        // ---- SemanticCheck：结构校验 + 位置限制 ----
        auto returnSemanticCheck = [](CompileContext &, AST &node) {
            if (!returnStmtInfo(node).has_value())
                throw error(*node.filename, node.position, "返回语句结构非法");
            // 位置限制在**本阶段**做：链上的 defStmt 由文法直接产生，与后续转换无关
            //（与 def.hpp 把名字唯一性放 SemanticCheck 同一理由：分组之前尽早报错）。
            if (!returnInsideDefBody(node))
                throw error(*node.filename, node.position,
                            "generateIR：return 语句只能出现在 def 函数体内"
                            "（docs/grammar/return.md §3）");
        };

        // ---- SyntaxConvert：就地转换为 $IR/return（返回 1 个节点 → 原位置替换）----
        // $IR/return 直接带 0 或 1 个表达式子节点（与 $IR/exp / $IR/assign 同款，
        // 不加载荷包装）：有值时 subNodes[0] = 取值表达式。裸 return 不伪造空节点。
        auto returnSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = returnStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "返回语句结构非法");

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"return"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            if (info->value != nullptr)
            {
                AST copy = *info->value;
                copy.parent = nullptr; // 父链由后续 linkParents 重建
                normalizeCommonExpVarLike(copy);
                normalizeRefExp(copy);
                ir.subNodes.push_back(std::move(copy));
            }
            return {std::move(ir)};
        };

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"returnStmt"},
            returnSemanticCheck, std::nullopt, std::nullopt, std::nullopt, returnSyntaxConvert});
    }
} // namespace biuc

#endif // BIUC_RETURN_HPP
