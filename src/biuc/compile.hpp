// 编译上下文与 transform 管线骨架（docs/compile.md §2/§3/§4/§5）
//
// 本头文件定义编译一个 module 所需的独立编译上下文（CompileContext）与
// transform 规则表（TransformRule / TransformStage）骨架：
//   - 词法读取器（①：TokenStream，经 Tokenizer 构造，docs/compile.md §2）
//   - 可扩展的语法解释环境（②：block / expression 规则表，macro 可注入）
//   - 可扩展的 transform 规则表（③：按 RuleKey 索引，五阶段回调，macro 可注入）
//   - 公开内容登记表（publics：非下划线开头名称，docs/compile.md §4）
//
// 构造时装配内置环境（docs/grammar/parser.md §8、docs/grammar/macro.md §3.3）：
// commonBlock = expression-stmt + pass + 宏文法系列（test/macro_test.cpp 的
// makeStandardBlock 为其复刻）。
//
// transform 各阶段行为、import / macro-import、AST→MLIR 降级均未实现
// （docs/compile.md §5/§6/§10 与 docs/roadmap.md §1）。

#ifndef BIUC_COMPILE_HPP
#define BIUC_COMPILE_HPP

#include <cstdint>
#include <fstream>
#include <functional>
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

namespace biuc
{
    // 最底层语法层规则集：完全由该规则集构成的 AST 树可直接转换为 MLIR
    //（docs/compile.md §1 流程⑤ / §3）。
    inline constexpr std::u8string_view IR_RULE_SET = u8"$IR";

    // 内置规则集：C++ 硬编码注册的语法条目归属该规则集（docs/compile.md §3）。
    inline constexpr std::u8string_view BUILTIN_RULE_SET = u8"builtin";

    // 公开内容判定：非空且首字符非 '_' 的名称视为可在其他 module 中访问的信息
    //（函数内的局部变量不在讨论范围内；docs/compile.md §4）。
    inline bool isPublicName(std::u8string_view name) noexcept
    {
        return !name.empty() && name.front() != u8'_';
    }

    // transform 五阶段（docs/compile.md §5）：一个语法条目可为各阶段指定不同行为。
    enum class TransformStage : std::uint8_t
    {
        SemanticCheck, // 语义检查（如 await 是否在 async 上下文中）
        BlockCategory, // block/category 转换（如 if-elif-else 打包为子语法块）
        VarRegister,   // 变量名注册（名称汇总，供统计、引用、分配索引）
        VarAnalysis,   // 变量分析（定义前使用、闭包需求等）
        SyntaxConvert, // 语法转换（当前规则集 AST → 其他规则集 AST，按注册逆序直至 $IR）
    };

    struct CompileContext;

    // 公开内容登记条目（docs/compile.md §4）：name 为非下划线开头的名称，
    // rule 为声明该名称的语法条目。
    struct PublicEntry
    {
        std::u8string name;
        RuleKey rule;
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
        std::optional<std::function<void(CompileContext &, AST &)>> syntaxConvert;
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

            // 内置宏文法（docs/grammar/macro.md §3.3）：macro block / macro block A+B / macro stmt。
            initMacrosStmt(commonBlock, keywords);

            blocks.push_back(commonBlock);
            expressions.push_back(commonExp);
        }

        // 顶层解析：commonBlock->parse(lexer, 0)（多行模式：跳过 EOL、
        // 逆序匹配子规则、EOF 结束；失败抛异常，docs/compile.md §2）。
        std::optional<AST> parseTopLevel()
        {
            return commonBlock->parse(lexer, 0);
        }
    };
} // namespace biuc

#endif // BIUC_COMPILE_HPP
