#ifndef BIUC_BLOCK_CATEGORY_HPP
#define BIUC_BLOCK_CATEGORY_HPP

// commonBlock 的 block-category 转换（docs/compile.md §5.3）：把**连续的、同一分组编号**
// 的语句打包成一个子 block，并校验组内顺序约束。这是 transform 五阶段里 BlockCategory
// 阶段的第一个内置实现（`builtin/commonBlock` 规则）。
//
// ---- 语句的五个分组属性（StmtAttr，parser.hpp）----
//   category  分组编号；0 = 默认分组（不参与分组，原样留在父 block 的列表里）
//   head      允许作为分组的第一条语句          （默认 true）
//   next      允许作为分组内的接续语句（非第一条）（默认 true）
//   tail      必须作为分组的结尾语句            （默认 false）
//   tailable  允许作为 sub-block 的最后一条语句  （默认 true）
// block 节点视为 head = next = tailable = true、tail = false ——即 StmtAttr 的默认值，
// 由 stmtAttrOf 对「非语句节点」返回默认 StmtAttr 表达。
//
// ---- 转换算法（用户规格，§5.3 逐条对应）----
//   1) 分配一个新列表 out；
//   2) 按源码顺序遍历 block 的子节点：
//        a) 默认分组（category == 0）→ 原样追加进 out；
//        b) 非 0 分组 → **先试合并**：out 的最后一项是同一分组编号的 block 节点、
//           该 block 的**最后一条**语句的 tail 不是 true、**且本语句自己的 next 为
//           true** → 把本节点直接追加进那个 block；否则新建一个分组 block 节点
//           （规则与 commonBlock 相同、subId = 分组编号、位置继承首条语句）承载本
//           节点，再把该 block 追加进 out；
//   3) 遍历 out 里**本趟新建**的每个分组 block，校验组内约束（见 validateGroupBlock）；
//   4) out 成为 block 处理后的子节点列表。
//
// **判读说明**：规格把「创建新 block」列在「并入已有 block」之前；若照字面顺序执行，
// 同一语句会被插入两次（刚建好的 block 恰好满足合并条件）。这里按语义理解为
// 「能合并则合并，否则新建」——merging 优先。
//
// **三旗标的角色**（docs/compile.md §5.3.2）：
//   head —— 分组**第一条**必须为 true（`elif` / `else` 为 false → 「无处可依」报错）；
//   next —— **能否并入**已有分组（`ifStmt` 为 false → 每个 `if` 自带新分组）；
//   tail —— 分组**最后一条**必须为 false；命中 tail = true 的分组封口。
// 因此 validateGroupBlock 的「非第一条必须 next = true」是**不变量**（算法已保证），
// 保留作防御检查并可直接单测。
//
// ---- 幂等性 / 标记 ----
// 分组 block 以 `subId = 分组编号` 标记；回调对 `subId != 0` 的 block 直接返回，
// 因此同一阶段重复驱动不会把分组 block 再分组一层（嵌套爆炸）。
//
// ---- 分组产物的降级出口 ----
// 分组 block 的 `rule` 仍是 `builtin/commonBlock`（subId = 分组编号），由该规则的
// SyntaxConvert 分支转成控制流节点（当前只有 category 2 的 if/elif/else →
// `$IR/if`，见 control.hpp / docs/grammar/if.md）。

