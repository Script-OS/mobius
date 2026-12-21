#ifndef BIUC_INTERFACE_HPP
#define BIUC_INTERFACE_HPP

// interface 定义语句（docs/grammar/interface.md）与 interface 专用 block 类别。
//
// 三条内置语法条目（macro 表示法，见 docs/grammar/interface.md §1 与 macro.md §2；
// RuleKey 第二段 == 产生式名）：
//   macro block interfaceBlock
//   macro stmt iVar  None (Keyword("let") | Keyword("const")) + Identifier() + Symbol(":") + commonExp
//   macro block interfaceBlock + iVar
//   macro stmt iFunc None Keyword("def") + Identifier() + argList + Symbol("->") + commonExp
//   macro block interfaceBlock + iFunc
//   macro stmt interfaceStmt interfaceBlock Keyword("interface") + Identifier()
//
// 五点语义（interface.md §1/§3/§5）：
//   ① **interfaceBlock 是第三个内置 block**，只装配 iVar / iFunc，**不配置**默认的
//      expression 规则 —— 「interface 的 block 中仅能定义接口成员」因此由
//      BlockRule::parse 自动保证：逐句逆序尝试 subRules，非成员一律
//      `block parse failed.`（parser.cpp），不需要任何额外校验代码。
//   ② `iVar` = 属性成员：`let` / `const` + 名 + `:` + 类型约束。**`let` / `const` 有真实
//      编码**：运行期接口描述表的成员槽是 `biu_field`，tag 位即「只读性」
//      （`const` → FIELD_TAG_CONST、`let` → FIELD_TAG_COMMON，interface.md §5）。
//   ③ `iFunc` = 方法成员：`def 名 (参数列表) -> 返回约束` —— 参数表直接复用 def.hpp 的
//      defArgItemNode / defListPayload / defMakeList（与 `defStmt` 共用同一份文法，不会在两处
//      漂移），但与 `defStmt` 有四处**刻意的差别**：
//        * **没有类型特化参数**（`def m{T: Any}() -> Any` 在解析期即失败）；
//        * **参数不接受默认值**（参数表用 allowDefault = false 装配 →
//          `def m(a: Int = 1) -> Any` 在解析期即失败）；
//        * **参数不接受尾逗号**（`def m(a: Int,) -> Any` 同样解析期即失败）—— 这条与
//          `defStmt` 一致（defListPayload 本就没有尾逗号节点，见 def.md §1）；
//        * **没有函数体**（第二栏 `None`）—— `def m() -> Any:` + 缩进体必然
//          `block parse failed.`。接口方法只有签名。
//      运行期接口描述表的方法成员约束槽仍写**返回类型**；值参数在代码生成时求值并装入
//      接口对象的**方法签名表**（body[2]，按成员索引对齐；属性槽 NULL），供实例级完整
//      签名判定使用。`->` 之后的返回约束仍进描述表（interface.md §2/§5）。
//   ④ 分组属性 {category=1, head, next, tail, tailable 全 true} → **每条 interface 自成
//      一组**（与 def / enum 同组号但互不合并）；分组出口按唯一子节点的规则分派
//      （compile.hpp 的 commonBlock SyntaxConvert，interface.md §4）。
//   ⑤ 运行期语义：在当前词法上下文中**创建一个类型对象**并绑定为 **const** 变量。
//      对象形状与 builtin 的接口对象同构：`type → builtin.Interface`、
//      `extendType = BIU_INTERFACE_EXTEND_TYPE`、`body[0]` = 名、`body[1]` = 描述表
//      （biu_tuple，2 倍数：成员名 + biu_field(约束, 可读写性 tag)）、`body[2]` = 方法
//      参数签名表（与成员索引对齐：属性 NULL / 方法参数描述表）。
//      构造原语 `biu_interface_new`（ops.h §15）；三种落点与 let/const/def 一致。
//
// 装配入口 initInterfaceStmt 在 CompileContext::CompileContext 中于 initEnumStmt
// **之后**调用：BlockRule::parse 按子规则**逆序**匹配，故 interface 语句最先被尝试；
// 首 token 是保留关键字 `interface`，与任何既有语句规则都不重叠。
// 它**返回** interfaceBlock 供调用方注册进语法解释环境的 block 表（ctx.blocks）。
// test/grammar_test_util.hpp 的 makeStandardBlock 同步调用（装配双点纪律）。
//
// 三阶段回调（docs/compile.md §5）：
//   * SemanticCheck —— 结构校验 + 成员名唯一 + **名字唯一性**（必须在本阶段做：
//     BlockCategory 分组发生在 VarRegister 之前，分组后兄弟扫描已看不到相邻语句，
//     与 def.hpp / enum.hpp 同一理由）。
//   * VarRegister  —— 名字以 **const** 登记进模块根 scope（仅模块根；嵌套 block 只落栈帧）。
//   * SyntaxConvert —— 就地转换为 $IR/interface + 载荷（返回 1 个节点 → 原位替换）。

