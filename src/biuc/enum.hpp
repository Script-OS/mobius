#ifndef BIUC_ENUM_HPP
#define BIUC_ENUM_HPP

// enum 定义语句（docs/grammar/enum.md）与 enum 专用 block 类别。
//
// 三条内置语法条目（macro 表示法，见 docs/grammar/enum.md §1 与 macro.md §2；
// RuleKey 第二段 == 产生式名）：
//   macro block enumBlock
//   macro stmt enumItem None Identifier()
//   macro block enumBlock + enumItem
//   macro stmt enumStmt enumBlock Keyword("enum") + Identifier()
//
// 五点语义（enum.md §1/§3/§5）：
//   ① **enumBlock 是第二个内置 block**，只装配 enumItem，**不配置**默认的
//      expression 规则 —— 「enum 的 block 中仅能定义枚举项」因此由 BlockRule::parse
//      自动保证：逐句逆序尝试 subRules，非 enumItem 一律 `block parse failed.`
//      （parser.cpp），不需要任何额外校验代码。
//   ② `enumItem` 结构 = `Identifier()`，第二栏 `None` → 无子块，行尾即结束。
//   ③ `enumStmt` 根节点 = `Keyword("enum") + Identifier()`（`+` = 序列组合
//      MacroExpId::Seq）→ SeqNode 两个元素；第三栏 = 子块 → subBlock = enumBlock。
//   ④ 分组属性 {category=1, head, next, tail, tailable 全 true} → **每条 enum 自成一组**
//      （tail = true 收尾），与 def 同组号（category 1）但互不合并；分组出口按**唯一
//      子节点的规则**分派（compile.hpp 的 commonBlock SyntaxConvert，enum.md §4）。
//   ⑤ 运行期语义：在当前词法上下文中**创建一个类型对象**并绑定为 **const** 变量。
//      对象形状与 builtin.Bool / builtin.Operator 完全同构：`type → builtin.Enum`、
//      `extendType = BIU_ENUM_EXTEND_TYPE`、`body[0]` = 名、`body[1]` = 符号表；
//      每个枚举项是一个符号对象（`type → builtin.Symbol`、
//      `extendType = BIU_SYMBOL_EXTEND_TYPE`、`body[0]` = `"E.A"`、`body[1]` = 该 enum）。
//      构造原语 `biu_enum_new`（ops.h §14）；三种落点与 let/const/def 一致（enum.md §3）。
//
// 装配入口 initEnumStmt 在 CompileContext::CompileContext 中于 initDefStmt（以及
// initReturnStmt）**之后**调用：BlockRule::parse 按子规则**逆序**匹配，故 enum 语句最先
// 被尝试；首 token 是保留关键字 `enum`，与任何既有语句规则都不重叠。
// 它**返回** enumBlock 供调用方注册进语法解释环境的 block 表（ctx.blocks）。
// test/grammar_test_util.hpp 的 makeStandardBlock 同步调用（装配双点纪律）。
//
// 三阶段回调（docs/compile.md §5）：
//   * SemanticCheck —— 结构校验 + 枚举项唯一性 + **名字唯一性**（必须在本阶段做：
//     BlockCategory 分组发生在 VarRegister 之前，分组后兄弟扫描已看不到相邻语句，
//     与 def.hpp 同一理由）。
//   * VarRegister  —— 名字以 **const** 登记进模块根 scope（仅模块根；嵌套 block 只落栈帧）。
//   * SyntaxConvert —— 就地转换为 $IR/enum + 载荷（返回 1 个节点 → 原位替换）。

#include "def.hpp" // defIsRule / defTokens / defInfoOf / defThrowBadShape / defMakeNameNode
#include "import.hpp"
#include "parser.hpp"
#include "transform.hpp"
#include "var.hpp" // varStmtInfo（名字唯一性跨规则比对）

