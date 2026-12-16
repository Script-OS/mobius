#ifndef BIUC_VAR_HPP
#define BIUC_VAR_HPP

// 变量定义与初始化语句（docs/grammar/var.md）：`let` / `const` 的语法装配 +
// 三阶段 transform 回调 + `$IR/var_def` 节点构造。
//
// 两条语句（macro stmt 表示法，见 docs/grammar/var.md §1 与 macro.md §2.2–§2.5；
// RuleKey 第二段 == 产生式名）：
//   macro stmt letStmt   None Keyword("let")   + Identifier() + (Symbol(":") + commonExp)(1, 1) + (Symbol("=") + (refExp / commonExp))(0, 1)
//   macro stmt constStmt None Keyword("const") + Identifier() + (Symbol(":") + commonExp)(1, 1) + (Symbol("=") + (refExp / commonExp))(1, 1)
//
// 四个部分（var.md §1）：
//   ① let / const —— const = read-only（值槽打 FIELD_TAG_CONST，仅本次初始化可写）
//   ② 变量名 —— 在当前**控制流级词法作用域**内不得重名；模块级还与模块根 scope 查重（var.md §4）
//   ③ **类型约束 —— 必写**（`:` 组 min = max = 1）：源码不允许省略，`let x = 1` 在解析期即失败；
//      「无约束 = builtin.Any」只剩 `$IR` 兜底（宿主手写 $IR/var_def 时生成代码才走该分支，var.md §5.2）
//   ④ 初始化 —— let 可省（缺省 builtin.None）；const 必备。值为 refExp 组件优先：
//      `ref(...)` 构造 / 传递 ref，否则回退 commonExp（docs/grammar/ref.md §7）
//
// 装配入口 initVarsStmt（与 macro.hpp 的 initMacrosStmt、import.hpp 的 initImportsStmt
// 同款签名，多一个 commonExp 参数——类型约束与初始化都是 commonExp 子表达式）在
// CompileContext::CompileContext 中于 initImportsStmt **之前**调用：BlockRule::parse 按
// 子规则**逆序**匹配，`import` 保持「最后注册 → 最先尝试」的既有约定（`letStmt` /
// `constStmt` 为关键字 token，expression-stmt 不会误吃）。
// test/grammar_test_util.hpp 的 makeStandardBlock 同步调用（装配双点纪律）。
//
// 三阶段职责（docs/compile.md §5 / docs/grammar/var.md §3）：
//   * SemanticCheck —— 结构校验（必须是 letStmt/constStmt 之一、必须取到变量名）。
//   * VarRegister  —— 在当前控制流级词法作用域（= 直接外层 block）内查重：同块先前
//     已定义同名变量 → 报错。**纯无状态**实现（扫描父 block 中本源语句之前的兄弟
//     语句），不引跨阶段 side table，重复驱动 transform 管线也不会误报。
//     文件根 block 的语句额外与 `ImportState::rootScope`（模块根 scope）双向查重——
//     模块级 `let` / `const` 与 import 绑定共用同一个模块 closure（var.md §2/§4）。
//   * SyntaxConvert —— 语句就地转换为 $IR/var_def 节点（返回 1 个节点 → convertNode
//     原位替换；不改写父节点向量，避免迭代期失效）。
//
// 存放位置按**所在词法层**决定（var.md §2）：模块级（文件根 block）→ 模块 closure，
// 与 import 绑定同域、随 module 存活；嵌套 block 内 → 本函数栈帧的变量区，槽号是
// 函数级连续序数。名字可见性由 LexicalScope 的块作用域栈决定；控制流级作用域本身
// 在运行期没有实体。