#include "def.hpp"   // defIsRule / defMakeNameNode / defMakeExprNode / defInfoOf
#include "enum.hpp"  // enumInfoOf（名字唯一性跨规则比对）
#include "import.hpp"
#include "parser.hpp"
#include "transform.hpp"
#include "var.hpp" // varStmtInfo（名字唯一性跨规则比对）

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace biuc
{
    struct CompileContext; // 完整定义见 compile.hpp

    // 一个接口成员（源码顺序）。
    struct InterfaceMember
    {
        bool isFunc = false;  // false = iVar（属性）/ true = iFunc（方法）
        bool isConst = false; // iVar：`const` → true / `let` → false；iFunc 恒 true
        std::u8string name;
        Tokenizer::CodePosition namePosition; // 成员名 token 的源码位置
        // iVar：类型约束表达式；iFunc：**返回**约束表达式（唯一进入描述表的约束）
        const AST *constraint = nullptr;
        // iFunc：值参数（argList），源码顺序。与 $IR/def 的参数载荷**完全同形**
        // （DefItem = 名字 / 约束 / 默认值）；代码生成会把名字 / 约束求值进 body[2] 的
        // 方法签名表（返回约束仍在描述表）。
        // **没有类型特化参数**（产生式里没有 typeArgList）；
        // **defaultExpr 恒为 nullptr** —— 参数不接受默认值，文法层就拒绝（interface.md §1）。
        std::vector<DefItem> params;
    };

    // 一条 interface 语句的解析结果。
    struct InterfaceStmtInfo
    {
        std::u8string name;                  // interface 名
        Tokenizer::CodePosition namePosition; // interface 名 token 的源码位置
        std::vector<InterfaceMember> members; // 成员（源码顺序）
    };

    [[noreturn]] inline void interfaceThrowBadShape(const AST &stmt)
    {
        throw error(*stmt.filename, stmt.position, "interface 语句结构非法");
    }

    // 语句节点 → 唯一子节点（StmtRule 把 rootNode 的解析结果放进 subNodes[0]）
    inline const AST *interfaceSeqOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 语句节点 → 正文子块（规则 builtin/interfaceBlock）
    inline const AST *interfaceBodyOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &node = std::get<AST>(sub);
            if (defIsRule(node, BUILTIN_RULE_SET, u8"interfaceBlock"))
                return &node;
        }
        return nullptr;
    }

    // 一个成员项（iVar / iFunc）→ InterfaceMember。形状不完整 → nullopt。
    //   iVar 根 SeqNode：[kw token(let|const), name token, ':' token, 类型约束 AST]
    //   iFunc 根 SeqNode：[def token, name token, argList AST, '->' token, 返回约束 AST]
    //     参数列表用 defListItems 拆项、defItemOf 取名字/约束（与 defStmt 同款）。
    //     列表载荷只有 2 个节点（首项 / (',' 项)* 重复）——**没有尾逗号节点**，
    //     `def m(a: Int,) -> Any` 在解析期即失败（interface.md §1.2）。
    //     每个参数项只有 2 个子节点（名字 / 约束组）——**没有默认值组**，故 defaultExpr
    //     恒为 nullptr（interface.md §1.2/§3.6）。
    inline bool interfaceMemberOf(const AST &item, InterfaceMember &out)
    {
        const bool isVar = defIsRule(item, BUILTIN_RULE_SET, u8"iVar");
        const bool isFunc = defIsRule(item, BUILTIN_RULE_SET, u8"iFunc");
        if (!isVar && !isFunc)
            return false;

        const AST *seq = interfaceSeqOf(item);
        if (seq == nullptr)
            return false;

        auto tokenAt = [seq](size_t i) -> const TokenStream::Token * {
            if (i >= seq->subNodes.size() || !std::holds_alternative<TokenStream::Token>(seq->subNodes[i]))
                return nullptr;
            return &std::get<TokenStream::Token>(seq->subNodes[i]);
        };
        auto isWord = [](const TokenStream::Token *t) {
            return t != nullptr && t->type == Tokenizer::TokenType::Word;
        };
        auto isSymbol = [](const TokenStream::Token *t, const char8_t *glyph) {
            return t != nullptr && t->type == Tokenizer::TokenType::Symbol && t->data == glyph;
        };

        out = InterfaceMember{};
        out.isFunc = isFunc;

        if (isVar)
        {
            if (seq->subNodes.size() != 4)
                return false;
            const TokenStream::Token *kw = tokenAt(0);
            if (!isWord(kw) || (kw->data != u8"let" && kw->data != u8"const"))
                return false;
            const TokenStream::Token *name = tokenAt(1);
            if (!isWord(name) || name->data.empty())
                return false;
            if (!isSymbol(tokenAt(2), u8":"))
                return false;
            if (!std::holds_alternative<AST>(seq->subNodes[3]))
                return false;
            out.isConst = (kw->data == u8"const");
            out.name = name->data;
            out.namePosition = name->position;
            out.constraint = &std::get<AST>(seq->subNodes[3]);
            return true;
        }

        // iFunc = `def 名 (参数列表) -> 返回约束`（**没有类型特化参数**、没有函数体）
        if (seq->subNodes.size() != 5)
            return false;
        const TokenStream::Token *defKw = tokenAt(0);
        if (!isWord(defKw) || defKw->data != u8"def")
            return false;
        const TokenStream::Token *name = tokenAt(1);
        if (!isWord(name) || name->data.empty())
            return false;
        if (!std::holds_alternative<AST>(seq->subNodes[2])) // 参数列表 `( … )`
            return false;
        if (!isSymbol(tokenAt(3), u8"->"))
            return false;
        if (!std::holds_alternative<AST>(seq->subNodes[4])) // 返回约束
            return false;
        out.isConst = true; // 方法不是可写成员（与 builtin 的接口描述表一致）
        out.name = name->data;
        out.namePosition = name->position;

        // 参数列表（SeqNode{ '(', 载荷, ')' }）
        for (const AST *item : defListItems(defListInner(std::get<AST>(seq->subNodes[2]))))
        {
            auto parsed = defItemOf(*item);
            if (!parsed.has_value())
                return false;
            out.params.push_back(std::move(*parsed));
        }
        out.constraint = &std::get<AST>(seq->subNodes[4]);
        return true;
    }

    inline std::optional<InterfaceStmtInfo> interfaceInfoOf(const AST &stmt)
    {
        if (!defIsRule(stmt, BUILTIN_RULE_SET, u8"interfaceStmt"))
            return std::nullopt;

        const AST *seq = interfaceSeqOf(stmt);
        if (seq == nullptr || seq->subNodes.size() != 2)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(seq->subNodes[0]) ||
            !std::holds_alternative<TokenStream::Token>(seq->subNodes[1]))
            return std::nullopt;

        const TokenStream::Token &kw = std::get<TokenStream::Token>(seq->subNodes[0]);
        if (kw.type != Tokenizer::TokenType::Word || kw.subtype != KeywordTokenId ||
            kw.data != u8"interface")
            return std::nullopt;

        const TokenStream::Token &nameToken = std::get<TokenStream::Token>(seq->subNodes[1]);
        if (nameToken.type != Tokenizer::TokenType::Word ||
            nameToken.subtype != IdentifierTokenId || nameToken.data.empty())
            return std::nullopt;

        InterfaceStmtInfo info;
        info.name = nameToken.data;
        info.namePosition = nameToken.position;

        const AST *body = interfaceBodyOf(stmt);
        if (body == nullptr)
            return std::nullopt; // 缺子块（文法已保证有，此处为防御）
        for (const auto &sub : body->subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                return std::nullopt; // interfaceBlock 只产出语句 AST
            InterfaceMember member;
            if (!interfaceMemberOf(std::get<AST>(sub), member))
                return std::nullopt;
            info.members.push_back(std::move(member));
        }
        return info;
    }

    // ---- $IR 形状访问器（mlir_exp / mlir_gen 共用）----

    inline bool irIsInterfaceNode(const AST &node)
    {
        return defIsRule(node, IR_RULE_SET, u8"interface");
    }

    inline const AST *irInterfacePartOf(const AST &interfaceNode, const std::u8string_view ruleName)
    {
        for (const auto &sub : interfaceNode.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (defIsRule(part, IR_RULE_SET, ruleName))
                return &part;
        }
        return nullptr;
    }

    // 载荷节点（$IR/interface_name / $IR/interface_member_name）的名字 = 首个裸 token
    inline std::u8string irInterfacePayloadNameOf(const AST &payload)
    {
        for (const auto &sub : payload.subNodes)
            if (std::holds_alternative<TokenStream::Token>(sub))
                return std::get<TokenStream::Token>(sub).data;
        return {};
    }

    inline std::u8string irInterfaceNameOf(const AST &interfaceNode)
    {
        const AST *node = irInterfacePartOf(interfaceNode, u8"interface_name");
        if (node == nullptr)
            return {};
        return irInterfacePayloadNameOf(*node);
    }

    // 成员节点（$IR/interface_member，源码顺序）
    inline std::vector<const AST *> irInterfaceMembersOf(const AST &interfaceNode)
    {
        std::vector<const AST *> out;
        for (const auto &sub : interfaceNode.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (!defIsRule(part, IR_RULE_SET, u8"interface_member"))
                continue;
            out.push_back(&part);
        }
        return out;
    }

    // subId：0 = iVar（属性）/ 1 = iFunc（方法）
    inline bool irInterfaceMemberIsFunc(const AST &member)
    {
        return member.subId >= 1;
    }

    // 成员是否只读：iFunc 恒 true（方法不是可写成员，与 builtin 的既有约定一致）；
    // iVar 读 $IR/interface_member_tag 的 subId（0 = let 可写 / 1 = const 只读）。
    inline bool irInterfaceMemberIsConst(const AST &member)
    {
        if (irInterfaceMemberIsFunc(member))
            return true;
        const AST *tag = irInterfacePartOf(member, u8"interface_member_tag");
        return tag != nullptr && tag->subId >= 1;
    }

    inline std::u8string irInterfaceMemberNameOf(const AST &member)
    {
        const AST *node = irInterfacePartOf(member, u8"interface_member_name");
        if (node == nullptr)
            return {};
        return irInterfacePayloadNameOf(*node);
    }

    // 载荷节点 → 组内表达式（$IR/… 的子节点[0] 即表达式 AST）
    inline const AST *irPayloadExpressionOf(const AST *payload)
    {
        if (payload == nullptr || payload->subNodes.empty())
            return nullptr;
        if (!std::holds_alternative<AST>(payload->subNodes[0]))
            return nullptr;
        return &std::get<AST>(payload->subNodes[0]);
    }

    // 成员的约束表达式：iVar 取 $IR/interface_member_type、iFunc 取
    // $IR/interface_member_ret（**返回**约束，interface.md §2/§5）
    inline const AST *irInterfaceMemberConstraintOf(const AST &member)
    {
        const AST *payload = irInterfacePartOf(
            member, irInterfaceMemberIsFunc(member) ? u8"interface_member_ret"
                                                   : u8"interface_member_type");
        return irPayloadExpressionOf(payload);
    }

    // iFunc 的两类参数（类型特化参数 / 值参数）由 $IR/def_param 承载（subId 0 / 1），
    // 与 $IR/def 的参数载荷**完全同形** —— 读取一律用 def.hpp 的 irDefParamsOf /
    // irDefParamNameOf / irDefExprOf，本头不再提供并行访问器。

    // 分组 block → $IR/interface（compile.hpp 的 builtin/commonBlock syntaxConvert 调用）。
    // category = 1 且 tail = true → 分组恒为**单条** interface，故只做展平：取唯一的
    // $IR/interface 子节点返回（不引入额外包装节点，interface.md §2）。
    // category 1 同时容纳 defStmt / enumStmt，故此处只接受 interface。
    inline AST irMakeInterfaceFromGroup(const AST &group)
    {
        const AST *interfaceNode = nullptr;
        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &part = std::get<AST>(sub);
            if (interfaceNode != nullptr)
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载一条 interface 语句（docs/grammar/interface.md §2）");
            if (!irIsInterfaceNode(part))
                throw error(*part.filename, part.position,
                            "分组 block（category = " + std::to_string(group.subId) +
                                "）只能承载 def / enum / interface 语句"
                                "（docs/grammar/interface.md §2），实际为：" +
                                std::string(std::get<1>(part.rule).begin(), std::get<1>(part.rule).end()));
            interfaceNode = &part;
        }
        if (interfaceNode == nullptr)
            throw error(*group.filename, group.position,
                        "分组 block（category = " + std::to_string(group.subId) +
                            "）缺少 interface 语句（docs/grammar/interface.md §2）");
        AST out = *interfaceNode;
        out.parent = nullptr; // 父链由后续 linkParents 重建
        return out;
    }

    // ---- 装配入口（compile.hpp ctor 与 test/grammar_test_util.hpp 双点同步）----
    //
    // 返回值 = 新建的 interfaceBlock（调用方负责注册进语法解释环境的 block 表）；
    // 文法测试只消费语句规则，可忽略返回值。
    inline BlockRule::Ptr initInterfaceStmt(BlockRule::Ptr &commonBlock,
                                            const Expression::Ptr &commonExp,
                                            std::shared_ptr<std::set<std::u8string>> &keywords,
                                            std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"interface"); // 保留关键字（不再可能是标识符）

        // macro stmt iVar None (Keyword("let") | Keyword("const")) + Identifier()
        //                      + Symbol(":") + commonExp
        //   第二栏 None → subBlock = nullptr（行尾即结束）；根节点 4 个元素：
        //   关键字 token / 名字 token / ':' token / 类型约束表达式。
        auto iVar = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"iVar"},
            0, // category = 0：不参与分组
            SeqNode{{
                SelectNode{{
                    TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"let"},
                    TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"const"},
                }},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8":"},
                commonExp,
            }},
            nullptr);

        // 参数表：argItem / 列表载荷 / 列表体由 def.hpp 的 builder 提供 —— 与 defStmt
        // **共用同一份文法**，两处不会漂移。参数里的 `:` / `=` 必须是语句级符号，
        // 故用 condExp（commonExp 去掉 Range）。
        // **allowDefault = false**：接口方法的参数**不接受默认值**，argItem 只有
        // 「名字 + `:` 约束」两个子节点 —— 写了 `= 值` 在解析期即 `block parse failed.`。
        const Expression::Ptr condExp = makeCondExp(commonExp);
        auto argList = defMakeList(condExp, u8"(", u8")", /*allowDefault=*/false);

        // macro stmt iFunc None Keyword("def") + Identifier() + argList + Symbol("->") + commonExp
        //   与 defStmt 的参数表同形，但有三处**刻意的差别**：**没有类型特化参数**、
        //   **参数不接受默认值**、**没有函数体**（第二栏 None）—— 接口方法只有签名，
        //   `def m() -> Any:` + 缩进体
        //   在 interfaceBlock 里必然 `block parse failed.`。
        //   返回约束按产生式用 commonExp 原文（无子块 → 不必把 `:` 让给语句块）。
        auto iFunc = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"iFunc"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"def"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                argList,
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"->"},
                commonExp,
            }},
            nullptr);

        // macro block interfaceBlock + iVar / iFunc
        //   interfaceBlock 的语句集**只有** iVar 与 iFunc —— 不装配 expression-stmt，
        //   因此 interface 的 block 中只可能出现接口成员（block parse failed.）。
        //   逆序匹配：iFunc（`def` 关键字起首）先试，iVar（`let` / `const` 关键字起首）后试；
        //   三者词形互不相同，无歧义。
        auto interfaceBlock = std::make_shared<BlockRule>(BlockRule{iVar, iFunc});
        interfaceBlock->rule = RuleKey{std::u8string(BUILTIN_RULE_SET), u8"interfaceBlock"};

        // macro stmt interfaceStmt interfaceBlock Keyword("interface") + Identifier()
        auto interfaceStmt = std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"interfaceStmt"},
            1, // category = 1（与 defStmt / enumStmt 同组号，靠 tail 各自收尾）
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"interface"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            }},
            interfaceBlock);
        interfaceStmt->attr = StmtAttr{
            /*category=*/1, /*head=*/true, /*next=*/true, /*tail=*/true, /*tailable=*/true};
        commonBlock->subRules.push_back(interfaceStmt);

        // ---- SemanticCheck：结构校验 + 成员名唯一 + 名字唯一性 ----
        auto interfaceSemanticCheck = [](CompileContext &, AST &node) {
            auto info = interfaceInfoOf(node);
            if (!info.has_value())
                interfaceThrowBadShape(node);

            // 成员名唯一（iVar 与 iFunc 共用同一命名空间：描述表按名定位，重名无法区分）
            for (size_t i = 0; i < info->members.size(); ++i)
                for (size_t j = i + 1; j < info->members.size(); ++j)
                    if (info->members[i].name == info->members[j].name)
                        throw error(*node.filename, node.position,
                                    "接口成员重复：" +
                                        std::string(info->members[i].name.begin(),
                                                    info->members[i].name.end()));

            // 参数默认值**不需要在这里检查**：iFunc 的参数表用 allowDefault = false 装配
            // （见 initInterfaceStmt），`def m(a: Int = 1) -> Any` 在解析期就被
            // `block parse failed.` 拒掉，根本到不了语义检查。

            // 名字唯一性必须在**本阶段**做：BlockCategory 分组先于 VarRegister 执行，
            // 分组后每条 def / enum / interface 各自成组，兄弟扫描再也看不到相邻语句。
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

        // ---- VarRegister：把 interface 名登记进模块根 scope（**const** 变量）----
        auto interfaceRegister = [](CompileContext &ctx, AST &node) {
            auto info = interfaceInfoOf(node);
            if (!info.has_value())
                interfaceThrowBadShape(node);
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

        // ---- SyntaxConvert：语句 → $IR/interface（返回 1 个节点 → 原位置替换）----
        //   $IR/interface { $IR/interface_name, $IR/interface_member… }（不保留块包裹节点）
        auto interfaceSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = interfaceInfoOf(node);
            if (!info.has_value())
                interfaceThrowBadShape(node);

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"interface"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            ir.subNodes.push_back(
                defMakeNameNode(u8"interface_name", node, info->name, info->namePosition));
            for (const InterfaceMember &member : info->members)
            {
                AST memberNode;
                memberNode.rule = RuleKey{std::u8string(IR_RULE_SET), u8"interface_member"};
                memberNode.subId = member.isFunc ? 1 : 0;
                memberNode.filename = node.filename;
                memberNode.position = node.position;
                memberNode.subNodes.push_back(
                    defMakeNameNode(u8"interface_member_name", node, member.name, member.namePosition));
                if (member.isFunc)
                {
                    // 参数与 $IR/def 的参数载荷**完全同形**（defMakeParamNode → $IR/def_param，
                    // subId 1 = 值参数；iFunc 没有类型特化参数）。代码生成据此求值并构造
                    // 方法参数签名表（body[2]）；描述表只存方法返回约束。
                    for (const DefItem &item : member.params)
                        memberNode.subNodes.push_back(defMakeParamNode(item, 1, node));
                    // 返回约束 = 描述表里该成员的约束槽
                    memberNode.subNodes.push_back(
                        defMakeExprNode(u8"interface_member_ret", *member.constraint));
                }
                else
                {
                    // 可读写性载荷：subId 0 = let（可写）/ 1 = const（只读）。
                    // 代码生成据此构造 constMask（interface.md §2/§5）。
                    AST tag;
                    tag.rule = RuleKey{std::u8string(IR_RULE_SET), u8"interface_member_tag"};
                    tag.subId = member.isConst ? 1 : 0;
                    tag.filename = node.filename;
                    tag.position = node.position;
                    memberNode.subNodes.push_back(std::move(tag));
                    memberNode.subNodes.push_back(
                        defMakeExprNode(u8"interface_member_type", *member.constraint));
                }
                ir.subNodes.push_back(std::move(memberNode));
            }
            return {std::move(ir)};
        };

        transforms.push_back(TransformRule{
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"interfaceStmt"},
            interfaceSemanticCheck,
            std::nullopt,
            interfaceRegister,
            std::nullopt,
            interfaceSyntaxConvert,
        });

        return interfaceBlock;
    }
} // namespace biuc

#endif // BIUC_INTERFACE_HPP
