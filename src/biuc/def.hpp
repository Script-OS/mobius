#ifndef BIUC_DEF_HPP
#define BIUC_DEF_HPP

// 函数定义语句 defStmt（docs/grammar/def.md）：一条 category = 1 的语句规则，
// 注册在 commonBlock 里，缩进子块 = **函数体**。
//
// ---- 辅助结构（macro stmt 表示法，docs/grammar/def.md §1）----
//   argItem     = Identifier() + (Symbol(":") + condExp)(0, 1) + (Symbol("=") + condExp)(0, 1)
//   typeArgList = Symbol("{") + (argItem + (Symbol(",") + argItem)(0, inf))(0, 1) + Symbol("}")
//   argList     = Symbol("(") + (argItem + (Symbol(",") + argItem)(0, inf))(0, 1) + Symbol(")")
//
// ---- 语句（docs/grammar/def.md §1）----
//   macro stmt defStmt commonBlock Keyword("def") + Identifier()
//                                   + typeArgList(0, 1) + argList + Symbol("->") + condExp
//
// 条件/约束表达式一律用 **condExp**（= commonExp 去掉二元 Range，control.hpp 的
// makeCondExp）：`:` 归语句块（`def f() -> Int:` 的 `:` 是体内引导符），要写 Range
// 需加括号——与 if / while 同款判读（docs/grammar/if.md §1）。
//
// ---- 分组属性（parser.hpp 的 StmtAttr，docs/compile.md §5.3）----
//   category = 1, head = true, next = true, tail = true, tailable = true
// tail = true → 每条 def 自成一组（连续两个 def 各自成组，与 `while` 同款封口语义），
// 故分组降级出口只是**展平**（irMakeDefFromGroup），不引入额外的包装节点。
//
// ---- $IR（两跳，与 if / loop 同构）----
// 第一跳（语句自身的 SyntaxConvert）：
//   defStmt → $IR/def {
//               $IR/def_name{ 名字 token },
//               $IR/def_spec{ $IR/def_param(subId 0){…}… }?,     ← typeArgList（可省）
//               $IR/def_param(subId 1){ 名 token,
//                                       $IR/def_param_type{expr}?,
//                                       $IR/def_param_default{expr}? }…,
//               $IR/def_ret{ 返回约束 expr },
//               $IR/def_body{ 语句… } }
// 省略的部分**不伪造空节点**（$IR 如实反映源码）。参数 / 类型参数的载荷顺序固定。
// 第二跳（builtin/commonBlock 的 subId == 1 分组）→ irMakeDefFromGroup **展平**。
//
// ---- 语义（docs/grammar/def.md §3）----
// * def 在**当前词法上下文**中定义一个函数：创建一个函数对象，并把它定义成 **const**
//   变量（模块根 → 模块 closure；嵌套 block → 本函数栈帧；若被内层函数捕获 → closure）。
// * 参数名 / 类型参数名在各自表内唯一；类型特化参数可带默认值（biu_type_spec 尾部填充）。
// * 函数名与同块先前语句（let / const / def）以及模块根 scope 查重。