#include "parser.hpp"
#include "transform.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace biuc
{
    // 规则键 → 可读名（错误消息用；形如 `builtin/pass`）。
    inline std::string stmtRuleName(const RuleKey &rule)
    {
        return std::string(std::get<0>(rule).begin(), std::get<0>(rule).end()) + "/" +
               std::string(std::get<1>(rule).begin(), std::get<1>(rule).end());
    }

    // 语句节点 → 分组属性：在 commonBlock 的语句规则表里按 RuleKey 查。
    //   * 命中 → 该 StmtRule 的属性；
    //   * 未命中（非语句节点：分组 block、或宿主直接构造的树）→ StmtAttr 的默认值，
    //     即「category = 0、head = next = true、tail = false」——block 节点因此天然
    //     可被后续同组语句合并（tail 默认为 false）。
    inline bool isExceptionFinallyStmt(const AST &stmt)
    {
        return std::get<0>(stmt.rule) == BUILTIN_RULE_SET && std::get<1>(stmt.rule) == u8"finallyStmt";
    }

    inline StmtAttr stmtAttrOf(const BlockRule &commonBlock, const AST &stmt)
    {
        for (const auto &rule : commonBlock.subRules)
            if (rule != nullptr && rule->rule == stmt.rule)
                return rule->attr;
        return StmtAttr{};
    }

    // 分组 block 内的约束校验（docs/compile.md §5.3）：
    //   第一条必须 head = true；其余必须 next = true；非最后一条必须 tail = false；
    //   **最后一条必须 tailable = true**（false → 「后面必须还有语句」，如循环标签）。
    // 失败抛带源码位置的 error（位置取**违反约束的那条语句**）。
    // 分组编号取自 block.subId（分组标记同源）。
    inline void validateGroupBlock(const BlockRule &commonBlock, const AST &group)
    {
        size_t count = 0;
        for (const auto &sub : group.subNodes)
            if (std::holds_alternative<AST>(sub))
                ++count;
        if (count == 0)
            return; // 空分组 block 不成立（本阶段不会产生），防御性放行
        size_t index = 0; // 1 起的语句序号（只数 AST 子节点）
        for (const auto &sub : group.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            const AST &stmt = std::get<AST>(sub);
            ++index;
            const StmtAttr attr = stmtAttrOf(commonBlock, stmt);
            const std::string what = stmtRuleName(stmt.rule);
            const std::string cat = std::to_string(group.subId);
            if (index == 1 && !attr.head)
                throw error(*stmt.filename, stmt.position,
                            "分组 block（category = " + cat +
                                "）的第一条语句不允许作为开头（head = false）：" + what);
            if (index > 1 && !attr.next && !(group.subId == 4 && isExceptionFinallyStmt(stmt)))
                throw error(*stmt.filename, stmt.position,
                            "分组 block（category = " + cat + "）的第 " + std::to_string(index) +
                                " 条语句不允许作为接续语句（next = false）：" + what);
            if (index < count && attr.tail)
                throw error(*stmt.filename, stmt.position,
                            "分组 block（category = " + cat + "）的第 " + std::to_string(index) +
                                " 条语句必须作为结尾语句（tail = true）：" + what);
            if (index == count && !attr.tailable)
                throw error(*stmt.filename, stmt.position,
                            "分组 block（category = " + cat + "）的第 " + std::to_string(index) +
                                " 条语句不允许作为结尾出现（tailable = false）：" + what);
        }
    }

    // 转换本体（算法见文件头）。就地改写 block.subNodes；改写后重链子树 parent
    // （linkParentsRec 保留 block 自身的 parent，与 linkParents 不同）。
    inline void applyBlockCategory(BlockRule &commonBlock, AST &block)
    {
        if (block.subId != 0)
            return; // 已是分组 block（幂等：分组产物不再分组）

        // 先扫一遍：没有任何非 0 分组语句 → 真正的恒等变换（不动子节点、不动 parent 链）。
        // 这一步不能省：下面的构建会把子节点 move 进新列表，恒等情况下也必须先知道
        // 「无需重建」才能原样返回。
        bool anyGrouped = false;
        for (const auto &sub : block.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                stmtAttrOf(commonBlock, std::get<AST>(sub)).category != 0)
            {
                anyGrouped = true;
                break;
            }
        if (!anyGrouped)
            return;

        std::vector<ASTSub> out;
        std::vector<size_t> created; // 本趟新建分组 block 在 out 中的下标（待校验）
        out.reserve(block.subNodes.size());

        // out 的最后一项若是「可以并入的分组 block」，返回其指针（用于合并）；
        // 否则返回 nullptr（不同编号 / 是普通语句 / out 为空 / 三条判据任一不满足）。
        //
        // 三条判据：
        //   ① 同一分组编号；
        //   ② 该 block 的**最后一条**语句 tail != true（tail 命中 = 该分组已封口）；
        //   ③ **入组语句自己的 next == true**（next 是「能否作接续语句」的准入判据）。
        // ③ 是 docs/compile.md §5.3.2 的一环：`ifStmt` 的 next = false，故连续两个 `if`
        // 各自成组（而不是被并进同一组再判成「ifStmt 不允许作为接续语句」）。
        const auto mergeTarget = [&commonBlock, &out](const AST &stmt, const StmtAttr &attr) -> AST * {
            if (out.empty() || !std::holds_alternative<AST>(out.back()))
                return nullptr;
            AST &last = std::get<AST>(out.back());
            if (last.rule != commonBlock.rule || last.subId != attr.category)
                return nullptr;
            // category 4 的 finally 按规格 next = false，但它必须能接在 try/except 后；
            // 这里对 finally 放行 ③，其余语句仍严格执行 next。
            if (!attr.next && !(attr.category == 4 && isExceptionFinallyStmt(stmt)))
                return nullptr; // ③ 本语句不允许作接续语句 → 另起新分组
            // 该 block 的「最后一条」语句的 tail 为 true → 必须收尾，另起新分组
            const AST *tailStmt = nullptr;
            for (const auto &item : last.subNodes)
                if (std::holds_alternative<AST>(item))
                    tailStmt = &std::get<AST>(item);
            if (tailStmt != nullptr && stmtAttrOf(commonBlock, *tailStmt).tail)
                return nullptr;
            return &last;
        };

        for (auto &sub : block.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
            {
                out.push_back(sub); // 非 AST 子节点（防御；block 的子节点恒为语句 AST）
                continue;
            }
            AST &stmt = std::get<AST>(sub);
            const StmtAttr attr = stmtAttrOf(commonBlock, stmt);
            if (attr.category == 0)
            {
                out.push_back(std::move(sub)); // 默认分组：原样留在列表里
                continue;
            }
            if (AST *target = mergeTarget(stmt, attr))
            {
                target->subNodes.push_back(std::move(sub)); // 并入紧邻的同号分组
                continue;
            }
            // 新建分组 block：规则与 commonBlock 相同、subId 记分组编号、位置取首条语句
            AST group;
            group.rule = commonBlock.rule;
            group.subId = attr.category;
            group.filename = stmt.filename;
            group.position = stmt.position;
            group.parent = nullptr; // 由 linkParentsRec 重建
            group.subNodes.push_back(std::move(sub));
            created.push_back(out.size());
            out.push_back(std::move(group));
        }

        for (const size_t index : created)
            validateGroupBlock(commonBlock, std::get<AST>(out[index]));

        block.subNodes.swap(out);
        // 子节点已被搬运：重链本子树（linkParentsRec 不会覆盖 block 自己的 parent）
        linkParentsRec(block);
    }

    // 类体（builtin/classBlock）的分组（docs/grammar/class.md §1）：
    // classBlock 是**专用块**（只接受类成员），但分组规则与 commonBlock 一致 —— 这里
    // 复用同一个 applyBlockCategory，且**分组节点仍产出 builtin/commonBlock**，于是
    // 既有的 category 1 出口（装饰器组装 / def / enum / interface / class）原样生效。
    //
    // 属性查表仍用 commonBlock 的语句规则：classStmt 在两处都已注册；mixinStmt 只注册在
    // classBlock 上 → stmtAttrOf 取默认（category 0，不分组），正合「mixin 不参与分组」。
    //
    // `pass` 在类体里是无操作占位语句：必须在分组前从 classBlock 的子节点中移除，否则
    // 它会隔断 @decorator 与被装饰定义，也会让类成员列表看到一条非成员语句。
    //
    // 幂等：已含分组节点的类体直接跳过（本回调会对每个 commonBlock 各跑一次）。
    inline void removeClassBlockPasses(AST &block)
    {
        bool hasPass = false;
        for (const auto &sub : block.subNodes)
            if (std::holds_alternative<AST>(sub) &&
                std::get<AST>(sub).rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"pass"})
            {
                hasPass = true;
                break;
            }
        if (!hasPass)
            return;
        std::vector<ASTSub> out;
        out.reserve(block.subNodes.size());
        for (auto &sub : block.subNodes)
        {
            if (std::holds_alternative<AST>(sub) &&
                std::get<AST>(sub).rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"pass"})
                continue;
            out.push_back(std::move(sub));
        }
        block.subNodes.swap(out);
        linkParentsRec(block);
    }

    inline void applyClassBlockCategory(BlockRule &commonBlock, AST &node)
    {
        for (auto &sub : node.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            AST &child = std::get<AST>(sub);
            if (child.rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"classBlock"})
            {
                removeClassBlockPasses(child);
                bool grouped = false;
                for (const auto &c : child.subNodes)
                    if (std::holds_alternative<AST>(c) &&
                        std::get<AST>(c).rule == commonBlock.rule)
                    {
                        grouped = true;
                        break;
                    }
                if (!grouped)
                    applyBlockCategory(commonBlock, child);
            }
            applyClassBlockCategory(commonBlock, child);
        }
    }

    // `builtin/commonBlock` 的 BlockCategory 阶段回调（compile.hpp 的规则表装配用）。
    // 捕获 commonBlock 的 shared_ptr：后续 initVarsStmt / initAssignStmt 追加的语句
    // 规则仍在同一对象上，因此始终可见。
    inline std::function<void(CompileContext &, AST &)> makeBlockCategoryCallback(BlockRule::Ptr commonBlock)
    {
        return [commonBlock](CompileContext &, AST &node) {
            if (commonBlock == nullptr)
                return;
            applyBlockCategory(*commonBlock, node);
            // 类体也要分组（docs/grammar/class.md §1）：分组节点仍是 builtin/commonBlock，
            // 于是装饰器 / 定义的 category 1 出口对它一视同仁。
            applyClassBlockCategory(*commonBlock, node);
        };
    }
} // namespace biuc

#endif // BIUC_BLOCK_CATEGORY_HPP