#include "exp.hpp"    // normalizeCommonExpVarLike（VarLike 节点规整）
#include "ref.hpp"    // makeRefExp / normalizeRefExp（refExp 组件，docs/grammar/ref.md）
#include "import.hpp"  // ImportState / ScopeEntry / importStateOf（模块根 scope 查重）
#include "parser.hpp"
#include "transform.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace biuc
{
    struct CompileContext; // 完整定义见 compile.hpp

    // ---- 语句形式（docs/grammar/var.md §1）----
    enum class VarKind
    {
        Let,   // let   —— 可读写变量
        Const, // const —— 只读变量（仅初始化时可写）
    };

    // 一条 let/const 语句的解析结果
    struct VarStmtInfo
    {
        VarKind kind = VarKind::Let;
        std::u8string name;         // 变量名（第 ② 部分）
        Tokenizer::CodePosition namePosition; // 变量名 token 的源码位置
        const AST *typeExpr = nullptr; // 类型约束子表达式（第 ③ 部分；nullptr = 省略）
        const AST *initExpr = nullptr; // 初始化子表达式（第 ④ 部分；nullptr = 省略）
    };

    // 语句节点 → 唯一子节点（StmtRule 把 rootNode 的解析结果放进 subNodes[0]）
    inline const AST *varSeqOf(const AST &stmt)
    {
        for (const auto &sub : stmt.subNodes)
            if (std::holds_alternative<AST>(sub))
                return &std::get<AST>(sub);
        return nullptr;
    }

    // 可选组（RepeatNode 结果：0 或 1 个 SeqNode）→ 组内 commonExp 子表达式。
    // 组的形状固定为 SeqNode{[ ':' 或 '=', 表达式 AST ]}；空组表示该部分省略。
    inline const AST *varGroupExpression(const AST &group)
    {
        if (group.subNodes.empty())
            return nullptr; // 省略
        if (!std::holds_alternative<AST>(group.subNodes[0]))
            return nullptr;
        const AST &seq = std::get<AST>(group.subNodes[0]);
        if (seq.subNodes.size() < 2 || !std::holds_alternative<AST>(seq.subNodes.back()))
            return nullptr;
        return &std::get<AST>(seq.subNodes.back());
    }

    // SeqNode 子节点布局：['let'/'const' token, 变量名 token, 类型组, 初始化组]
    inline std::optional<VarStmtInfo> varStmtInfo(const AST &stmt)
    {
        const std::u8string &ruleName = std::get<1>(stmt.rule);
        const AST *seq = varSeqOf(stmt);
        if (seq == nullptr || seq->subNodes.size() < 4)
            return std::nullopt;
        if (!std::holds_alternative<TokenStream::Token>(seq->subNodes[1]))
            return std::nullopt;
        VarStmtInfo info;
        if (ruleName == u8"letStmt")
            info.kind = VarKind::Let;
        else if (ruleName == u8"constStmt")
            info.kind = VarKind::Const;
        else
            return std::nullopt;
        info.name = std::get<TokenStream::Token>(seq->subNodes[1]).data;
        info.namePosition = std::get<TokenStream::Token>(seq->subNodes[1]).position;
        if (info.name.empty())
            return std::nullopt;
        if (std::holds_alternative<AST>(seq->subNodes[2]))
            info.typeExpr = varGroupExpression(std::get<AST>(seq->subNodes[2]));
        if (std::holds_alternative<AST>(seq->subNodes[3]))
            info.initExpr = varGroupExpression(std::get<AST>(seq->subNodes[3]));
        // const 必须有初始化（语法层 min = 1，这里再守一道）
        if (info.kind == VarKind::Const && info.initExpr == nullptr)
            return std::nullopt;
        return info;
    }

    // ---- $IR 节点构造 ----

    // $IR/var_name：单 token（变量名）载荷节点
    inline AST varMakeNameNode(const std::shared_ptr<std::string> &filename,
                               const Tokenizer::CodePosition &position, const std::u8string &name)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), u8"var_name"};
        node.subId = 0;
        node.filename = filename;
        node.position = position;
        node.subNodes.push_back(TokenStream::Token{
            .type = Tokenizer::TokenType::Word,
            .subtype = IdentifierTokenId,
            .position = position,
            .data = name,
        });
        return node;
    }

    // $IR/var_type / $IR/var_init：包一层表达式子树的载荷节点。
    // 表达式仍属 builtin 规则集（builtin/expression-stmt，subId = CommonExpId）——与
    // $IR/exp 同一表示，代码生成经 irLowerExp 直接降级。VarLike 节点（`(...)` /
    // `{... -> ...}`）在此规整（与表达式语句路径同一 helper）：它们没有 rule/subId。
    inline AST varMakeExprNode(const std::u8string_view ruleName, const std::shared_ptr<std::string> &filename,
                               const Tokenizer::CodePosition &position, const AST &expression)
    {
        AST node;
        node.rule = RuleKey{std::u8string(IR_RULE_SET), std::u8string(ruleName)};
        node.subId = 0;
        node.filename = filename;
        node.position = position;
        node.subNodes.push_back(expression); // 拷贝子树
        std::get<AST>(node.subNodes[0]).parent = nullptr; // 父链由后续 linkParents 重建
        normalizeCommonExpVarLike(std::get<AST>(node.subNodes[0]));
        normalizeRefExp(std::get<AST>(node.subNodes[0])); // refExp 组件节点（ref.hpp）
        return node;
    }

    // ---- 装配入口 ----

    inline void initVarsStmt(BlockRule::Ptr &commonBlock,
                             const Expression::Ptr &commonExp,
                             std::shared_ptr<std::set<std::u8string>> &keywords,
                             std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"let");
        keywords->insert(u8"const");

        // 可选组一律用 RepeatNode（let 的 '=' 组 min = 0，const 的 '=' 组 min = 1）——
        // 两条语句因此具有**相同的 AST 形状**（4 个 SeqNode 子节点），语义提取与
        // $IR 构造共用一套代码（varStmtInfo / varGroupExpression）。
        //
        // **类型约束是必写的**（docs/grammar/var.md §1）：`min = max = 1`。组内仍是
        // 1 个 `SeqNode{ ':', commonExp }`，故 4 子节点的 AST 形状与 varStmtInfo 完全
        // 不受影响 —— 省略 `:` 的源码在解析期即失败（block parse failed.）。
        // 「无约束 = Any」只剩 `$IR` 兜底（宿主可手写 $IR/var_def），源码层不可达。
        auto typeGroup = [&commonExp]() {
            return RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8":"},
                    commonExp,
                }},
                1, 1};
        };
        // 初始化槽 = `refExp / commonExp`（docs/grammar/ref.md §7）：makeRefExp 返回的
        // SelectNode 第一分支是 ref(...)，第二分支回退到 commonExp——`let r = ref(a, b)`
        // 与 `let a = 1` 都解析。makeRefExp 同时把 `ref` 登记为保留关键字。
        // **类型约束槽仍用 commonExp**（ref 只涉及初始化值）。
        auto refExp = makeRefExp(commonExp, keywords);
        auto initGroup = [&refExp](size_t min) {
            return RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8"="},
                    refExp,
                }},
                min, 1};
        };

        // macro stmt letStmt None Keyword("let") + Identifier()
        //     + (Symbol(":") + commonExp)(0, 1) + (Symbol("=") + commonExp)(0, 1)
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"letStmt"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"let"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                typeGroup(),
                initGroup(0),
            }},
            nullptr));

        // macro stmt constStmt None Keyword("const") + Identifier()
        //     + (Symbol(":") + commonExp)(0, 1) + (Symbol("=") + commonExp)(1, 1)
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"constStmt"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"const"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                typeGroup(),
                initGroup(1),
            }},
            nullptr));

        // ---- SemanticCheck：结构校验 ----
        auto varSemanticCheck = [](CompileContext &, AST &node) {
            if (!varStmtInfo(node).has_value())
                throw error(*node.filename, node.position, "变量定义语句结构非法");
        };

        // ---- VarRegister：当前控制流级词法作用域内查重（无状态）----
        // 「同一控制流级词法作用域」= 直接外层 block（node.parent）。查重范围 = 本源语句
        // 之前、同一 block 内的兄弟语句——与 C++ 一致：同块重复定义报错，嵌套块里同名则
        // 遮蔽（内层可见外层、外层不可见内层）。
        auto varRegister = [](CompileContext &ctx, AST &node) {
            auto info = varStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "变量定义语句结构非法");
            if (node.parent == nullptr ||
                node.parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"})
                return; // 非 block 直挂（防御；文法上不可能）

            // (1) 同一控制流级作用域：比较父 block 中**先前**的兄弟语句
            for (const auto &sibling : node.parent->subNodes)
            {
                if (!std::holds_alternative<AST>(sibling))
                    continue;
                const AST &other = std::get<AST>(sibling);
                if (&other == &node)
                    break;
                if (other.rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"letStmt"} &&
                    other.rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"constStmt"})
                    continue;
                auto otherInfo = varStmtInfo(other);
                if (otherInfo.has_value() && otherInfo->name == info->name)
                    throw error(*node.filename, node.position,
                                "变量名在当前词法作用域中已定义：" +
                                    std::string(info->name.begin(), info->name.end()));
            }

            // (2) 模块根 scope：文件根 block 的语句（祖父 = builtin/moduleRoot）与 import
            // 绑定**共用同一个模块 closure**（var.md §2），无法用「帧遮蔽」解释重名 →
            // 双向查重：这里查先前已登记的（含 import），并把本名字登记进去让后续
            // import 也能查到（import 自己的查重见 import.hpp）。名字**不进** publicNames
            //（`let` / `const` 保持非导出）。
            if (node.parent->parent == nullptr ||
                node.parent->parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"moduleRoot"})
                return; // 嵌套 block：只落栈帧，与模块 closure 不同域
            ImportState &state = *importStateOf(ctx);
            const bool exists = std::any_of(state.rootScope.begin(), state.rootScope.end(),
                                            [&info](const ScopeEntry &e) { return e.name == info->name; });
            if (exists)
                throw error(*node.filename, node.position,
                            "模块作用域变量名与已定义的名字冲突：" +
                                std::string(info->name.begin(), info->name.end()));
            state.rootScope.push_back(ScopeEntry{info->name, info->kind == VarKind::Const});
        };

        // ---- SyntaxConvert：就地转换为 $IR/var_def（返回 1 个节点 → 原位置替换）----
        auto varSyntaxConvert = [](CompileContext &, AST &node) -> std::vector<AST> {
            auto info = varStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "变量定义语句结构非法");

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"var_def"};
            ir.subId = info->kind == VarKind::Const ? 1 : 0; // 0 = let、1 = const
            ir.filename = node.filename;
            ir.position = node.position;
            ir.subNodes.push_back(varMakeNameNode(node.filename, info->namePosition, info->name));
            // 可选的载荷子节点按固定顺序追加；有无由规则名判定（$IR/var_type /
            // $IR/var_init），省略的部分**不伪造空节点**——$IR 如实反映源码。
            if (info->typeExpr != nullptr)
                ir.subNodes.push_back(varMakeExprNode(u8"var_type", node.filename, node.position, *info->typeExpr));
            if (info->initExpr != nullptr)
                ir.subNodes.push_back(varMakeExprNode(u8"var_init", node.filename, node.position, *info->initExpr));
            return {std::move(ir)};
        };

        // 规则键第二段 == 产生式名（docs/grammar/var.md §1）
        static constexpr std::array<std::u8string_view, 2> varRuleNames{u8"letStmt", u8"constStmt"};
        for (const auto &ruleName : varRuleNames)
        {
            transforms.push_back(TransformRule{
                RuleKey{std::u8string(BUILTIN_RULE_SET), std::u8string(ruleName)},
                varSemanticCheck, std::nullopt, varRegister, std::nullopt, varSyntaxConvert});
        }
    }
} // namespace biuc

#endif // BIUC_VAR_HPP
