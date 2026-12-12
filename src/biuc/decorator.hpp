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

#include "def.hpp"     // irDefParamsOf / irDefExprOf（@op 的参数个数 / Self 约束校验）
#include "exp.hpp"     // normalizeCommonExpVarLike（VarLike 节点规整）
#include "op.hpp"      // @op(Operator.<名>) 识别与名字表（docs/grammar/class.md §6.3）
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

    // ---- @op 标记（运算符实现，docs/grammar/class.md §6.3）----
    //
    // `@op(Operator.<名>)` 与 `@classmethod` 一样由编译器在分组出口静态识别，但**保留**
    // `$IR/decorator` 子节点（生成阶段据此定位 __op_table 槽位）；运行期装饰链必须滤掉它。

    // $IR/decorated → 运行期装饰链（源码顺序：外 → 内），**滤掉 @op**。
    inline std::vector<const AST *> irRuntimeDecoratorsOf(const AST &decorated)
    {
        std::vector<const AST *> out;
        for (const AST *dec : irDecoratorsOf(decorated))
        {
            const AST *expr = irDecoratorExpressionOf(*dec);
            if (expr != nullptr && decoratorExpressionIsOpCall(*expr))
                continue; // @op 由编译期处理，绝不进 biu_invoke
            out.push_back(dec);
        }
        return out;
    }

    // $IR/decorated → `@op(Operator.<名>)` 的 __op_table 槽位；无标记 / 非法 → nullopt
    // （非法形态已在分组出口报错，这里只做防御）。
    inline std::optional<int> irOpIndexOfDecorated(const AST &decorated)
    {
        for (const AST *dec : irDecoratorsOf(decorated))
        {
            const AST *expr = irDecoratorExpressionOf(*dec);
            if (expr == nullptr)
                continue;
            const OpDecoratorInfo info = opDecoratorInfo(*expr);
            if (info.kind == OpDecoratorKind::Valid)
                return info.index;
        }
        return std::nullopt;
    }

    // 该成员节点是否带 **@op** 标记（类成员落点；docs/grammar/class.md §6.3）。
    inline bool irIsOpMarked(const AST &member)
    {
        return irIsDecoratedNode(member) && irOpIndexOfDecorated(member).has_value();
    }

    // 装饰器表达式是否就是**裸标识符** `classmethod`（docs/grammar/class.md §6）。
    // 判据：整棵表达式子树只有 1 个 token 且文本为 `classmethod` —— `@a.b` / `@f(x)` /
    // `@classmethod(x)` 都有更多 token，因此不会被误判。
    inline void decoratorCollectTokens(const AST &node, std::vector<const TokenStream::Token *> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
                out.push_back(&std::get<TokenStream::Token>(sub));
            else if (std::holds_alternative<AST>(sub))
                decoratorCollectTokens(std::get<AST>(sub), out);
        }
    }

    inline bool decoratorIsBareClassmethod(const AST &expression)
    {
        std::vector<const TokenStream::Token *> tokens;
        decoratorCollectTokens(expression, tokens);
        return tokens.size() == 1 && tokens[0]->type == Tokenizer::TokenType::Word &&
               tokens[0]->data == u8"classmethod";
    }

    // 定义的**运行期名字**：`$IR/def_name` 载荷的首个裸 token。
    // 只在本文件用（避免引入 def.hpp 的完整依赖），故不放到 def.hpp。
    inline std::u8string decoratorDefinitionNameOf(const AST &definition)
    {
        for (const auto &sub : definition.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &name = std::get<AST>(sub);
            if (std::get<0>(name.rule) != IR_RULE_SET || std::get<1>(name.rule) != u8"def_name")
                continue;
            for (const auto &s : name.subNodes)
                if (std::holds_alternative<TokenStream::Token>(s))
                    return std::get<TokenStream::Token>(s).data;
        }
        return {};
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
        // ---- 摘出内置标记装饰器 `@classmethod`（docs/grammar/class.md §6）----
        // `classmethod` 是 builtin 导出的**符号量对象**，不是可调用值 —— 因此它绝不能
        // 进入运行期装饰链（那里会用 biu_invoke 逐个调用装饰器）。编译器在此把它认出来、
        // 从链里摘掉，并用 `$IR/decorated.subId = 1` 记录「本定义是类方法」，
        // 供生成阶段做**纯编译期**的成员落点判定。
        //
        // `@op(Operator.<名>)`（docs/grammar/class.md §6.3）同样在编译期识别，但**保留**
        // `$IR/decorator` 子节点（生成阶段据实参定位 __op_table 槽位）；只有**运行期链**
        // 滤掉它（`irRuntimeDecoratorsOf`）。约束在此一次性校验：只能修饰 def、不能是
        // `__init__`、同一 def 至多一个、实参是占槽位的运算符枚举、参数个数 = arity、
        // 至少一个参数的约束是 `Self`。
        std::vector<const AST *> keptDecorators; // 源码顺序（外 → 内），含 @op
        bool classmethodMarked = false;
        bool opMarked = false;
        for (const AST *dec : decorators)
        {
            const AST *expr = irDecoratorExpressionOf(*dec);
            if (expr != nullptr && decoratorIsBareClassmethod(*expr))
            {
                // 只能修饰函数定义（enum / interface / class 没有「类方法」概念）
                if (!(std::get<0>(definition->rule) == IR_RULE_SET &&
                      std::get<1>(definition->rule) == u8"def"))
                    throw error(*dec->filename, dec->position,
                                "@classmethod 只能修饰 def 语句（docs/grammar/class.md §6）");
                // `__init__` 必须留在实例成员索引表第 0 项、从实例槽取函数对象
                //（`biu_new` 按名定位），与「类方法不进实例成员表」互斥。
                if (decoratorDefinitionNameOf(*definition) == u8"__init__")
                    throw error(*dec->filename, dec->position,
                                "__init__ 不允许被装饰为类方法（@classmethod）"
                                "（docs/grammar/class.md §6）");
                classmethodMarked = true;
                continue; // 不进运行期装饰链
            }

            if (expr != nullptr)
            {
                const OpDecoratorInfo opInfo = opDecoratorInfo(*expr);
                if (opInfo.kind != OpDecoratorKind::NotOp)
                {
                    if (opMarked)
                        throw error(*dec->filename, dec->position,
                                    "同一个 def 上 @op 至多出现一次"
                                    "（docs/grammar/class.md §6.3）");
                    if (!(std::get<0>(definition->rule) == IR_RULE_SET &&
                          std::get<1>(definition->rule) == u8"def"))
                        throw error(*dec->filename, dec->position,
                                    "@op 只能修饰 def 语句（docs/grammar/class.md §6.3）");
                    if (decoratorDefinitionNameOf(*definition) == u8"__init__")
                        throw error(*dec->filename, dec->position,
                                    "__init__ 不允许被装饰为运算符实现（@op）"
                                    "（docs/grammar/class.md §6.3）");
                    switch (opInfo.kind)
                    {
                    case OpDecoratorKind::BadArity:
                        throw error(*dec->filename, dec->position,
                                    "@op 装饰器必须接受 1 个位置实参（运算符枚举，"
                                    "如 op(Operator.Add)）（docs/grammar/class.md §6.3）");
                    case OpDecoratorKind::Compare:
                        throw error(*dec->filename, dec->position,
                                    "运算符「" +
                                        std::string(opInfo.name.begin(), opInfo.name.end()) +
                                        "」不占 __op_table 槽位（六比较符经 Compare 协议统一实现，"
                                        "请写 @op(Operator.Compare)）"
                                        "（docs/grammar/class.md §6.3）");
                    case OpDecoratorKind::Unknown:
                        throw error(*dec->filename, dec->position,
                                    opInfo.name.empty()
                                        ? "@op 装饰器的实参必须是 Operator.<名>（builtin.Operator "
                                          "的成员）（docs/grammar/class.md §6.3）"
                                        : "「" +
                                              std::string(opInfo.name.begin(), opInfo.name.end()) +
                                              "」不是可重载的运算符（builtin.Operator 成员，"
                                              "docs/grammar/class.md §6.3）");
                    case OpDecoratorKind::Valid:
                        break;
                    case OpDecoratorKind::NotOp:
                        break; // 不可达（上面已判）
                    }

                    // 参数个数 = arity（一元 1 / 二元 2）
                    const std::vector<const AST *> params = irDefParamsOf(*definition, 1);
                    const int arity = opArityOfIndex(opInfo.index);
                    if ((int)params.size() != arity)
                        throw error(*dec->filename, dec->position,
                                    "运算符「" + std::string(opIndexName(opInfo.index)) +
                                        "」要求 " + std::to_string(arity) + " 个参数，当前 def 有 " +
                                        std::to_string(params.size()) + " 个"
                                        "（docs/grammar/class.md §6.3）");
                    // 至少一个参数的约束是 `Self`（承载侧 / 另一操作数的当前类型）
                    bool hasSelf = false;
                    for (const AST *param : params)
                        if (const AST *typeExpr = irDefExprOf(*param, u8"def_param_type"))
                            if (opIsSelfConstraint(*typeExpr))
                            {
                                hasSelf = true;
                                break;
                            }
                    if (!hasSelf)
                        throw error(*dec->filename, dec->position,
                                    "被 @op 装饰的函数至少有一个参数的约束必须是 Self"
                                    "（docs/grammar/class.md §6.3）");

                    opMarked = true;
                    keptDecorators.push_back(dec); // 保留：生成阶段据此定位槽位
                    continue;
                }
            }
            keptDecorators.push_back(dec);
        }

        // 装饰器全被摘掉且没有 classmethod / op 标记 → 空装饰链（防御）
        if (keptDecorators.empty() && !classmethodMarked)
            throw error(*group.filename, group.position,
                        "generateIR：$IR/decorated 至少需要一个装饰器");

        AST out;
        out.rule = RuleKey{std::u8string(IR_RULE_SET), u8"decorated"};
        out.subId = classmethodMarked ? 1 : 0;
        out.filename = group.filename;
        out.position = group.position;
        for (const AST *dec : keptDecorators)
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
