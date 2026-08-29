// 编译上下文与 transform 管线（docs/compile.md §2/§3/§4/§5）
//
// 本头文件定义编译一个 module 所需的独立编译上下文（CompileContext）：
//   - 词法读取器（①：TokenStream，经 Tokenizer 构造，docs/compile.md §2）
//   - 可扩展的语法解释环境（②：block / expression 规则表，macro 可注入）
//   - 可扩展的 transform 规则表（③：TransformStage / TransformRule，按 RuleKey
//     索引、五阶段回调，macro 可注入；类型定义见 transform.hpp）
//   - 公开内容登记表（publics：非下划线开头名称，docs/compile.md §4）
//
// 构造时装配内置环境（docs/grammar/parser.md §8、docs/grammar/macro.md §3.3）：
// commonBlock = expression-stmt + pass + 宏文法系列；initMacrosStmt 同时注册四条
// 内置 macro 语句规则的语义检查 TransformRule（回调仅校验根 block 放置，见 macro.hpp；
// test/macro_test.cpp 的 makeStandardBlock 为其复刻）。
//
// transform 各阶段行为：语义检查阶段已实现并注册（内置 macro 语句规则）；
// SyntaxConvert 管线机制已实现（convertNode 后序递归 + 注册逆序循环，见 runTransforms），
// 当前无注册规则；其余阶段留空。import / macro-import 实际加载、AST→MLIR 降级均未实现
// （docs/compile.md §5/§6/§10 与 docs/roadmap.md §1）。

#ifndef BIUC_COMPILE_HPP
#define BIUC_COMPILE_HPP

#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "parser.hpp"
#include "tokenizer.hpp"
#include "macro.hpp"
#include "transform.hpp"

namespace biuc
{
    // 公开内容判定：非空且首字符非 '_' 的名称视为可在其他 module 中访问的信息
    //（函数内的局部变量不在讨论范围内；docs/compile.md §4）。
    inline bool isPublicName(std::u8string_view name) noexcept
    {
        return !name.empty() && name.front() != u8'_';
    }

    // 公开内容登记条目（docs/compile.md §4）：name 为非下划线开头的名称，
    // rule 为声明该名称的语法条目。
    struct PublicEntry
    {
        std::u8string name;
        RuleKey rule;
    };

    // 独立编译上下文（docs/compile.md §2）：每个 module 一个，互不共享。
    // 三组件：① 词法读取器（lexer）；② 语法解释环境（blocks / expressions /
    // commonBlock，macro 可扩展）；③ transform 规则表（transforms，macro 可扩展）。
    // 另含关键字词表（keywords，tokenizer 子类型判定用）与公开内容登记表（publics）。
    struct CompileContext
    {
        TokenStream lexer;
        std::shared_ptr<std::set<std::u8string>> keywords;
        std::vector<BlockRule::Ptr> blocks;
        std::vector<Expression::Ptr> expressions;
        BlockRule::Ptr commonBlock;
        std::vector<TransformRule> transforms;
        std::vector<PublicEntry> publics;

        // 从文件路径构造（文件词法读取器；docs/compile.md §2 组件①）。
        explicit CompileContext(const std::string &filename)
            : CompileContext(TokenStream(Tokenizer(filename, std::make_unique<std::ifstream>(filename), false)))
        {
        }

        // 从已有 TokenStream 构造（测试 / REPL 复用）。
        explicit CompileContext(TokenStream &&lexer)
            : lexer(std::move(lexer)),
              keywords(std::make_shared<std::set<std::u8string>>())
        {
            initStandardTokenStream(this->lexer, keywords);

            // 顶层语法装配（docs/grammar/parser.md §8）。
            auto commonExp = std::make_shared<Expression>();
            commonExp->rule = RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"};
            auto expStmt = std::make_shared<StmtRule>(RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"}, 0, commonExp, nullptr);
            commonBlock = std::make_shared<BlockRule>(BlockRule{expStmt});
            commonBlock->rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"};

            keywords->insert(u8"pass");
            commonBlock->subRules.push_back(std::make_shared<StmtRule>(
                RuleKey{BUILTIN_RULE_SET, u8"pass"},
                0,
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"pass"},
                nullptr));

            // 内置宏文法（docs/grammar/macro.md §3.3）：macro block / macro block A+B /
            // macro stmt / macro import，并在 transforms 表注册四条宏语句规则的语义检查
            // TransformRule（回调仅校验根 block 放置；macro 注册不在语义检查阶段进行，
            // 见 macro.hpp 注册块注释）。
            initMacrosStmt(commonBlock, keywords, transforms);

            blocks.push_back(commonBlock);
            expressions.push_back(commonExp);
        }

