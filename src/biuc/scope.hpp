#ifndef BIUC_SCOPE_HPP
#define BIUC_SCOPE_HPP

// 编译期词法作用域（docs/grammar/exp.md §9.8、docs/grammar/var.md §4）：把标识符解析成
// **运行期位置**。
//
// 两层作用域，对应两种运行期载体：
//   * **函数级词法作用域**——运行期有实体（栈帧 / closure）。closure 层是一串按「外 → 内」
//     排列的 closure（closures[0] = 最外层 = 模块作用域，back() = 最内层）。
//     **层数 = 拥有自己 closure 的函数层数 + 1（模块层）**：`def` 的函数体若有被内层
//     函数捕获的变量，就压入该函数自己的一层（pushFunctionClosureScope），否则不压——
//     运行期 `biu_func_new` 在定义点跳过「没有 closure 的函数层」，两侧因此一一对应
//     （docs/grammar/def.md §5）。
//   * **控制流级词法作用域**——**仅编译期存在，运行期无实体**。它可嵌套：内层可见外层、
//     外层不可见内层（与 C++ 的 if-block 一致）。所有控制流级作用域的变量**统一由函数级
//     作用域承载**（`let` / `const` 的变量都落进本函数栈帧的变量区），所以名字的可见性由
//     块栈决定，而槽号是**函数级**的连续序数——两个不同块里的同名变量拿到不同槽号。
//
// 查找顺序（与运行期载体一致）：
//   1. 当前函数帧变量区——块作用域栈**由内向外**（内层遮蔽外层）
//   2. 当前 closure → 逐层父 closure —— 函数 / 模块作用域变量
//   3. builtin 导出变量（链外的全局兜底，默认可见，无需 import）
//   4. 都没有 → 解析失败（调用方报编译错误）
//
// 本文件是**纯数据 + 纯函数**：不依赖 MLIR / 运行期头以外的任何东西（只包含
// `biu_rt/builtin_var_enum.h` 取 builtin 名字表），因此可独立单元测试。
//
// 位置（VarPlace）与运行期对应关系（见 ops.h §7）：
//   Frame   → biu_frame_var_value(ctx, frame, frameVarBase + index)（嵌套 block 内的变量）
//   Closure → biu_closure_var_at(parent^depth(closure), index)（模块级 let / const、
//             import 绑定、函数级 closure 变量）
//   Builtin → biu_builtin_var_at(ctx, index)
//
// 谁是 Frame、谁是 Closure 由**声明所在词法层**决定（docs/grammar/var.md §2）：模块级
// 变量进模块 closure（随 module 存活），嵌套 block 内的变量进本函数栈帧。

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "biu_rt/builtin_var_enum.h" // builtin 导出变量下标契约（与运行时共用）
#include "highlight_tokens.hpp"       // 语义高亮 token 类别（只读旁路元数据）

namespace biuc
{
    enum class VarPlace
    {
        Frame,     // 本函数栈帧的变量区
        Closure,   // closure 链上的某个作用域
        Builtin,   // builtin 导出变量（全局兜底）
        TypeParam, // 编译期类型参数占位符（值由 IrGenState::typeParamValues 提供）
    };

    struct VarBinding
    {
        VarPlace place = VarPlace::Frame;
        size_t index = 0; // Frame：帧变量区下标；Closure：closure 变量槽；Builtin：导出下标
        size_t depth = 0; // Closure：0 = 本函数作用域，1 = 上一层，…（其余类别恒 0）
        // 该名字是否只读（docs/grammar/assign.md §3.1）：`const` 变量与 import 绑定为
        // true，builtin 导出变量恒只读。**只用于编译期检查**（赋值语句的左值判定），
        // 运行期由 var_desc 值槽的 FIELD_TAG_CONST 兜底。
        bool isConst = false;
        // 语义高亮元数据（不参与运行期解析）：绑定声明类别 / 是否 builtin 默认库。
        HighlightTokenKind kind = HighlightTokenKind::Variable;
        bool defaultLibrary = false;
    };

    // 一个编译单元（module）的作用域表。
    //   closures —— 函数级作用域的 closure 层，按「外 → 内」入栈；
    //   blocks   —— 控制流级作用域栈（**只对本函数有效**：函数入口 push、出口 pop）。
    class LexicalScope
    {
    public:
        // ---- 构建：closure 层 ----

        // 压入一层 closure 作用域：先 push 的在外层，后 push 的更内层。
        // 模块作用域是最外层，故 generateIR 开头 push 一次即可。
        void pushClosureScope() { closures.emplace_back(); }

