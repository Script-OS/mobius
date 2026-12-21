#ifndef BIUC_CLASS_HPP
#define BIUC_CLASS_HPP

// ============================================================================
// 类定义语法（docs/grammar/class.md）
// ============================================================================
//
// 文法（class.md §1）：
//
//   macro block classBlock
//   macro block classBlock + letStmt / constStmt / defStmt / enumStmt / interfaceStmt
//   macro block classBlock + mixinStmt / pass
//   macro block classBlock + classStmt
//   macro stmt  mixinStmt None Keyword("mixin") + Symbol("(")
//                             + (namedValue + (Symbol(",") + namedValue)(0, inf))(0, 1)
//                             + Symbol(")")
//   macro classStmt classBlock Keyword("class") + Identifier() + typeArgList(0, 1)
//
// 属性：classStmt = {category 1, head, next, tail, tailable}；
//       mixinStmt = {category 0, head, next, !tail, tailable}。
//
// **classBlock 是专用 block**：它不装配 expression-stmt，故类体里出现非成员语句
// 在解析期即 `block parse failed.`。它的 subRules **复用 commonBlock 里已注册的
// letStmt / constStmt / defStmt / enumStmt / interfaceStmt 规则对象**（同一个
// shared_ptr），因此类体成员的文法与模块级完全一致，两处不会漂移。类体还复用
// `pass` 规则作为无操作占位：解析期至少需要一条语句，但语义/分组/成员索引阶段都
// 忽略 `pass`，所以只有 `pass` 的类体等价于空类。
//
// mixinStmt 用 **category 0**：不参与 BlockCategory 分组，所以它天然可以待在类体
// 首条，而不会与随后 category 1 的 def / enum / interface / class 抢同一个组。
// 「至多一次且必须是第一条」由 SemanticCheck 保证（BlockCategory 之前执行，此时
// classBlock 的子节点还是原始语句）。
//
// $IR 形状（class.md §2）：
//
//   $IR/class
//   ├─ $IR/class_name{名}
//   ├─ $IR/class_spec{ $IR/def_param(subId 0)… }?   ← typeArgList（可省）
//   ├─ $IR/class_mixin{ 表达式… }?                    ← mixinStmt（可省；位置式实参）
//   └─ 成员（源码顺序，已由各自的转换轮次降级为 $IR/var_def / def / enum / interface / class）
//
// 成员分类**不在编译期**做：类方法由 builtin.classmethod 在函数对象上打标签，
// 生成阶段用 biu_func_is_classmethod 做运行期分类（class.md §6），因此第三方
// 装饰器只要调用 builtin.classmethod 就能复用该能力。

