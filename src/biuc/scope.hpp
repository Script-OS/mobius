#ifndef BIUC_SCOPE_HPP
#define BIUC_SCOPE_HPP

// 编译期词法作用域（docs/grammar/exp.md §9.8）：把标识符解析成**运行期位置**。
//
// 查找顺序（与运行期 closure 链一致）：
//   1. 当前函数帧（帧变量区）—— 局部变量
//   2. 当前 closure → 逐层父 closure —— 函数 / 模块作用域的变量
//   3. builtin 导出变量（链外的全局兜底，默认可见，无需 import）
//   4. 都没有 → 解析失败（调用方报编译错误）
//
// 本文件是**纯数据 + 纯函数**：不依赖 MLIR / 运行期头以外的任何东西（只包含
// `biu_rt/builtin_var_enum.h` 取 builtin 名字表），因此可独立单元测试。
//
// 位置（VarPlace）与运行期对应关系（见 ops.h §7）：
//   Frame   → biu_frame_read(ctx, frame, frameVarBase + index)
//   Closure → biu_closure_var_at(parent^depth(closure), index)
//   Builtin → biu_builtin_var_at(ctx, index)

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "biu_rt/builtin_var_enum.h" // builtin 导出变量下标契约（与运行时共用）

namespace biuc
{
    enum class VarPlace
    {
        Frame,   // 本函数栈帧的变量区
        Closure, // closure 链上的某个作用域
        Builtin, // builtin 导出变量（全局兜底）
    };

    struct VarBinding
    {
        VarPlace place = VarPlace::Frame;
        size_t index = 0; // Frame：帧变量区下标；Closure：closure 变量槽；Builtin：导出下标
        size_t depth = 0; // Closure：0 = 本函数作用域，1 = 上一层，…（其余类别恒 0）
    };

    // 一个编译单元（module）的作用域表。帧作用域只有一份（当前正在降级的函数）；
    // closure 作用域按「外 → 内」入栈（closures[0] = 最外层 = 模块作用域，
    // closures.back() = 最内层 = 当前作用域），解析时从最内层向外走。
    class LexicalScope
    {
    public:
        // ---- 构建 ----

        // 压入一层 closure 作用域：先 push 的在外层，后 push 的更内层。
        // 模块作用域是最外层，故 generateIR 开头 push 一次即可（当前也只有这一层）。
        void pushClosureScope() { closures.emplace_back(); }

        // 绑定名字到当前帧（局部变量）。已存在 → false（同层不重名，由调用方保证）。
        bool bindFrameVar(std::u8string name, size_t index)
        {
            return frameVars.emplace(std::move(name), index).second;
        }

        // 绑定名字到最内层 closure 作用域。已存在 → false。
        bool bindClosureVar(std::u8string name, size_t index)
        {
            if (closures.empty())
                return false;
            return closures.back().emplace(std::move(name), index).second;
        }

        // 本函数作用域是否分配了 closure 变量（决定入口是否「按需创建 closure」）。
        void setNeedsClosure(bool value) { ownsClosure = value; }
        bool needsClosure() const { return ownsClosure; }

        // 最内层 closure 已绑定的变量个数（import 下标续接用）。
        size_t closureVarCount() const { return closures.empty() ? 0 : closures.back().size(); }

        // 当前帧已绑定的局部变量个数（帧容量 = 求值栈峰值 + 本数）。
        size_t frameVarCount() const { return frameVars.size(); }

        size_t closureDepth() const { return closures.size(); }

        // ---- 解析 ----

        std::optional<VarBinding> resolve(std::u8string_view name) const
        {
            // 1. 当前帧
            if (auto it = frameVars.find(std::u8string(name)); it != frameVars.end())
                return VarBinding{VarPlace::Frame, it->second, 0};
            // 2. closure 链（最内层 → 最外层；depth = 距离最内层的层数）
            for (size_t depth = 0; depth < closures.size(); ++depth)
            {
                const auto &layer = closures[closures.size() - 1 - depth];
                if (auto it = layer.find(std::u8string(name)); it != layer.end())
                    return VarBinding{VarPlace::Closure, it->second, depth};
            }
            // 3. builtin 导出变量（链外静态兜底：下标即 biu_builtin_var_index）
            if (auto index = builtinIndex(name))
                return VarBinding{VarPlace::Builtin, *index, 0};
            // 4. 未定义
            return std::nullopt;
        }

        // builtin 导出名 → 下标（名字表由 builtin_var_enum.h 统一提供，与运行时一致）。
        static std::optional<size_t> builtinIndex(std::u8string_view name)
        {
            for (int i = 0; i < (int)BIU_BUILTIN_COUNT; ++i)
            {
                const char *candidate = biu_builtin_var_name((biu_builtin_var_index)i);
                if (candidate != nullptr && name == std::u8string_view(reinterpret_cast<const char8_t *>(candidate)))
                    return static_cast<size_t>(i);
            }
            return std::nullopt;
        }

    private:
        std::unordered_map<std::u8string, size_t> frameVars;              // 当前函数帧
        std::vector<std::unordered_map<std::u8string, size_t>> closures;  // [0] = 最外层
        bool ownsClosure = false;
    };
} // namespace biuc

#endif // BIUC_SCOPE_HPP