        // 函数体自己的 closure 层（docs/grammar/def.md §5）：**只在**该函数有被内层函数
        // 捕获的变量时压入（运行期对应 biu_frame_open_closure 的那一次调用）。压入后该层
        // 按名绑定的变量，就是内层函数能经 closure 链看到的名字。
        void pushFunctionClosureScope() { closures.emplace_back(); }

        // 弹出最内层的函数 closure 层（与 pushFunctionClosureScope 严格配对）。
        void popFunctionClosureScope()
        {
            if (!closures.empty())
                closures.pop_back();
        }

        // ---- 构建：控制流级作用域（帧变量）----

        // 进入一个控制流级词法作用域（函数体 / 嵌套 block）。必须先 push 才能 bindFrameVar。
        void pushBlockScope() { blocks.emplace_back(); }

        // 离开当前控制流级词法作用域：其中的名字随之不可见（外层不可访问内层变量）。
        void popBlockScope()
        {
            if (!blocks.empty())
                blocks.pop_back();
        }

        // 进入 / 离开一个**函数体边界**（docs/grammar/def.md §5）：控制流级块作用域只在
        // 当前函数内可见，内层函数不能用直接读外层帧变量的方式访问外层局部——外层局部
        // 必须经 closure 捕获。声明点临时占位符（类型参数、类类型参数）同样不会泄漏到
        // 函数体 / 默认值 thunk / 预填充体里。
        void pushFunctionBoundary() { functionBlockBases.push_back(blocks.size()); }
        void popFunctionBoundary()
        {
            if (!functionBlockBases.empty())
                functionBlockBases.pop_back();
        }

        // 绑定名字到**最内层块作用域**的帧变量槽。无块作用域 / 同块已存在 → false。
        // slot 是**函数级**槽号（control-flow 级作用域在运行期无实体，故不重新编号）。
        // isConst 来自定义语句（`const` → true），供赋值语句做左值检查。
        bool bindFrameVar(std::u8string name, size_t slot, bool isConst = false,
                          HighlightTokenKind kind = HighlightTokenKind::Variable,
                          bool defaultLibrary = false)
        {
            if (blocks.empty())
                return false;
            return blocks.back()
                .emplace(std::move(name), SlotInfo{slot, isConst, VarPlace::Frame, kind, defaultLibrary})
                .second;
        }

        // 绑定名字到**最内层块作用域**的 closure 槽（被内层函数捕获的变量，slot 是本函数
        // closure 的变量槽号）。块作用域遮蔽语义与 bindFrameVar 一致；区别只是运行期落点
        // 是 closure 而不是栈帧（docs/grammar/def.md §5）。
        bool bindBlockClosureVar(std::u8string name, size_t slot, bool isConst = false,
                                 HighlightTokenKind kind = HighlightTokenKind::Variable,
                                 bool defaultLibrary = false)
        {
            if (blocks.empty())
                return false;
            return blocks.back()
                .emplace(std::move(name), SlotInfo{slot, isConst, VarPlace::Closure, kind, defaultLibrary})
                .second;
        }

        // 绑定编译期类型参数占位符（声明作用域内只读）。index 指向当前
        // IrGenState::typeParamValues；不占帧 / closure 槽。用于 def/class 声明点与
        // 实例方法声明点的“未特化占位符”绑定。
        bool bindTypeParam(std::u8string name, size_t index,
                           HighlightTokenKind kind = HighlightTokenKind::Variable)
        {
            if (blocks.empty())
                return false;
            return blocks.back()
                .emplace(std::move(name), SlotInfo{index, /*isConst=*/true, VarPlace::TypeParam,
                                                   kind, /*defaultLibrary=*/false})
                .second;
        }

        // ---- 构建：closure 变量 ----

        // 绑定名字到最内层 closure 作用域。已存在 → false。
        // isConst：`const` 定义 → true；import 绑定恒 true（只读）；宿主预置 → 可写。
        bool bindClosureVar(std::u8string name, size_t index, bool isConst = false,
                            HighlightTokenKind kind = HighlightTokenKind::Variable,
                            bool defaultLibrary = false)
        {
            if (closures.empty())
                return false;
            return closures.back()
                .emplace(std::move(name), SlotInfo{index, isConst, VarPlace::Closure, kind, defaultLibrary})
                .second;
        }

        // 本函数作用域是否分配了 closure 变量。
        // 注：生成器**不再消费**这两个函数——「按需创建 closure」现由每函数独立的
        // IrGenState::hasOwnClosure 决定（值来自 closure.hpp 的 irClosurePlanOf 分析结果），
        // 因为它需要逐函数的层栈而不是全局一个标志。API 保留供测试与诊断。
        void setNeedsClosure(bool value) { ownsClosure = value; }
        bool needsClosure() const { return ownsClosure; }