#include "decorator.hpp" // irIsDecoratorNode（category 1 组内的装饰器识别）
#include "def.hpp"       // defMakeList / defItemOf / defIsRule / $IR 构造助手
#include "enum.hpp"
#include "exp.hpp"       // makeCondExp
#include "import.hpp"    // ImportState / importStateOf
#include "interface.hpp"
#include "parser.hpp"
#include "transform.hpp"
#include "var.hpp"       // varStmtInfo（名字唯一性跨规则比对）

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace biuc
{
    struct CompileContext; // 完整定义见 compile.hpp

    // ------------------------------------------------------------------
    // 结构提取
    // ------------------------------------------------------------------

    // mixin 的一个实参。产生式用的是 namedValue（`Identifier '=' commonExp` / `commonExp`）：
    // 文法接受具名写法，语义层拒绝（class.md §2.1「mixin 只接受位置实参」）。
    struct MixinArg
    {
        bool named = false;        // true = `名字 = 表达式`（语义层报错）
        std::u8string name;        // 具名形式的左侧名字
        const AST *expr = nullptr; // 位置式表达式（具名时为 `=` 右侧）
    };

    // 一条 mixin 语句的解析结果
    struct MixinStmtInfo
    {
        std::vector<MixinArg> args; // 源码顺序
    };

    // 一条 class 语句的解析结果
    struct ClassStmtInfo
    {
        std::u8string name;              // 类名
        Tokenizer::CodePosition namePosition; // 类名 token 的源码位置
        std::vector<DefItem> specParams; // 类型特化参数（typeArgList；可为空）
        const AST *body = nullptr;       // 类体子块（builtin/classBlock）
    };

    [[noreturn]] inline void classThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position, "class 语句结构非法");
    }

    [[noreturn]] inline void mixinThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position, "mixin 语句结构非法");
    }

    // 语句节点 → 唯一子节点（StmtRule 把 rootNode 的解析结果放进 subNodes[0]）
    inline const AST *classSeqOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 语句节点 → 正文子块（规则 builtin/classBlock）
    inline const AST *classBodyOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &node = std::get<AST>(sub);
            if (defIsRule(node, BUILTIN_RULE_SET, u8"classBlock"))
                return &node;
        }
        return nullptr;
    }

    // 类体子块 → 全部成员语句（源码顺序；含 mixinStmt 与嵌套 classStmt）。
    // 非 AST 子节点（裸 token / 空行）与无操作 `pass` 跳过。
    inline std::vector<const AST *> classMembersOf(const AST *body)
    {
        std::vector<const AST *> out;
        if (body == nullptr)
            return out;
        for (const auto &sub : body->subNodes)
            if (std::holds_alternative<AST>(sub))
            {
                const AST &member = std::get<AST>(sub);
                if (defIsRule(member, BUILTIN_RULE_SET, u8"pass") ||
                    defIsRule(member, IR_RULE_SET, u8"pass"))
                    continue;
                out.push_back(&member);
            }
        return out;
    }

    // 类体里的 mixin 语句（若有）。SemanticCheck 已保证至多一条且在首位。
    inline const AST *classMixinStmtOf(const AST &stmt)
    {
        for (const AST *member : classMembersOf(classBodyOf(stmt)))
            if (defIsRule(*member, BUILTIN_RULE_SET, u8"mixinStmt"))
                return member;
        return nullptr;
    }

    // 形状：[SeqNode{'class' keyword token, Identifier token, 类型参数组}, classBlock]
    //   类型参数组是 RepeatNode 结果：恒占一个 AST 槽，0 次匹配时组内无子节点。
    inline std::optional<ClassStmtInfo> classInfoOf(const AST &stmt)
    {
        if (!defIsRule(stmt, BUILTIN_RULE_SET, u8"classStmt"))
            return std::nullopt;

        ClassStmtInfo info;
        info.body = classBodyOf(stmt);
        if (info.body == nullptr)
            return std::nullopt;

        const AST *root = nullptr;
        for (const auto &sub : stmt.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, BUILTIN_RULE_SET, u8"classBlock"))
                continue;
            root = &part;
            break;
        }
        if (root == nullptr || root->subNodes.size() < 3)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(root->subNodes[0]) ||
            !std::holds_alternative<TokenStream::Token>(root->subNodes[1]))
            return std::nullopt;
        const TokenStream::Token &kw = std::get<TokenStream::Token>(root->subNodes[0]);
        if (kw.type != Tokenizer::TokenType::Word || kw.data != u8"class")
            return std::nullopt;
        info.name = std::get<TokenStream::Token>(root->subNodes[1]).data;
        info.namePosition = std::get<TokenStream::Token>(root->subNodes[1]).position;
        if (info.name.empty())
            return std::nullopt;

        // 类型特化参数组（0 或 1 个 SeqNode{ '{', 载荷, '}' }）——与 defStmt 同款拆法
        if (std::holds_alternative<AST>(root->subNodes[2]))
        {
            const AST &group = std::get<AST>(root->subNodes[2]);
            const AST *brace = nullptr;
            for (const auto &sub : group.subNodes)
                if (std::holds_alternative<AST>(sub))
                    brace = &std::get<AST>(sub); // 组内唯一的 AST = `{ … }` 的 SeqNode
            if (brace != nullptr)
                for (const AST *item : defListItems(defListInner(*brace)))
                {
                    auto parsed = defItemOf(*item);
                    if (!parsed.has_value())
                        return std::nullopt;
                    info.specParams.push_back(std::move(*parsed));
                }
        }
        return info;
    }

    // 形状：[SeqNode{'mixin' keyword token, '(' token, 载荷, ')' token}]
    //   载荷用 defListPayload 的非空核心 + 空分支（`mixin()` 合法），故可直接用
    //   defListItems 拆项。每项是 namedValue 的结果：
    //     `Identifier '=' commonExp` → SeqNode{[名字 token, '=' token, 表达式 AST]}
    //     `commonExp`                → 表达式自身（`=` 不是 commonExp 的运算符，不会误判）
    inline std::optional<MixinStmtInfo> mixinInfoOf(const AST &stmt)
    {
        if (!defIsRule(stmt, BUILTIN_RULE_SET, u8"mixinStmt"))
            return std::nullopt;
        const AST *seq = classSeqOf(stmt);
        if (seq == nullptr || seq->subNodes.size() != 4)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(seq->subNodes[0]) ||
            !std::holds_alternative<TokenStream::Token>(seq->subNodes[1]) ||
            !std::holds_alternative<TokenStream::Token>(seq->subNodes[3]))
            return std::nullopt;
        const TokenStream::Token &kw = std::get<TokenStream::Token>(seq->subNodes[0]);
        if (kw.type != Tokenizer::TokenType::Word || kw.data != u8"mixin")
            return std::nullopt;
        if (!std::holds_alternative<AST>(seq->subNodes[2]))
            return std::nullopt;

        MixinStmtInfo info;
        for (const AST *item : defListItems(&std::get<AST>(seq->subNodes[2])))
        {
            MixinArg arg;
            const bool named = item->subNodes.size() == 3 &&
                               std::holds_alternative<TokenStream::Token>(item->subNodes[0]) &&
                               std::holds_alternative<TokenStream::Token>(item->subNodes[1]) &&
                               std::holds_alternative<AST>(item->subNodes[2]) &&
                               std::get<TokenStream::Token>(item->subNodes[1]).data == u8"=";
            if (named)
            {
                arg.named = true;
                arg.name = std::get<TokenStream::Token>(item->subNodes[0]).data;
                arg.expr = &std::get<AST>(item->subNodes[2]);
            }
            else
            {
                arg.expr = item; // 位置式：整项就是 commonExp 的降级结果
            }
            info.args.push_back(std::move(arg));
        }
        return info;
    }

    // ------------------------------------------------------------------
    // $IR 形状访问器（mlir_exp / mlir_gen 共用）
    // ------------------------------------------------------------------

    inline bool irIsClassNode(const AST &node)
    {
        return defIsRule(node, IR_RULE_SET, u8"class");
    }

    // 该成员节点是否带**类方法**标记（docs/grammar/class.md §6）：
    // `$IR/decorated` 的 subId >= 1 表示分组里出现过内置标记 `@classmethod`。
    // 标记由 decorator.hpp 在分组出口摘出（它不进运行期装饰链），生成阶段据此做
    // **纯编译期**的成员落点判定 —— 类方法 vs 实例方法。
    inline bool irIsClassmethodMarked(const AST &member)
    {
        return defIsRule(member, IR_RULE_SET, u8"decorated") && member.subId >= 1;
    }

    inline const AST *irClassPartOf(const AST &classNode, const std::u8string_view ruleName)
    {
        for (const auto &sub : classNode.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, IR_RULE_SET, ruleName))
                return &part;
        }
        return nullptr;
    }

    // 载荷节点（$IR/class_name）的名字 = 首个裸 token
    inline std::u8string irClassNameOf(const AST &classNode)
    {
        const AST *node = irClassPartOf(classNode, u8"class_name");
        if (node == nullptr)
            return {};
        for (const auto &sub : node->subNodes)
            if (std::holds_alternative<TokenStream::Token>(sub))
                return std::get<TokenStream::Token>(sub).data;
        return {};
    }

    // 类型特化参数载荷（$IR/def_param，subId 0），源码顺序
    inline std::vector<const AST *> irClassSpecParamsOf(const AST &classNode)
    {
        std::vector<const AST *> out;
        const AST *spec = irClassPartOf(classNode, u8"class_spec");
        if (spec == nullptr)
            return out;
        for (const auto &sub : spec->subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, IR_RULE_SET, u8"def_param"))
                out.push_back(&part);
        }
        return out;
    }

    // mixin 实参表达式（$IR/class_mixin 的 AST 子节点），源码顺序
    inline std::vector<const AST *> irClassMixinArgsOf(const AST &classNode)
    {
        std::vector<const AST *> out;
        const AST *mixin = irClassPartOf(classNode, u8"class_mixin");
        if (mixin == nullptr)
            return out;
        for (const auto &sub : mixin->subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    // 类体成员（$IR/class 的 AST 子节点，排除 class_name / class_spec / class_mixin），
    // 源码顺序 —— 已由各自的转换轮次降级为 $IR/var_def / def / enum / interface / class。
    inline std::vector<const AST *> irClassMembersOf(const AST &classNode)
    {
        std::vector<const AST *> out;
        for (const auto &sub : classNode.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, IR_RULE_SET, u8"class_name") ||
                defIsRule(part, IR_RULE_SET, u8"class_spec") ||
                defIsRule(part, IR_RULE_SET, u8"class_mixin") ||
                defIsRule(part, IR_RULE_SET, u8"pass"))
                continue;
            out.push_back(&part);
        }
        return out;
    }

    // 分组 block → $IR/class（compile.hpp 的 category 1 出口调用）。
    // classStmt 的转换轮次早于 builtin/commonBlock，故组内子节点此时已是 $IR/class。
    inline AST irMakeClassFromGroup(const AST &group)
    {
        const AST *classNode = nullptr;
        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (!irIsClassNode(part))
                continue;
            if (classNode != nullptr)
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载一条 class 语句（docs/grammar/class.md §1）");
            classNode = &part;
        }
        if (classNode == nullptr)
            throw error(*group.filename, group.position,
                        "分组 block（category = " + std::to_string(group.subId) +
                            "）缺少 class 语句（docs/grammar/class.md §1）");
        AST out = *classNode;
        out.parent = nullptr; // 父链由后续 linkParents 重建
        return out;
    }

    // 类体里也要能写装饰器（`@classmethod` 等，docs/grammar/class.md §6）。
    // 但 `decoratorStmt` 必须在 initClassStmt **之后**才注册：注册更晚 → SyntaxConvert
    // 应用更早，才能保证 classStmt 组装 `$IR/class` 时类体成员已经是 `$IR/decorator`
    // （否则装饰器链会在 `$IR/class` 之外另起一组，落点全错）。
    // 故由装配方在 initDecoratorStmt 之后调用本函数，把该规则对象追加进 classBlock。
    // 未找到（装配顺序不符）时静默返回：类体只是不支持装饰器，不影响其它文法。
    inline void classAttachDecoratorStmt(BlockRule::Ptr &commonBlock, BlockRule::Ptr &classBlock)
    {
        if (classBlock == nullptr)
            return;
        for (const auto &rule : commonBlock->subRules)
        {
            if (rule == nullptr)
                continue;
            if (std::u8string_view(std::get<0>(rule->rule)) !=
                std::u8string_view(BUILTIN_RULE_SET))
                continue;
            if (std::u8string_view(std::get<1>(rule->rule)) != u8"decoratorStmt")
                continue;
            classBlock->subRules.push_back(rule);
            return;
        }
    }

    // ------------------------------------------------------------------
    // 装配入口（compile.hpp ctor 与 test/grammar_test_util.hpp 双点同步）
    // ------------------------------------------------------------------
    //
    // 返回值 = 新建的 classBlock（调用方负责注册进语法解释环境的 block 表）；
    // 文法测试只消费语句规则，可忽略返回值。
    inline BlockRule::Ptr initClassStmt(BlockRule::Ptr &commonBlock,
                                        const Expression::Ptr &commonExp,
                                        std::shared_ptr<std::set<std::u8string>> &keywords,
                                        std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"class"); // 保留关键字（不再可能是标识符）
        keywords->insert(u8"mixin");

        // 约束表达式：commonExp 去掉 Range（`:` 归语句块，与 def / interface 同一判据）
        const Expression::Ptr condExp = makeCondExp(commonExp);

        // ---- mixinStmt：Keyword("mixin") + '(' + 载荷 + ')' ----
        // 载荷 = namedValue 列表（非空核心 + 空分支）：与 exp.hpp 的 namedList 同构，
        // 但项间/末尾都**不接受**尾逗号（产生式里就没有 `','?`）。
        // namedValue 必须在本地重建：exp.hpp 里的那份是 initExp 的局部变量。
        const SelectNode namedValue{{
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"="},
                commonExp,
            }},
            commonExp,
        }};
        const SeqNode mixinPayload{{
            namedValue,
            RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                    namedValue,
                }},
                0, std::string::npos},
        }};
        auto mixinStmt = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"mixinStmt"},
            0, // category = 0：不参与分组（可待在类体首条而不与 category 1 抢组）
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"mixin"},
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                SelectNode{{
                    mixinPayload,
                    SeqNode{{}}, // 空列表 `mixin()`
                }},
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
            }},
            nullptr);
        mixinStmt->attr = StmtAttr{
            /*category=*/0, /*head=*/true, /*next=*/true, /*tail=*/false, /*tailable=*/true};

        // ---- classBlock：复用 commonBlock 已注册的成员语句规则 ----
        // **专用 block**：不装配 expression-stmt → 类体内的非成员语句在解析期即
        // `block parse failed.`（与 enumBlock / interfaceBlock 同一纪律）。
        // defStmt 的 subBlock 仍是 commonBlock（方法体可以是任意语句），classStmt 的
        // subBlock 是 classBlock 自身（类可以嵌套定义）。
        auto classBlock = std::make_shared<BlockRule>(BlockRule{});
        classBlock->rule = RuleKey{std::u8string(BUILTIN_RULE_SET), u8"classBlock"};
        classBlock->requireNonEmpty = true; // 可以只有 pass，但不能没有任何语句

        auto findStmtRule = [&commonBlock](const std::u8string_view name) -> StmtRule::Ptr {
            for (const auto &rule : commonBlock->subRules)
                if (rule != nullptr && std::u8string_view(std::get<0>(rule->rule)) ==
                                           std::u8string_view(BUILTIN_RULE_SET) &&
                    std::u8string_view(std::get<1>(rule->rule)) == name)
                    return rule;
            return nullptr;
        };
        // 按注册顺序追加；BlockRule::parse 逆序尝试，故最后追加的最先匹配。
        static constexpr std::array<std::u8string_view, 5> memberRules{
            u8"interfaceStmt", u8"enumStmt", u8"defStmt", u8"constStmt", u8"letStmt"};
        for (const std::u8string_view name : memberRules)
        {
            StmtRule::Ptr rule = findStmtRule(name);
            if (rule != nullptr)
                classBlock->subRules.push_back(rule);
        }
        // 类体里的无操作占位：复用 commonBlock 的 pass 规则，BlockCategory 前移除。
        if (StmtRule::Ptr passRule = findStmtRule(u8"pass"))
            classBlock->subRules.push_back(passRule);
        classBlock->subRules.push_back(mixinStmt);

        // ---- classStmt：Keyword("class") + Identifier() + typeArgList(0, 1) ----
        auto typeArgList = defMakeList(condExp, u8"{", u8"}");
        auto classStmt = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"classStmt"},
            1, // category = 1（与 def / enum / interface 同组号，靠 tail 各自收尾）
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"class"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                RepeatNode{typeArgList, 0, 1},
            }},
            classBlock); // 缩进子块 = 类体
        classStmt->attr = StmtAttr{
            /*category=*/1, /*head=*/true, /*next=*/true, /*tail=*/true, /*tailable=*/true};
        // classStmt 必须进 classBlock 之后追加（嵌套类），再进 commonBlock。
        classBlock->subRules.push_back(classStmt);
        commonBlock->subRules.push_back(classStmt);

        // ---- SemanticCheck：结构校验 + mixin 位置 + 名字唯一性 ----
        auto classSemanticCheck = [](CompileContext &, AST &node) {
            auto info = classInfoOf(node);
            if (!info.has_value())
                classThrowBadShape(node);

            // mixin 至多一次且必须是类体**第一条**（class.md §2.1）。
            // 本阶段早于 BlockCategory，类体子节点还是原始语句，兄弟扫描有效。
            bool seenOther = false;
            bool seenMixin = false;
            for (const AST *member : classMembersOf(info->body))
            {
                if (defIsRule(*member, BUILTIN_RULE_SET, u8"mixinStmt"))
                {
                    if (seenMixin)
                        throw error(*member->filename, member->position,
                                    "mixin 在类体中至多出现一次（docs/grammar/class.md §2）");
                    if (seenOther)
                        throw error(*member->filename, member->position,
                                    "mixin 必须是类体的第一条语句（docs/grammar/class.md §2）");
                    seenMixin = true;
                    // 实参必须是位置式（产生式接受 namedValue，语义层拒绝具名写法）
                    auto mixinInfo = mixinInfoOf(*member);
                    if (!mixinInfo.has_value())
                        mixinThrowBadShape(*member);
                    for (const MixinArg &arg : mixinInfo->args)
                        if (arg.named)
                            throw error(*member->filename, member->position,
                                        "mixin 只接受位置实参（docs/grammar/class.md §2）");
                    continue;
                }
                seenOther = true;
            }

            // 同名成员在类体内不得重复（类体是一个独立命名空间，见生成阶段的成员表）
            std::set<std::u8string> memberNames;
            for (const AST *member : classMembersOf(info->body))
            {
                std::u8string name;
                const std::u8string &ruleName = std::get<1>(member->rule);
                if (std::get<0>(member->rule) != BUILTIN_RULE_SET)
                    continue;
                if (ruleName == u8"defStmt")
                {
                    auto other = defInfoOf(*member);
                    if (other.has_value())
                        name = other->name;
                }
                else if (ruleName == u8"enumStmt")
                {
                    auto other = enumInfoOf(*member);
                    if (other.has_value())
                        name = other->name;
                }
                else if (ruleName == u8"interfaceStmt")
                {
                    auto other = interfaceInfoOf(*member);
                    if (other.has_value())
                        name = other->name;
                }
                else if (ruleName == u8"classStmt")
                {
                    auto other = classInfoOf(*member);
                    if (other.has_value())
                        name = other->name;
                }
                else if (ruleName == u8"letStmt" || ruleName == u8"constStmt")
                {
                    auto other = varStmtInfo(*member);
                    if (other.has_value())
                        name = other->name;
                }
                else
                {
                    continue;
                }
                if (name.empty())
                    continue;
                if (!memberNames.insert(name).second)
                    throw error(*member->filename, member->position,
                                "类成员重复：" + std::string(name.begin(), name.end()) +
                                    "（docs/grammar/class.md §2）");
            }

            // 类名唯一性：BlockCategory 分组先于 VarRegister，分组后兄弟扫描失效，
            // 故必须在本阶段做（与 def / enum / interface 同款）。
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
                    else if (otherName == u8"interfaceStmt")
                    {
                        auto otherInfo = interfaceInfoOf(other);
                        if (!otherInfo.has_value())
                            continue;
                        declared = otherInfo->name;
                    }
                    else if (otherName == u8"classStmt")
                    {
                        auto otherInfo = classInfoOf(other);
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

        // ---- VarRegister：类名以 **const** 登记进模块根 scope ----
        auto classRegister = [](CompileContext &ctx, AST &node) {
            auto info = classInfoOf(node);
            if (!info.has_value())
                classThrowBadShape(node);
            if (node.parent == nullptr ||
                node.parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"})
                return;
            // 模块根：文件根 block（含 BlockCategory 的 category=1 分组）的语句与
            // import 绑定共用同一个模块 closure（var.md §2）
            if (!importIsModuleRootStmt(node))
                return; // 嵌套 block：只落栈帧，与模块 closure 不同域
            ImportState &state = *importStateOf(ctx);
            const bool exists =
                std::any_of(state.rootScope.begin(), state.rootScope.end(),
                            [&info](const ScopeEntry &e) { return e.name == info->name; });
            if (!exists)
                state.rootScope.push_back(ScopeEntry{info->name, /*isConst=*/true, node.rule});
        };

        // ---- SyntaxConvert（mixinStmt）→ $IR/class_mixin ----
        // 本规则**先于** classStmt 注册 → SyntaxConvert 应用更早，于是 classStmt
        // 组装 $IR/class 时组内已是 $IR/class_mixin。
        auto mixinSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = mixinInfoOf(node);
            if (!info.has_value())
                mixinThrowBadShape(node);
            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"class_mixin"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            for (const MixinArg &arg : info->args)
            {
                // 实参按表达式规整后直接作为 $IR/class_mixin 的子节点（不再包一层载荷）
                AST copied = *arg.expr;
                copied.parent = nullptr; // 父链由后续 linkParents 重建
                normalizeCommonExpVarLike(copied);
                normalizeRefExp(copied);
                ir.subNodes.push_back(std::move(copied));
            }
            return {std::move(ir)};
        };

        // ---- SyntaxConvert（classStmt）→ $IR/class ----
        auto classSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = classInfoOf(node);
            if (!info.has_value())
                classThrowBadShape(node);

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"class"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            ir.subNodes.push_back(defMakeNameNode(u8"class_name", node, info->name, info->namePosition));

            // 类型特化参数：与 $IR/def 的参数载荷同形（$IR/def_param，subId 0）
            if (!info->specParams.empty())
            {
                AST spec;
                spec.rule = RuleKey{std::u8string(IR_RULE_SET), u8"class_spec"};
                spec.subId = 0;
                spec.filename = node.filename;
                spec.position = node.position;
                for (const DefItem &item : info->specParams)
                    spec.subNodes.push_back(defMakeParamNode(item, 0, node));
                ir.subNodes.push_back(std::move(spec));
            }

            // 类体成员按源码顺序透传：mixin 已是 $IR/class_mixin，其余成员在各自的
            // 转换轮次（let/const/def/enum/interface/class）就地降级为 $IR/... 节点。
            for (const AST *member : classMembersOf(info->body))
            {
                AST copied = *member;
                copied.parent = nullptr;
                ir.subNodes.push_back(std::move(copied));
            }
            return {std::move(ir)};
        };

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"mixinStmt"},
            std::nullopt,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            mixinSyntaxConvert,
        });
        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"classStmt"},
            classSemanticCheck,
            std::nullopt,
            classRegister,
            std::nullopt,
            classSyntaxConvert,
        });

        return classBlock;
    }
} // namespace biuc

#endif // BIUC_CLASS_HPP