#include "block_category.hpp" // stmtRuleName（报错文案用的规则名）
#include "control.hpp"        // makeCondExp
#include "exp.hpp"            // normalizeCommonExpVarLike
#include "import.hpp"         // ImportState / ScopeEntry / importStateOf
#include "parser.hpp"
#include "ref.hpp"            // normalizeRefExp
#include "transform.hpp"
#include "var.hpp"            // varGroupExpression（可选组 → 组内表达式）

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace biuc
{
    struct CompileContext; // 完整定义见 compile.hpp

    // ---- 结构提取 ----

    // 一个 argItem 的解析结果（第 ① 部分：名字；第 ②③ 部分：可选约束 / 可选默认值）
    struct DefItem
    {
        std::u8string name;            // 参数名（或类型参数名）
        Tokenizer::CodePosition namePosition; // 参数名 token 的源码位置
        const AST *typeExpr = nullptr; // 约束子表达式（nullptr = 省略）
        const AST *defaultExpr = nullptr; // 默认值子表达式（nullptr = 省略）
    };

    // 一条 def 语句的解析结果
    struct DefStmtInfo
    {
        std::u8string name;               // 函数名
        Tokenizer::CodePosition namePosition; // 函数名 token 的源码位置
        std::vector<DefItem> typeArgs;    // 类型特化参数（typeArgList；可为空 = 无该组）
        std::vector<DefItem> params;      // 一般参数（argList；可为空 = `()`）
        const AST *retExpr = nullptr;     // 返回值约束子表达式
        const AST *body = nullptr;        // 函数体子块（builtin/commonBlock）
    };

    inline bool defIsRule(const AST &node, const std::u8string_view set, const std::u8string_view name)
    {
        return std::u8string_view(std::get<0>(node.rule)) == set &&
               std::u8string_view(std::get<1>(node.rule)) == name;
    }

    // 子树内全部 token 文本（深度优先、源码顺序）——名字取「第 2 个 token」比逐层拆
    // SeqNode / RepeatNode 稳（与 loop.hpp 的 loopTokens 同款做法）。
    inline void defCollectTokens(const AST &node, std::vector<std::u8string> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(std::get<TokenStream::Token>(sub).data);
            else if (std::holds_alternative<AST>(sub))
                defCollectTokens(std::get<AST>(sub), out);
        }
    }

    inline std::vector<std::u8string> defTokens(const AST &node)
    {
        std::vector<std::u8string> out;
        defCollectTokens(node, out);
        return out;
    }

    // 子树内全部 token 指针（与 defCollectTokens 同顺序；声明名字位置/长度用）。
    inline void defCollectTokenNodes(const AST &node, std::vector<const TokenStream::Token *> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(&std::get<TokenStream::Token>(sub));
            else if (std::holds_alternative<AST>(sub))
                defCollectTokenNodes(std::get<AST>(sub), out);
        }
    }

    // 列表节点（`( … )` / `{ … }`）→ 括号之间的载荷 AST；空列表的载荷是空 SeqNode。
    // 结构不符（没有 AST 子节点）→ nullptr。
    inline const AST *defListInner(const AST &listNode)
    {
        for (const auto &sub : listNode.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 载荷（plainItems 的 SeqNode 结果）→ 按源码顺序的各项 argItem AST。
    //   plainItems = argItem + (',' argItem)*  →  subNodes = [首项, 重复节点]
    //   （**没有尾逗号节点** —— `def` 与 `iFunc` 的参数表都不接受尾逗号）
    // 空列表（`()` / `{}`）→ 空数组。
    inline std::vector<const AST *> defListItems(const AST *inner)
    {
        std::vector<const AST *> out;
        if (inner == nullptr || inner->subNodes.empty())
            return out;
        if (std::holds_alternative<AST>(inner->subNodes[0]))
            out.push_back(&std::get<AST>(inner->subNodes[0]));
        if (inner->subNodes.size() > 1 && std::holds_alternative<AST>(inner->subNodes[1]))
        {
            // 重复节点：每个子节点是 SeqNode{ ',', argItem }
            const AST &rep = std::get<AST>(inner->subNodes[1]);
            for (const auto &sub : rep.subNodes)
            {
                if (!std::holds_alternative<AST>(sub))
                    continue;
                const AST &group = std::get<AST>(sub);
                const AST *item = nullptr;
                for (const auto &g : group.subNodes)
                    if (std::holds_alternative<AST>(g))
                        item = &std::get<AST>(g); // 组内唯一的 AST = argItem
                if (item != nullptr)
                    out.push_back(item);
            }
        }
        return out;
    }

    // 一个 argItem 的 AST → DefItem。
    //   subNodes = [名字 token, 约束组（RepeatNode 结果）, 默认值组（RepeatNode 结果）]
    //            = [名字 token, 约束组（RepeatNode 结果）]           ← allowDefault = false
    // 组内表达式用 varGroupExpression 取（可选组 → 组内表达式，与 let/const 同一判据）。
    // 2 子节点形态只由**接口方法**产出（iFunc 的参数不接受默认值，见
    // docs/grammar/interface.md §1.2）：默认值组缺失 → defaultExpr 恒 nullptr。
    inline std::optional<DefItem> defItemOf(const AST &item)
    {
        if (item.subNodes.size() < 2)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(item.subNodes[0]))
            return std::nullopt;
        DefItem out;
        out.name = std::get<TokenStream::Token>(item.subNodes[0]).data;
        out.namePosition = std::get<TokenStream::Token>(item.subNodes[0]).position;
        if (out.name.empty())
            return std::nullopt;
        if (std::holds_alternative<AST>(item.subNodes[1]))
            out.typeExpr = varGroupExpression(std::get<AST>(item.subNodes[1]));
        if (item.subNodes.size() > 2 &&
            std::holds_alternative<AST>(item.subNodes[2]))
            out.defaultExpr = varGroupExpression(std::get<AST>(item.subNodes[2]));
        return out;
    }

    // 语句 → 结构信息。非 def 语句 / 结构不完整 → nullopt。
    inline std::optional<DefStmtInfo> defInfoOf(const AST &stmt)
    {
        if (std::get<0>(stmt.rule) != BUILTIN_RULE_SET)
            return std::nullopt;
        if (std::get<1>(stmt.rule) != u8"defStmt")
            return std::nullopt;

        DefStmtInfo info;
        const AST *root = nullptr;
        for (const auto &sub : stmt.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, BUILTIN_RULE_SET, u8"commonBlock"))
                info.body = &part;
            else if (root == nullptr)
                root = &part;
        }
        if (root == nullptr || info.body == nullptr)
            return std::nullopt;

        // root = SeqNode{ 'def', 名字, 类型参数组, 参数列表, '->', 返回约束 }
        if (root->subNodes.size() < 6)
            return std::nullopt;
        std::vector<const TokenStream::Token *> tokenNodes;
        defCollectTokenNodes(stmt, tokenNodes);
        if (tokenNodes.size() < 2)
            return std::nullopt;
        info.name = tokenNodes[1]->data;
        info.namePosition = tokenNodes[1]->position;
        if (info.name.empty())
            return std::nullopt;

        // 类型特化参数组（RepeatNode 结果：0 或 1 个 SeqNode{ '{', 载荷, '}' }）
        if (std::holds_alternative<AST>(root->subNodes[2]))
        {
            const AST &group = std::get<AST>(root->subNodes[2]);
            const AST *brace = nullptr;
            for (const auto &sub : group.subNodes)
                if (std::holds_alternative<AST>(sub))
                    brace = &std::get<AST>(sub); // 组内唯一的 AST = '{' … '}' 的 SeqNode
            if (brace != nullptr)
            {
                const AST *inner = defListInner(*brace);
                for (const AST *item : defListItems(inner))
                {
                    auto parsed = defItemOf(*item);
                    if (!parsed.has_value())
                        return std::nullopt;
                    info.typeArgs.push_back(std::move(*parsed));
                }
            }
        }

        // 一般参数列表（SeqNode{ '(', 载荷, ')' }）
        if (!std::holds_alternative<AST>(root->subNodes[3]))
            return std::nullopt;
        {
            const AST *inner = defListInner(std::get<AST>(root->subNodes[3]));
            for (const AST *item : defListItems(inner))
            {
                auto parsed = defItemOf(*item);
                if (!parsed.has_value())
                    return std::nullopt;
                info.params.push_back(std::move(*parsed));
            }
        }

        // 返回值约束 = root 里最后一个 AST 子节点
        const AST *ret = nullptr;
        for (const auto &sub : root->subNodes)
            if (std::holds_alternative<AST>(sub))
                ret = &std::get<AST>(sub);
        if (ret == nullptr)
            return std::nullopt;
        info.retExpr = ret;
        return info;
    }

    [[noreturn]] inline void defThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position, "def 语句结构非法");
    }

    // ---- $IR 节点构造 ----

    // 单 token（名字）载荷节点：$IR/def_name / $IR/def_param（参数名）
    inline AST defMakeNameNode(const std::u8string_view ruleName, const AST &from,
                               const std::u8string &name, const Tokenizer::CodePosition &position,
                               size_t subId = 0)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), std::u8string(ruleName)};
        node.subId = subId;
        node.filename = from.filename;
        node.position = position;
        node.subNodes.push_back(TokenStream::Token{
            .type = Tokenizer::TokenType::Word,
            .subtype = IdentifierTokenId,
            .position = position,
            .data = name,
        });
        return node;
    }

    // 包一层表达式的载荷节点：$IR/def_param_type / $IR/def_param_default / $IR/def_ret。
    // 表达式仍属 builtin 规则集，代码生成经 irLowerExp 直接降级；VarLike / ref 组件
    // 在此规整（与 var.hpp / control.hpp / loop.hpp 同一套 helper）。
    inline AST defMakeExprNode(const std::u8string_view ruleName, const AST &expression)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), std::u8string(ruleName)};
        node.subId = 0;
        node.filename = expression.filename;
        node.position = expression.position;
        AST copied = expression;
        copied.parent = nullptr; // 父链由后续 linkParents 重建
        normalizeCommonExpVarLike(copied);
        normalizeRefExp(copied);
        node.subNodes.push_back(std::move(copied));
        return node;
    }

    // 一个 DefItem → $IR/def_param（subId：0 = 类型特化参数、1 = 一般参数）。
    // from 提供位置兜底（item 本身不是 AST，只有子表达式才带位置）。
    inline AST defMakeParamNode(const DefItem &item, size_t subId, const AST &from)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), u8"def_param"};
        node.subId = static_cast<decltype(node.subId)>(subId);
        node.filename = from.filename;
        node.position = item.namePosition;
        // 参数名 = def_param 的**首个裸 token**（不另设子节点，docs/grammar/def.md §2）
        node.subNodes.push_back(TokenStream::Token{
            .type = Tokenizer::TokenType::Word,
            .subtype = IdentifierTokenId,
            .position = item.namePosition,
            .data = item.name,
        });
        if (item.typeExpr != nullptr)
            node.subNodes.push_back(defMakeExprNode(u8"def_param_type", *item.typeExpr));
        if (item.defaultExpr != nullptr)
            node.subNodes.push_back(defMakeExprNode(u8"def_param_default", *item.defaultExpr));
        return node;
    }

    // 语句体子块 → $IR/def_body（子块包装层**展平**：体语句保持原规则名，
    // 由后续 SyntaxConvert 轮次各自降级）
    inline AST defMakeBodyNode(const AST &body)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), u8"def_body"};
        node.subId = 0;
        node.filename = body.filename;
        node.position = body.position;
        for (const auto &sub : body.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue; // 子块里只有语句 AST（token 不会出现）
            AST stmt = std::get<AST>(sub);
            stmt.parent = nullptr; // 父链由后续 linkParents 重建
            node.subNodes.push_back(std::move(stmt));
        }
        return node;
    }

    // ---- $IR 形状访问器（mlir_exp / mlir_gen / closure 分析共用）----

    inline const AST *irDefPartOf(const AST &def, const std::u8string_view ruleName)
    {
        for (const auto &sub : def.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, IR_RULE_SET, ruleName))
                return &part;
        }
        return nullptr;
    }

    inline std::u8string irDefNameOf(const AST &def)
    {
        const AST *node = irDefPartOf(def, u8"def_name");
        if (node == nullptr)
            return {};
        const std::vector<std::u8string> tokens = defTokens(*node);
        return tokens.empty() ? std::u8string{} : tokens.front();
    }

    // $IR/def 的载荷子节点按类型收集（类型特化参数组 / 一般参数表）
    inline std::vector<const AST *> irDefParamsOf(const AST &container, size_t subId)
    {
        std::vector<const AST *> out;
        for (const auto &sub : container.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (!defIsRule(part, IR_RULE_SET, u8"def_param"))
                continue;
            if (part.subId == subId)
                out.push_back(&part);
        }
        return out;
    }

    // 参数名 = $IR/def_param 的首个裸 token
    inline std::u8string irDefParamNameOf(const AST &param)
    {
        for (const auto &sub : param.subNodes)
            if (std::holds_alternative<TokenStream::Token>(sub))
                return std::get<TokenStream::Token>(sub).data;
        return {};
    }

    // 载荷节点里唯一的表达式子树（$IR/def_param_type / def_param_default / def_ret）
    inline const AST *irDefExprOf(const AST &container, const std::u8string_view ruleName)
    {
        const AST *part = defIsRule(container, IR_RULE_SET, ruleName) ? &container
                                                                     : irDefPartOf(container, ruleName);
        if (part == nullptr)
            return nullptr;
        for (const auto &sub : part->subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    inline const AST &irDefBodyOf(const AST &def)
    {
        const AST *body = irDefPartOf(def, u8"def_body");
        if (body == nullptr)
            throw error(*def.filename, def.position, "generateIR：$IR/def 缺少 $IR/def_body 子节点");
        return *body;
    }

    // 分组 block → $IR/def（compile.hpp 的 builtin/commonBlock syntaxConvert 调用）。
    // category = 1 且 tail = true → 分组恒为**单条** def，故本函数只做展平：
    // 取唯一的 $IR/def 子节点返回（不引入额外的包装节点，docs/grammar/def.md §2）。
    inline AST irMakeDefFromGroup(const AST &group)
    {
        const AST *def = nullptr;
        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (def != nullptr)
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载一条 def 语句（docs/grammar/def.md §2）");
            if (!defIsRule(part, IR_RULE_SET, u8"def"))
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载 def 语句（docs/grammar/def.md §2），实际为：" +
                                stmtRuleName(part.rule));
            def = &part;
        }
        if (def == nullptr)
            throw error(*group.filename, group.position,
                        "分组 block（category = " + std::to_string(group.subId) +
                            "）缺少 def 语句（docs/grammar/def.md §2）");
        AST out = *def;
        out.parent = nullptr; // 父链由后续 linkParents 重建
        return out;
    }

    // ---- 参数表装配件（defStmt 与 interface 的 iFunc 共用）----
    //
    // `iFunc`（docs/grammar/interface.md §1）的形态是
    //   Keyword("def") + Identifier() + argList + Symbol("->") + commonExp
    // —— 与 `defStmt` 的**参数表完全同形**（它没有 typeArgList，也没有函数体），
    // 故三份片段在此定义一次、两处共用，避免文法在两处漂移。
    // 语义零变化：initDefStmt 只是改为调用它们。
    //
    // 调用方负责传入自己的 condExp（`makeCondExp(commonExp)`，去掉 Range）：
    // 参数里的 `:` / `=` 必须是语句级符号，不能被 Range 运算符吞掉。

    // argItem = Identifier() + (':' condExp) + ('=' condExp)?
    //   **值参数与类型特化参数共用同一节点，两处的类型约束都必写**（docs/grammar/def.md §1）
    //   —— `def f(a)` / `def f(a = 1)` / `def f{T}(a: T) -> T` 在解析期即失败
    //   （block parse failed.）。默认值仍可选（类型特化参数的默认值由 biu_type_spec 尾部填充）。
    //
    //   `allowDefault == false` → 去掉末尾的默认值组，argItem 只剩**2 个子节点**
    //   （名字 / 约束组）。接口方法走这一支：`iFunc` 的参数**不接受默认值**，
    //   写在解析期即 `block parse failed.`（docs/grammar/interface.md §1.2/§3.6），
    //   因此 interface.hpp 侧不需要任何默认值校验代码。defItemOf 同步支持 2/3 子节点。
    inline SeqNode defArgItemNode(const Expression::Ptr &condExp, bool allowDefault = true)
    {
        SeqNode argItem{{
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8":"},
                    condExp,
                }},
                1, 1},
        }};
        if (allowDefault)
            argItem.nodes.push_back(RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8"="},
                    condExp,
                }},
                0, 1});
        return argItem;
    }

    // 列表载荷（非空核心）：首项 + (',' 项)* —— **不接受尾逗号**（docs/grammar/def.md §1）。
    // 项间逗号必需（挂在后一元素上），列表末尾**不允许**再挂一个 `,`：
    // `def f(a: Int,)` / `def f{T,}(a: T)` 在解析期即 `block parse failed.`。
    // 这与 def.md 的形式文法一致（`(argItem + ("," argItem)*)?`，本来就没有 `','?`）。
    // `argList` 与 `typeArgList` **共用同一份载荷**（同一个 argItem 节点）。
    inline SeqNode defListPayload(const Expression::Ptr &condExp, bool allowDefault = true)
    {
        const SeqNode argItem = defArgItemNode(condExp, allowDefault);
        return SeqNode{{
            argItem,
            RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                    argItem,
                }},
                0, std::string::npos},
        }};
    }

    // 列表体 = 非空核心 / 空；再包一对分界符（`( … )` / `{ … }`）
    inline SeqNode defMakeList(const Expression::Ptr &condExp, const char8_t *open,
                               const char8_t *close, bool allowDefault = true)
    {
        return SeqNode{{
            TokenNode{Tokenizer::TokenType::Symbol, 0, open},
            SelectNode{{
                defListPayload(condExp, allowDefault),
                SeqNode{{}}, // 空列表 `()` / `{}`
            }},
            TokenNode{Tokenizer::TokenType::Symbol, 0, close},
        }};
    }

    // ---- 装配入口（compile.hpp ctor 与 test/grammar_test_util.hpp 双点同步）----

    inline void initDefStmt(BlockRule::Ptr &commonBlock,
                            const Expression::Ptr &commonExp,
                            std::shared_ptr<std::set<std::u8string>> &keywords,
                            std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"def");
        // 约束 / 默认值 / 返回约束表达式：commonExp 去掉 Range（`:` 归语句块，见 makeCondExp）
        const Expression::Ptr condExp = makeCondExp(commonExp);

        // 参数表：argItem / 列表载荷 / 列表体由文件级 builder 提供（与 interface 的
        // iFunc 共用同一份文法，见 defArgItemNode / defListPayload / defMakeList）
        auto argList = defMakeList(condExp, u8"(", u8")");
        auto typeArgList = defMakeList(condExp, u8"{", u8"}");

        // macro stmt defStmt commonBlock Keyword("def") + Identifier()
        //     + typeArgList(0, 1) + argList + Symbol("->") + condExp
        auto defRule = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"defStmt"},
            1,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"def"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                RepeatNode{typeArgList, 0, 1},
                argList,
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"->"},
                condExp,
            }},
            commonBlock); // 缩进子块 = 函数体（自递归）
        defRule->attr = StmtAttr{1, /*head=*/true, /*next=*/true, /*tail=*/true, /*tailable=*/true};
        commonBlock->subRules.push_back(defRule);

        // ---- SemanticCheck：结构校验 + 名字唯一性 + 类型参数默认值拒绝 ----
        auto defSemanticCheck = [](CompileContext &, AST &node) {
            auto info = defInfoOf(node);
            if (!info.has_value())
                defThrowBadShape(node);

            // 名字唯一性必须在**本阶段**做：BlockCategory（本阶段的下一步）会把连续同
            // category 的语句打包成分组 block，而 `def` 是 category 1 + tail = true →
            // 每条 def 自成一组。分组之后再扫描兄弟就只剩它自己，看不见相邻的
            // `let` / `const` / 其它 `def`（docs/compile.md §5.3、docs/grammar/def.md §3）。
            if (node.parent != nullptr &&
                node.parent->rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"})
            {
                for (const auto &sibling : node.parent->subNodes)
                {
                    if (!std::holds_alternative<AST>(sibling))
                        continue;
                    const AST &other = std::get<AST>(sibling);
                    if (&other == &node)
                        break; // 只比先前语句：定义之后才可见
                    if (std::get<0>(other.rule) != BUILTIN_RULE_SET)
                        continue;
                    const std::u8string &otherName = std::get<1>(other.rule);
                    std::u8string declared;
                    if (otherName == u8"defStmt")
                    {
                        auto otherInfo = defInfoOf(other);
                        if (!otherInfo.has_value())
                            continue;
                        declared = otherInfo->name;
                    }
                    else if (otherName == u8"letStmt" || otherName == u8"constStmt")
                    {
                        auto otherInfo = varStmtInfo(other);
                        if (!otherInfo.has_value())
                            continue;
                        declared = otherInfo->name;
                    }
                    else
                    {
                        continue;
                    }
                    if (declared == info->name)
                        throw error(*node.filename, node.position,
                                    "变量名在当前词法作用域中已定义：" +
                                        std::string(info->name.begin(), info->name.end()));
                }
            }

            // 参数名唯一（同表内）
            for (size_t i = 0; i < info->params.size(); ++i)
                for (size_t j = i + 1; j < info->params.size(); ++j)
                    if (info->params[i].name == info->params[j].name)
                        throw error(*node.filename, node.position,
                                    "函数参数名重复：" +
                                        std::string(info->params[i].name.begin(), info->params[i].name.end()));

            // 类型参数名唯一；默认值由生成期填入 spec_desc 的 BIU_PARAM_DEFAULT_OFF。
            for (size_t i = 0; i < info->typeArgs.size(); ++i)
            {
                for (size_t j = i + 1; j < info->typeArgs.size(); ++j)
                    if (info->typeArgs[i].name == info->typeArgs[j].name)
                        throw error(*node.filename, node.position,
                                    "类型特化参数名重复：" +
                                        std::string(info->typeArgs[i].name.begin(), info->typeArgs[i].name.end()));
            }
        };

        // ---- VarRegister：把函数名登记进模块根 scope（函数名是一个 **const** 变量）----
        // 重名检查在 SemanticCheck 阶段（见上）：分组之后兄弟扫描已看不到相邻语句。
        // 这里只做「登记」，让**后续**语句（后续 let / const / import / def）能看到它。
        auto defRegister = [](CompileContext &ctx, AST &node) {
            auto info = defInfoOf(node);
            if (!info.has_value())
                defThrowBadShape(node);
            if (node.parent == nullptr ||
                node.parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"})
                return;
            // 模块根：文件根 block 的语句与 import 绑定共用同一个模块 closure（var.md §2）
            if (node.parent->parent == nullptr ||
                node.parent->parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"moduleRoot"})
                return; // 嵌套 block：只落栈帧，与模块 closure 不同域
            ImportState &state = *importStateOf(ctx);
            const bool exists = std::any_of(state.rootScope.begin(), state.rootScope.end(),
                                            [&info](const ScopeEntry &e) { return e.name == info->name; });
            if (!exists)
                state.rootScope.push_back(ScopeEntry{info->name, /*isConst=*/true});
        };

        // ---- SyntaxConvert：语句 → $IR/def（返回 1 个节点 → 原位置替换）----
        auto defSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = defInfoOf(node);
            if (!info.has_value())
                defThrowBadShape(node);

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"def"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            ir.subNodes.push_back(defMakeNameNode(u8"def_name", node, info->name, info->namePosition));
            // 类型特化参数：整组包一层 $IR/def_spec（无该组则不伪造空节点）
            if (!info->typeArgs.empty())
            {
                AST spec;
                spec.rule = RuleKey{std::u8string(IR_RULE_SET), u8"def_spec"};
                spec.subId = 0;
                spec.filename = node.filename;
                spec.position = node.position;
                for (const DefItem &item : info->typeArgs)
                    spec.subNodes.push_back(defMakeParamNode(item, 0, node));
                ir.subNodes.push_back(std::move(spec));
            }
            // 一般参数（subId = 1）
            for (const DefItem &item : info->params)
                ir.subNodes.push_back(defMakeParamNode(item, 1, node));
            ir.subNodes.push_back(defMakeExprNode(u8"def_ret", *info->retExpr));
            ir.subNodes.push_back(defMakeBodyNode(*info->body));
            return {std::move(ir)};
        };

        transforms.push_back(TransformRule{
            defRule->rule,
            defSemanticCheck,
            std::nullopt,
            defRegister,
            std::nullopt,
            defSyntaxConvert,
        });
    }
} // namespace biuc

#endif // BIUC_DEF_HPP
