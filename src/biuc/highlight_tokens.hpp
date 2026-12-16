#ifndef BIUC_HIGHLIGHT_TOKENS_HPP
#define BIUC_HIGHLIGHT_TOKENS_HPP

// 编译期语义高亮 token（docs/compile.md §12）：只读旁路数据，不参与语义检查或
// MLIR 生成。LSP 层把这里的 source span 转成 UTF-16 的 relative semantic-token
// 编码；compiler 不依赖任何 LSP 类型或第三方 JSON 库。

#include <cstddef>

#include "biu_rt/builtin_var_enum.h"
#include "tokenizer.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace biuc
{
    // 顺序必须与 docs/cli.md §9 以及 LSP 的 semanticTokensProvider.legend 一致；
    // LSP 层直接按该枚举值映射 legend 下标，避免两处各排一次。
    enum class HighlightTokenKind : uint8_t
    {
        Namespace = 0,
        Class,
        Enum,
        Interface,
        Parameter,
        Variable,
        Property,
        EnumMember,
        Function,
        Method,
        Keyword,
        Comment,
        String,
        Number,
        Operator,
    };

    inline constexpr uint32_t HIGHLIGHT_MOD_DECLARATION = 1u << 0;
    inline constexpr uint32_t HIGHLIGHT_MOD_READONLY = 1u << 1;
    inline constexpr uint32_t HIGHLIGHT_MOD_DEFAULT_LIBRARY = 1u << 2;

    // 一个 token 的源码范围：position 为 1-based code-point 行列（与 Tokenizer 一致），
    // length 为 code-point 个数。LSP 层负责换算成 UTF-16 code unit。
    struct HighlightTokenSpan
    {
        Tokenizer::CodePosition position;
        size_t length = 0;
        HighlightTokenKind kind = HighlightTokenKind::Variable;
        uint32_t modifiers = 0;
    };

    inline size_t highlightTextLength(std::u8string_view text)
    {
        size_t count = 0;
        for (unsigned char c : text)
            if ((c & 0xC0) != 0x80)
                ++count;
        return count;
    }

    // builtin 导出变量的 token 类别（不改变运行期布局；表与 builtin.c / builtin_var_enum.h
    // 对表）。所有 builtin 绑定都另外带 readonly + defaultLibrary。
    inline HighlightTokenKind builtinHighlightKind(size_t index)
    {
        switch (static_cast<biu_builtin_var_index>(index))
        {
        case BIU_BUILTIN_BOOL:
        case BIU_BUILTIN_OPERATOR:
            return HighlightTokenKind::Enum;
        case BIU_BUILTIN_FALSE:
        case BIU_BUILTIN_TRUE:
            return HighlightTokenKind::EnumMember;
        case BIU_BUILTIN_ITERABLE:
        case BIU_BUILTIN_ITERATOR:
            return HighlightTokenKind::Interface;
        case BIU_BUILTIN_CLASSMETHOD:
        case BIU_BUILTIN_OP:
        case BIU_BUILTIN_CONVERT:
            return HighlightTokenKind::Function;
        case BIU_BUILTIN_NONE:
            return HighlightTokenKind::Variable;
        default:
            return HighlightTokenKind::Class;
        }
    }

    // 旁路收集器：IrGenState 持有可选指针；未被 LSP 启用时完全不分配/不写入。
    class HighlightTokenCollector
    {
    public:
        void add(const Tokenizer::CodePosition &position, std::u8string_view text,
                 HighlightTokenKind kind, uint32_t modifiers = 0)
        {
            if (text.empty())
                return;
            tokens_.push_back(HighlightTokenSpan{position, highlightTextLength(text), kind, modifiers});
        }

        void add(const TokenStream::Token &token, HighlightTokenKind kind, uint32_t modifiers = 0)
        {
            add(token.position, token.data, kind, modifiers);
        }

        std::vector<HighlightTokenSpan> &tokens() { return tokens_; }
        const std::vector<HighlightTokenSpan> &tokens() const { return tokens_; }

    private:
        std::vector<HighlightTokenSpan> tokens_;
    };

    // 词法类别：keyword / comment / string / number / operator。标识符（非关键字 Word）
    // 留给代码生成路径的语义收集，不能在这里重复返回。
    std::vector<HighlightTokenSpan> collectLexicalHighlightTokens(const TokenStream &stream);

    // 按源位置排序；同一 start/length/kind 的重复项合并 modifier 位。不同 kind 的
    // 同范围项视为不变式破坏（由调用方测试/编码层发现），这里只保留先出现者。
    std::vector<HighlightTokenSpan> normalizeHighlightTokens(std::vector<HighlightTokenSpan> tokens);
} // namespace biuc

#endif // BIUC_HIGHLIGHT_TOKENS_HPP
