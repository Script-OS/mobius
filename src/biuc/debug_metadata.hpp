#ifndef BIUC_DEBUG_METADATA_HPP
#define BIUC_DEBUG_METADATA_HPP

// 编译期调试检查元数据收集（docs/debugging.md 阶段 2）。
//
// 仅收集编译器已经知道的“函数 / 源码作用域 / 帧槽位”结构；变量名、类型和值
// 由运行期 var_desc 提供。输出为版本化 JSON，链接阶段聚合写入可执行文件：
//
//   {
//     "version": 1,
//     "functions": [
//       {
//         "symbol": "biu_def$.demo$add$0",
//         "frameVarBase": 4,          // 本函数帧变量区基址（帧变量区偏移）
//         "debugClosureSlot": 6,      // debug 槽（保存 callee；运行时解析定义点 closure）
//         "scopes": [
//           { "startLine": 2, "endLine": 5, "parent": -1, "frameSlots": [4,5] }
//         ]
//       }
//     ]
//   }
//
// 作用域树按代码生成的 push/pop 顺序建立；frameSlots 是实际帧变量区偏移
// （frameVarBase + 函数级相对槽号），可直接交给运行期调试 ABI。

#include <algorithm>
#include <climits>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "parser.hpp"

namespace biuc
{
    // AST 子树的源码行范围（含 token 位置）。位置缺失时返回 {0, 0}。
    inline std::pair<int, int> irDebugSourceLines(const AST &node)
    {
        int first = INT_MAX;
        int last = 0;
        std::function<void(const AST &)> visit = [&](const AST &current)
        {
            if (current.position.row > 0)
            {
                first = std::min(first, current.position.row);
                last = std::max(last, current.position.row);
            }
            for (const auto &sub : current.subNodes)
            {
                if (std::holds_alternative<AST>(sub))
                {
                    visit(std::get<AST>(sub));
                }
                else if (std::holds_alternative<TokenStream::Token>(sub))
                {
                    const Tokenizer::CodePosition position = std::get<TokenStream::Token>(sub).position;
                    if (position.row > 0)
                    {
                        first = std::min(first, position.row);
                        last = std::max(last, position.row);
                    }
                }
            }
        };
        visit(node);
        if (first == INT_MAX)
            return {0, 0};
        return {first, last};
    }

    class DebugMetadataCollector
    {
    public:
        struct Scope
        {
            int startLine = 0;
            int endLine = 0;
            int parent = -1; // 本函数 scope 数组下标；根为 -1
            std::vector<size_t> frameSlots;
        };

        struct Function
        {
            std::string symbol;
            size_t frameVarBase = 0;
            size_t debugClosureSlot = 0;
            std::vector<Scope> scopes;
        };

        // 生成一个带帧函数前调用；嵌套函数生成会压入独立的活动函数记录。
        void beginFunction(std::string symbol, size_t frameVarBase, size_t debugClosureSlot)
        {
            ActiveFunction active;
            active.function.symbol = std::move(symbol);
            active.function.frameVarBase = frameVarBase;
            active.function.debugClosureSlot = debugClosureSlot;
            active_.push_back(std::move(active));
        }

        void endFunction()
        {
            if (active_.empty())
                return;
            completed_.push_back(std::move(active_.back().function));
            active_.pop_back();
        }

        // 进入一个词法作用域。parent 自动取当前活动函数的最内层 scope。
        void beginScope(int startLine, int endLine)
        {
            if (active_.empty())
                return;
            ActiveFunction &active = active_.back();
            Scope scope;
            scope.startLine = startLine;
            scope.endLine = endLine;
            scope.parent = active.scopeStack.empty() ? -1 : static_cast<int>(active.scopeStack.back());
            active.function.scopes.push_back(std::move(scope));
            active.scopeStack.push_back(active.function.scopes.size() - 1);
        }

        // 退出当前作用域；frameVarRelativeSlots 是 LexicalScope 的帧变量相对槽号
        // （函数级序号），这里转换成实际帧变量区偏移 frameVarBase + relative。
        void endScope(const std::vector<size_t> &frameVarRelativeSlots)
        {
            if (active_.empty())
                return;
            ActiveFunction &active = active_.back();
            if (active.scopeStack.empty())
                return;
            const size_t scopeIndex = active.scopeStack.back();
            active.scopeStack.pop_back();
            Scope &scope = active.function.scopes[scopeIndex];
            scope.frameSlots.reserve(scope.frameSlots.size() + frameVarRelativeSlots.size());
            for (size_t relative : frameVarRelativeSlots)
                scope.frameSlots.push_back(active.function.frameVarBase + relative);
            std::sort(scope.frameSlots.begin(), scope.frameSlots.end());
            scope.frameSlots.erase(std::unique(scope.frameSlots.begin(), scope.frameSlots.end()),
                                   scope.frameSlots.end());
        }

        bool empty() const
        {
            return completed_.empty() && active_.empty();
        }

        const std::vector<Function> &functions() const
        {
            return completed_;
        }

        std::string toJson() const
        {
            std::ostringstream out;
            out << "{\"version\":1,\"functions\":[";
            for (size_t i = 0; i < completed_.size(); ++i)
            {
                const Function &fn = completed_[i];
                if (i > 0)
                    out << ',';
                out << "{\"symbol\":\"" << jsonEscape(fn.symbol)
                    << "\",\"frameVarBase\":" << fn.frameVarBase
                    << ",\"debugClosureSlot\":" << fn.debugClosureSlot
                    << ",\"scopes\":[";
                for (size_t j = 0; j < fn.scopes.size(); ++j)
                {
                    const Scope &scope = fn.scopes[j];
                    if (j > 0)
                        out << ',';
                    out << "{\"startLine\":" << scope.startLine
                        << ",\"endLine\":" << scope.endLine
                        << ",\"parent\":" << scope.parent
                        << ",\"frameSlots\":[";
                    for (size_t k = 0; k < scope.frameSlots.size(); ++k)
                    {
                        if (k > 0)
                            out << ',';
                        out << scope.frameSlots[k];
                    }
                    out << "]}";
                }
                out << "]}";
            }
            out << "]}";
            return out.str();
        }

    private:
        struct ActiveFunction
        {
            Function function;
            std::vector<size_t> scopeStack;
        };

        static std::string jsonEscape(const std::string &text)
        {
            std::string out;
            out.reserve(text.size() + 8);
            static const char *hex = "0123456789abcdef";
            for (unsigned char c : text)
            {
                switch (c)
                {
                case '"':
                    out += "\\\"";
                    break;
                case '\\':
                    out += "\\\\";
                    break;
                case '\b':
                    out += "\\b";
                    break;
                case '\f':
                    out += "\\f";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\r':
                    out += "\\r";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                default:
                    if (c < 0x20)
                    {
                        out += "\\u00";
                        out.push_back(hex[c >> 4]);
                        out.push_back(hex[c & 0xf]);
                    }
                    else
                    {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
                }
            }
            return out;
        }

        std::vector<Function> completed_;
        std::vector<ActiveFunction> active_;
    };
} // namespace biuc

#endif // BIUC_DEBUG_METADATA_HPP