#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace biuc
{
    struct CompileContext; // 完整定义见 compile.hpp

    // 一条 enum 语句的解析结果。
    struct EnumStmtInfo
    {
        std::u8string name;                  // enum 名
        Tokenizer::CodePosition namePosition; // enum 名 token 的源码位置
        std::vector<std::u8string> items;    // 枚举项（源码顺序）
        std::vector<Tokenizer::CodePosition> itemPositions; // 与 items 对齐
    };

    [[noreturn]] inline void enumThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position, "enum 语句结构非法");
    }

    // 语句节点 → 唯一子节点（StmtRule 把 rootNode 的解析结果放进 subNodes[0]）
    inline const AST *enumSeqOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 语句节点 → 正文子块（subNodes[1]，规则 builtin/enumBlock）
    inline const AST *enumBodyOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &node = std::get<AST>(sub);
            if (defIsRule(node, BUILTIN_RULE_SET, u8"enumBlock"))
                return &node;
        }
        return nullptr;
    }

    // 形状：[SeqNode{ 'enum' keyword token, Identifier token }, enumBlock]
    //   SeqNode 的元素顺序不可换；两个元素都必须是裸 token（`+` 是序列组合，不插包裹层）。
    //   正文块的每个子节点必须是 builtin/enumItem，且该项节点内含恰好一个名字 token。
    inline std::optional<EnumStmtInfo> enumInfoOf(const AST &stmt)
    {
        if (!defIsRule(stmt, BUILTIN_RULE_SET, u8"enumStmt"))
            return std::nullopt;

        const AST *seq = enumSeqOf(stmt);
        if (seq == nullptr || seq->subNodes.size() != 2)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(seq->subNodes[0]) ||
            !std::holds_alternative<TokenStream::Token>(seq->subNodes[1]))
            return std::nullopt;

        const TokenStream::Token &kw = std::get<TokenStream::Token>(seq->subNodes[0]);
        if (kw.type != Tokenizer::TokenType::Word || kw.subtype != KeywordTokenId ||
            kw.data != u8"enum")
            return std::nullopt;

        const TokenStream::Token &nameToken = std::get<TokenStream::Token>(seq->subNodes[1]);
        if (nameToken.type != Tokenizer::TokenType::Word ||
            nameToken.subtype != IdentifierTokenId || nameToken.data.empty())
            return std::nullopt;

        EnumStmtInfo info;
        info.name = nameToken.data;
        info.namePosition = nameToken.position;

        const AST *body = enumBodyOf(stmt);
        if (body == nullptr)
            return std::nullopt; // 缺子块（文法已保证有，此处为防御）
        for (const auto &sub : body->subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                return std::nullopt; // enumBlock 只产出语句 AST
            const AST &item = std::get<AST>(sub);
            if (!defIsRule(item, BUILTIN_RULE_SET, u8"enumItem"))
                return std::nullopt;
            if (item.subNodes.size() != 1 ||
                !std::holds_alternative<TokenStream::Token>(item.subNodes[0]))
                return std::nullopt;
            const TokenStream::Token &itemToken = std::get<TokenStream::Token>(item.subNodes[0]);
            if (itemToken.data.empty())
                return std::nullopt;
            info.items.push_back(itemToken.data);
            info.itemPositions.push_back(itemToken.position);
        }
        return info;
    }

    // ---- $IR 形状访问器（mlir_exp / mlir_gen 共用）----

    inline bool irIsEnumNode(const AST &node)
    {
        return defIsRule(node, IR_RULE_SET, u8"enum");
    }

    inline const AST *irEnumPartOf(const AST &enumNode, const std::u8string_view ruleName)
    {
        for (const auto &sub : enumNode.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, IR_RULE_SET, ruleName))
                return &part;
        }
        return nullptr;
    }

    // 载荷节点（$IR/enum_name / $IR/enum_item）的名字 = 首个裸 token
    inline std::u8string irEnumPayloadNameOf(const AST &payload)
    {
        for (const auto &sub : payload.subNodes)
            if (std::holds_alternative<TokenStream::Token>(sub))
                return std::get<TokenStream::Token>(sub).data;
        return {};
    }

    inline std::u8string irEnumNameOf(const AST &enumNode)
    {
        const AST *node = irEnumPartOf(enumNode, u8"enum_name");
        if (node == nullptr)
            return {};
        return irEnumPayloadNameOf(*node);
    }

    // 枚举项（源码顺序）
    inline std::vector<std::u8string> irEnumItemsOf(const AST &enumNode)
    {
        std::vector<std::u8string> out;
        for (const auto &sub : enumNode.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (!defIsRule(part, IR_RULE_SET, u8"enum_item"))
                continue;
            out.push_back(irEnumPayloadNameOf(part));
        }
        return out;
    }

    // 分组 block → $IR/enum（compile.hpp 的 builtin/commonBlock syntaxConvert 调用）。
    // category = 1 且 tail = true → 分组恒为**单条** enum，故只做展平：取唯一的
    // $IR/enum 子节点返回（不引入额外包装节点，docs/grammar/enum.md §2）。
    // category 1 同时容纳 defStmt（def.hpp 的 irMakeDefFromGroup），故此处只接受 enum。
    inline AST irMakeEnumFromGroup(const AST &group)
    {
        const AST *enumNode = nullptr;
        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (enumNode != nullptr)
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载一条 enum 语句（docs/grammar/enum.md §2）");
            if (!irIsEnumNode(part))
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载 def / enum 语句（docs/grammar/enum.md §2），实际为：" +
                                std::string(std::get<1>(part.rule).begin(), std::get<1>(part.rule).end()));
            enumNode = &part;
        }
        if (enumNode == nullptr)
            throw error(*group.filename, group.position,
                        "分组 block（category = " + std::to_string(group.subId) +
                            "）缺少 enum 语句（docs/grammar/enum.md §2）");
        AST out = *enumNode;
        out.parent = nullptr; // 父链由后续 linkParents 重建
        return out;
    }

    // ---- 装配入口（compile.hpp ctor 与 test/grammar_test_util.hpp 双点同步）----
    //
    // 返回值 = 新建的 enumBlock（调用方负责注册进语法解释环境的 block 表）；
    // 文法测试只消费语句规则，可忽略返回值。
    inline BlockRule::Ptr initEnumStmt(BlockRule::Ptr &commonBlock,
                                       std::shared_ptr<std::set<std::u8string>> &keywords,
                                       std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"enum"); // 保留关键字（不再可能是标识符）

        // macro stmt enumItem None Identifier()
        //   第二栏 None → subBlock = nullptr（行尾即结束）；根节点是**裸 token**，
        //   故 enumItem 节点的 subNodes[0] 就是该标识符 token。
        auto enumItem = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"enumItem"},
            0, // category = 0：不参与分组
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            nullptr);

        // macro block enumBlock + enumItem
        //   enumBlock 的语句集**只有** enumItem —— 不装配 expression-stmt，
        //   因此 enum 的 block 中只可能出现枚举项（parser.cpp 的 block parse failed.）。
        auto enumBlock = std::make_shared<BlockRule>(BlockRule{enumItem});
        enumBlock->rule = RuleKey{std::u8string(BUILTIN_RULE_SET), u8"enumBlock"};

        // macro stmt enumStmt enumBlock Keyword("enum") + Identifier()
        //   根节点 = Keyword("enum") + Identifier() 的**序列组合**（SeqNode 两个元素）；
        //   第三栏 = 子块 → subBlock = enumBlock（需 `:` + EOL + Indent）。
        auto enumStmt = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"enumStmt"},
            1, // category = 1（与 defStmt 同组号，靠 tail 各自收尾）
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"enum"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            }},
            enumBlock);
        enumStmt->attr = StmtAttr{
            /*category=*/1, /*head=*/true, /*next=*/true, /*tail=*/true, /*tailable=*/true};
        commonBlock->subRules.push_back(enumStmt);

        // ---- SemanticCheck：结构校验 + 枚举项唯一性 + 名字唯一性 ----
        auto enumSemanticCheck = [](CompileContext &, AST &node) {
            auto info = enumInfoOf(node);
            if (!info.has_value())
                enumThrowBadShape(node);

            // 枚举项唯一（符号表按名定位，重名无法区分，docs/grammar/enum.md §3）
            for (size_t i = 0; i < info->items.size(); ++i)
                for (size_t j = i + 1; j < info->items.size(); ++j)
                    if (info->items[i] == info->items[j])
                        throw error(*node.filename, node.position,
                                    "枚举项重复：" +
                                        std::string(info->items[i].begin(), info->items[i].end()));

            // 名字唯一性必须在**本阶段**做：BlockCategory 分组先于 VarRegister 执行，
            // 分组后每条 def / enum 各自成组，兄弟扫描再也看不到相邻语句（同 def.hpp）。
            if (node.parent != nullptr &&
                node.parent->rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"})
            {
                for (const auto &sub : node.parent->subNodes)
                {
                    if (!std::holds_alternative<AST>(sub))
                        continue;
                    const AST &other = std::get<AST>(sub);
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
                    else if (otherName == u8"enumStmt")
                    {
                        auto otherInfo = enumInfoOf(other);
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
        };

        // ---- VarRegister：把 enum 名登记进模块根 scope（**const** 变量）----
        // 重名检查在 SemanticCheck 阶段（见上）；这里只做「登记」，让**后续**语句
        // （后续 let / const / import / def / enum）能看到它。嵌套 block 只落栈帧。
        auto enumRegister = [](CompileContext &ctx, AST &node) {
            auto info = enumInfoOf(node);
            if (!info.has_value())
                enumThrowBadShape(node);
            if (node.parent == nullptr ||
                node.parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"})
                return;
            // 模块根：文件根 block 的语句与 import 绑定共用同一个模块 closure（var.md §2）
            if (node.parent->parent == nullptr ||
                node.parent->parent->rule !=
                    RuleKey{std::u8string(BUILTIN_RULE_SET), u8"moduleRoot"})
                return; // 嵌套 block：只落栈帧，与模块 closure 不同域
            ImportState &state = *importStateOf(ctx);
            const bool exists =
                std::any_of(state.rootScope.begin(), state.rootScope.end(),
                            [&info](const ScopeEntry &e) { return e.name == info->name; });
            if (!exists)
                state.rootScope.push_back(ScopeEntry{info->name, /*isConst=*/true});
        };

        // ---- SyntaxConvert：语句 → $IR/enum（返回 1 个节点 → 原位置替换）----
        //   $IR/enum { $IR/enum_name, $IR/enum_item… }（不保留 enumBlock 包裹节点）
        auto enumSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = enumInfoOf(node);
            if (!info.has_value())
                enumThrowBadShape(node);

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"enum"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            ir.subNodes.push_back(defMakeNameNode(u8"enum_name", node, info->name, info->namePosition));
            for (size_t i = 0; i < info->items.size(); ++i)
                ir.subNodes.push_back(
                    defMakeNameNode(u8"enum_item", node, info->items[i], info->itemPositions[i]));
            return {std::move(ir)};
        };

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"enumStmt"},
            enumSemanticCheck,
            std::nullopt,
            enumRegister,
            std::nullopt,
            enumSyntaxConvert,
        });

        return enumBlock;
    }
} // namespace biuc

#endif // BIUC_ENUM_HPP