        // 顶层解析：commonBlock->parse(lexer, 0)（多行模式：跳过 EOL、
        // 逆序匹配子规则、EOF 结束；失败抛异常，docs/compile.md §2）。
        std::optional<AST> parseTopLevel()
        {
            AST fileRoot = commonBlock->parse(lexer, 0);
            return AST{
                .rule = RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"},
                .subId = 0,
                .filename = fileRoot.filename,
                .position = {},
                .subNodes = {
                    std::move(fileRoot), // 文件根block默认用于承载biu_module$init入口
                    AST{
                        .rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"},
                        .subId = 0,
                        .filename = fileRoot.filename,
                        .position = {},
                        .subNodes = {},
                    }, // 增补一个节点，用于承载biu_module$macro入口
                }
            };
        }

        std::vector<AST> convertNode(CompileContext &ctx, AST &ast, const TransformRule &transformer)
        {
            std::vector<ASTSub> newItems;
            for (auto &item : ast.subNodes) {
                if (std::holds_alternative<AST>(item)) {
                    auto res = convertNode(ctx, std::get<AST>(item), transformer);
                    std::move(res.begin(), res.end(), std::back_inserter(newItems));
                } else {
                    newItems.push_back(item);
                }
            }
            ast.subNodes.swap(newItems);
            if (ast.rule != transformer.rule) {
                return {ast};
            }
            return transformer.syntaxConvert.value()(ctx, ast);
        };

        // transform 管线（docs/compile.md §5）：先 linkParents 建立 parent 链（parser.md §3.1），
        // 再按阶段顺序驱动各阶段；内层遍历方式按阶段要求选择（先遍历 transform 阶段，
        // 再按阶段要求遍历 AST 树或规则）：
        //   - 节点驱动（SemanticCheck / BlockCategory / VarRegister / VarAnalysis）：按源码
        //     顺序先序遍历 AST 树，逐节点按 RuleKey 匹配 transforms 表并调用该阶段回调；
        //   - 规则驱动（SyntaxConvert）：按注册逆序逐条规则、对整棵树后序递归转换
        //     （convertNode）：AST 子节点先转换、结果 splice 进父节点、非 AST 子节点
        //     （token）原样保留；仅对规则匹配的节点（ast.rule == transformer.rule）调用
        //     syntaxConvert 回调，不匹配节点直接恒等返回；根转换结果必须恰为 1 个节点，
        //     否则抛 wrong rule.（先注册的语法不会使用后注册的语法规则，docs/compile.md §5）。
        // 当前仅语义检查阶段注册了内置 macro 语句规则；其余阶段无注册规则时为无操作。
        AST runTransforms(AST &root)
        {
            linkParents(root);

            // 节点驱动：先序遍历 AST 树（逆序压栈 → 弹栈按源码顺序），逐节点按 RuleKey
            // 分发到 transforms 表对应规则的该阶段回调（规则表按 RuleKey 索引，规则唯一）。
            auto nodeDriven = [&](TransformStage stage) {
                std::vector<AST *> stack{&root};
                while (!stack.empty())
                {
                    AST *node = stack.back();
                    stack.pop_back();
                    for (auto &tr : transforms)
                    {
                        if (tr.rule != node->rule)
                            continue;
                        switch (stage)
                        {
                        case TransformStage::SemanticCheck:
                            if (tr.semanticCheck)
                                (*tr.semanticCheck)(*this, *node);
                            break;
                        case TransformStage::BlockCategory:
                            if (tr.blockCategory)
                                (*tr.blockCategory)(*this, *node);
                            break;
                        case TransformStage::VarRegister:
                            if (tr.varRegister)
                                (*tr.varRegister)(*this, *node);
                            break;
                        case TransformStage::VarAnalysis:
                            if (tr.varAnalysis)
                                (*tr.varAnalysis)(*this, *node);
                            break;
                        case TransformStage::SyntaxConvert:
                            if (tr.syntaxConvert)
                                (*tr.syntaxConvert)(*this, *node);
                            break;
                        }
                        break;
                    }
                    for (size_t i = node->subNodes.size(); i > 0; --i)
                    {
                        auto &sub = node->subNodes[i - 1];
                        if (std::holds_alternative<AST>(sub))
                            stack.push_back(&std::get<AST>(sub));
                    }
                }
            };

            // 先遍历 transform 阶段；语义检查 / block-category / 变量名注册 / 变量分析
            // 为节点驱动（遍历 AST 树）。
            nodeDriven(TransformStage::SemanticCheck);
            nodeDriven(TransformStage::BlockCategory);
            nodeDriven(TransformStage::VarRegister);
            nodeDriven(TransformStage::VarAnalysis);

            // 语法转换（SyntaxConvert）为规则驱动：按注册逆序逐条规则遍历 AST
            //（docs/compile.md §5）。
            AST result = root;
            for (size_t i = transforms.size(); i > 0; --i)
            {
                auto &tr = transforms[i - 1];
                if (!tr.syntaxConvert)
                    continue;
                auto converted = convertNode(*this, result, tr);
                if (converted.size() != 1) {
                    throw std::runtime_error("wrong rule.");
                }
                result = converted.front();
            }

            return result;
        }
    };
} // namespace biuc

#endif // BIUC_COMPILE_HPP