        // 最内层 closure 已绑定的变量个数（import 下标续接用）。
        size_t closureVarCount() const { return closures.empty() ? 0 : closures.back().size(); }

        // 名字在**最内层 closure** 的槽号；未绑定 → nullopt。
        // 只查 closure 层（不经帧层与 builtin 兜底）：模块级 `let` / `const` 的槽号由
        // generateIR 的预扫描（irBindModuleScope）按源码顺序算好，生成该语句时据此取值
        // （docs/grammar/var.md §2）。
        std::optional<size_t> closureVarIndexOf(std::u8string_view name) const
        {
            if (closures.empty())
                return std::nullopt;
            const auto it = closures.back().find(std::u8string(name));
            if (it == closures.back().end())
                return std::nullopt;
            return it->second.index;
        }

        // 当前函数全部块作用域的帧变量总数（帧容量 / 槽号上界；诊断与测试用）。
        size_t frameVarCount() const
        {
            size_t total = 0;
            for (const auto &layer : blocks)
                total += layer.size();
            return total;
        }

        // 最内层块作用域中直接绑定的帧变量槽号（函数级相对序号；不含 closure / builtin）。
        // 调试 metadata 在该块退出前用它取得“这个源码作用域拥有哪些帧变量”。
        std::vector<size_t> currentBlockFrameSlots() const
        {
            std::vector<size_t> slots;
            if (blocks.empty())
                return slots;
            for (const auto &entry : blocks.back())
                if (entry.second.place == VarPlace::Frame)
                    slots.push_back(entry.second.index);
            return slots;
        }

        size_t closureDepth() const { return closures.size(); }
        size_t blockDepth() const { return blocks.size(); }

        // ---- 解析 ----

        std::optional<VarBinding> resolve(std::u8string_view name) const
        {
            // 1. 当前函数帧：块内 → 块外（内层遮蔽外层；外层看不到内层）。只搜索当前
            //    函数体边界之后的块作用域——外层函数的块变量不属于本函数（应经 closure）。
            const std::u8string key(name);
            const size_t blockBase = functionBlockBases.empty() ? 0 : functionBlockBases.back();
            const size_t blockCount = blocks.size() > blockBase ? blocks.size() - blockBase : 0;
            for (size_t depth = 0; depth < blockCount; ++depth)
            {
                const auto &layer = blocks[blocks.size() - 1 - depth];
                if (auto it = layer.find(key); it != layer.end())
                    return VarBinding{it->second.place, it->second.index, 0, it->second.isConst,
                                      it->second.kind, it->second.defaultLibrary};
            }
            // 2. closure 链（最内层 → 最外层；depth = 距离最内层的层数）
            for (size_t depth = 0; depth < closures.size(); ++depth)
            {
                const auto &layer = closures[closures.size() - 1 - depth];
                if (auto it = layer.find(key); it != layer.end())
                    return VarBinding{VarPlace::Closure, it->second.index, depth, it->second.isConst,
                                      it->second.kind, it->second.defaultLibrary};
            }
            // 3. builtin 导出变量（链外静态兜底：下标即 biu_builtin_var_index）
            if (auto index = builtinIndex(name))
                return VarBinding{VarPlace::Builtin, *index, 0, /*isConst=*/true,
                                  builtinHighlightKind(*index), /*defaultLibrary=*/true};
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
        // 一个名字在某一层的落点：槽号 / 下标 + 落点类别 + 是否只读（赋值语句的左值检查用）。
        // place 只在**块层**有意义：普通变量是 Frame（本函数栈帧），被内层函数捕获的
        // 变量是 Closure（本函数 closure 的槽，depth 0）——两者都登记在同一个块层里，
        // 因此块作用域的遮蔽语义不变（docs/grammar/def.md §5）。
        struct SlotInfo
        {
            size_t index = 0;
            bool isConst = false;
            VarPlace place = VarPlace::Frame;
            HighlightTokenKind kind = HighlightTokenKind::Variable;
            bool defaultLibrary = false;
        };

        std::vector<std::unordered_map<std::u8string, SlotInfo>> blocks;   // 帧：控制流级作用域栈
        std::vector<size_t> functionBlockBases; // 每个当前活跃函数体对应的 blocks 起始下标
        std::vector<std::unordered_map<std::u8string, SlotInfo>> closures; // closure：[0] = 最外层
        bool ownsClosure = false;
    };
} // namespace biuc

#endif // BIUC_SCOPE_HPP
