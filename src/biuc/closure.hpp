#ifndef BIUC_CLOSURE_HPP
#define BIUC_CLOSURE_HPP

// 闭包捕获分析（docs/grammar/def.md §5）：一个函数体里**哪些变量被内层函数访问**，
// 这些变量必须注册在**本函数的 closure** 中，内层函数才能沿 closure 链按深度读到。
//
// ---- 为什么需要这个分析 ----
// `def` 的函数体是 module 级的独立 `func.func`（MLIR 不允许嵌套 func.func，且每个函数
// 需要自己的栈帧与 CFG 块）。内层函数运行期只拿得到三个入口值（ctx / callee / args），
// 唯一通向外层的桥就是 **callee 的 __closure**（= 定义处 closure，`biu_callee_closure`
// 读出）。因此「被内层访问的外层变量」不能留在栈帧里（帧随外层调用返回即失效），
// 必须搬进外层函数自己的 closure（随函数对象存活，见 ops.h §8 的
// biu_frame_open_closure 与 §13 的 biu_closure_var_def）。
//
// ---- 层模型（与运行期 closure 链一一对应）----
// 只有**拥有被捕获变量**的函数才压入自己的一层 closure；没有的则不压。定义点在构造
// 函数对象时按同一判据取 closure：外层拥有自己的层 → `biu_frame_closure(frame)`；
// 否则 → `biu_callee_closure(callee)`（= 外层函数的父链起点）。两侧因此逐层对齐
// （docs/grammar/def.md §5 的深度算术）。
//
// ---- 分析范围 ----
// 输入是**一个函数体**（`$IR/def_body`、或 `$IR/func` 的承载 block）。遍历时按块作用域
// 栈解析每个 `Var` 引用：
//   * `commonBlock` / `$IR/if_body` / `$IR/loop_body` 是**块**（压一层块作用域）；
//   * `$IR/def` 是**嵌套函数边界**（其 `$IR/def_body` 与各参数的默认值表达式都算边界）；
//   * 声明点 = `$IR/var_def` 的名字、`$IR/def` 的函数名、`for` 循环的迭代变量、
//     函数参数（本函数体入口的初始声明）。
// 在嵌套边界内引用外层（层号 0）声明 → 标记捕获；引用嵌套边界自己声明的名字不算。
//
// 捕获表按**声明出现顺序**分配 closure 槽号（确定性，与生成顺序一致）。

#include "class.hpp" // $IR/class 家族访问器（类体是捕获边界，见 walkNestedClass）
#include "def.hpp"    // $IR/def 家族访问器
#include "exp.hpp"    // CommonExpId::Var（Var 引用节点的 subId）
#include "loop.hpp"   // $IR/loop 家族访问器
#include "parser.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace biuc
{
    // 一个函数的闭包捕获计划
    struct IrClosurePlan
    {
        // 被捕获的变量名，**按声明出现顺序**排列 → 下标即本函数 closure 的变量槽号
        // （BIU_CLOSURE_VAR_BASE + 下标）。
        std::vector<std::u8string> captured;

        bool ownsClosure() const { return !captured.empty(); }

        std::optional<size_t> slotOf(std::u8string_view name) const
        {
            for (size_t i = 0; i < captured.size(); ++i)
                if (std::u8string_view(captured[i]) == name)
                    return i;
            return std::nullopt;
        }

        bool isCaptured(std::u8string_view name) const { return slotOf(name).has_value(); }
    };

    namespace closure_detail
    {
        // 一次声明在词法栈里的记录：所属**函数层号**（0 = 正在分析的那个函数，
        // 1.. = 内层嵌套函数）——决定「在内层被引用时是否算捕获」。
        struct DeclRecord
        {
            size_t fnDepth = 0;
            size_t declSeq = 0; // 声明出现的先后（决定 closure 槽号，docs/grammar/def.md §5）
        };

        // 「更外层作用域」的层号哨兵（模块级变量 / import 绑定所在层）。
        // 引用落在这一层 → 不是本函数的变量，不参与捕获。
        inline constexpr size_t kOuterFnDepth = static_cast<size_t>(-1);

        // 分析器：块作用域栈 + 函数层号 + 捕获表
        struct Analyzer
        {
            std::vector<std::map<std::u8string, DeclRecord>> scopes;
            size_t fnDepth = 0;
            size_t declSeq = 0;                     // 声明计数器
            IrClosurePlan plan;
            std::vector<std::pair<size_t, std::u8string>> pending; // (声明序号, 名字)

            void pushScope() { scopes.emplace_back(); }
            void popScope()
            {
                if (!scopes.empty())
                    scopes.pop_back();
            }
            // `bodyIsOuterScope`：正在分析的容器本身是**模块作用域**（`$IR/func` 的承载
            // block）时，它声明的变量活在**模块 closure**（链根）而不是栈帧里。此时模块
            // 级声明必须按「更外层声明」处理，否则嵌套 `def` 里的引用会解析到它（它比哨兵
            // 层更近）→ 被误判为「本函数捕获」，生成器随即改走 closure 槽通路，与
            // irBindModuleScope 的模块 closure 登记冲突（def.md §9 的旧缺陷）。
            bool bodyIsOuterScope = false;

            void declare(const std::u8string &name)
            {
                if (scopes.empty() || name.empty())
                    return;
                const size_t seq = declSeq++;
                const size_t depth = (bodyIsOuterScope && fnDepth == 0) ? kOuterFnDepth : fnDepth;
                scopes.back().emplace(name, DeclRecord{depth, seq});
            }

            // 分析收尾：closure 槽号按**声明出现顺序**（不是首次引用顺序）分配，
            // 与生成器逐条发射声明的顺序一致（docs/grammar/def.md §5）。
            void finish()
            {
                std::sort(pending.begin(), pending.end(),
                          [](const auto &lhs, const auto &rhs) { return lhs.first < rhs.first; });
                plan.captured.clear();
                for (const auto &entry : pending)
                    plan.captured.push_back(entry.second);
            }

            // 一个名字引用：在栈内由内向外解析。
            //   * 解析结果是本函数（层号 0）的声明，而当前已在内层（fnDepth > 0）→ 捕获；
            //   * 其余（内层自己的声明 / 更外层的模块作用域 / 未声明）→ 不影响本函数。
            void reference(const std::u8string &name)
            {
                if (name.empty() || fnDepth == 0)
                    return; // 本函数自己的引用不需要捕获
                for (auto it = scopes.rbegin(); it != scopes.rend(); ++it)
                {
                    const auto found = it->find(name);
                    if (found == it->end())
                        continue;
                    if (found->second.fnDepth == 0 && !plan.isCaptured(name) &&
                        std::none_of(pending.begin(), pending.end(),
                                     [&name](const auto &e) { return e.second == name; }))
                        pending.emplace_back(found->second.declSeq, name); // 槽号稍后按声明序定
                    return; // 命中最近的一层即停（遮蔽语义）
                }
            }
        };

        inline bool isRule(const AST &node, const std::u8string_view set, const std::u8string_view name)
        {
            return std::u8string_view(std::get<0>(node.rule)) == set &&
                   std::u8string_view(std::get<1>(node.rule)) == name;
        }

        inline bool isIr(const AST &node, const std::u8string_view name)
        {
            return isRule(node, IR_RULE_SET, name);
        }

        // 表达式子树里的 Var 原子（rule = builtin/expression-stmt、subId = CommonExpId::Var）
        // → 记一次引用。表达式内部不会有嵌套函数定义（def 是语句），故这里只递归找原子。
        inline void walkExpr(const AST &node, Analyzer &an)
        {
            if (isRule(node, BUILTIN_RULE_SET, u8"expression-stmt") &&
                node.subId == static_cast<size_t>(CommonExpId::Var))
            {
                for (const auto &sub : node.subNodes)
                    if (std::holds_alternative<TokenStream::Token>(sub))
                    {
                        an.reference(std::get<TokenStream::Token>(sub).data);
                        return;
                    }
            }
            for (const auto &sub : node.subNodes)
                if (std::holds_alternative<AST>(sub))
                    walkExpr(std::get<AST>(sub), an);
        }

        // 载荷节点里的表达式（$IR/var_type / var_init / def_param_type / def_param_default /
        // def_ret / loop_cond / loop_iterable / if_cond）：统一按「子节点里第一个 AST」取。
        inline void walkPayloadExpr(const AST &container, const std::u8string_view ruleName, Analyzer &an)
        {
            for (const auto &sub : container.subNodes)
            {
                if (!std::holds_alternative<AST>(sub))
                    continue;
                const AST &part = std::get<AST>(sub);
                if (!isIr(part, ruleName))
                    continue;
                for (const auto &inner : part.subNodes)
                    if (std::holds_alternative<AST>(inner))
                    {
                        walkExpr(std::get<AST>(inner), an);
                        break;
                    }
            }
        }

        // 名字载荷（$IR/var_name / $IR/def_name）→ 文本
        inline std::u8string payloadName(const AST &container, const std::u8string_view ruleName)
        {
            for (const auto &sub : container.subNodes)
            {
                if (!std::holds_alternative<AST>(sub))
                    continue;
                const AST &part = std::get<AST>(sub);
                if (!isIr(part, ruleName))
                    continue;
                for (const auto &inner : part.subNodes)
                    if (std::holds_alternative<TokenStream::Token>(inner))
                        return std::get<TokenStream::Token>(inner).data;
            }
            return {};
        }

        // 语句 / 块容器的遍历
        inline void walkBlock(const AST &container, Analyzer &an);

        inline void walkNestedDef(const AST &def, Analyzer &an);
        inline void walkNestedClass(const AST &classNode, Analyzer &an);

        // 类体里的一个成员 —— 在**类体边界**（fnDepth 已 +1）内遍历。
        //   var_def     → 约束 / 初始化式（内层求值，可捕获外层变量）
        //   def         → 复用 walkNestedDef（方法体是独立函数，自带一层）
        //   class       → 递归（嵌套类同样是一次边界）
        //   其余（decorated / enum / interface …）→ 先按表达式收集 Var 引用，
        //                再递归进入其中可能存在的定义节点。
        inline void walkClassMember(const AST &node, Analyzer &an)
        {
            if (isIr(node, u8"def"))
            {
                walkNestedDef(node, an);
                return;
            }
            if (isIr(node, u8"class"))
            {
                walkNestedClass(node, an);
                return;
            }
            if (isIr(node, u8"var_def"))
            {
                walkPayloadExpr(node, u8"var_type", an);
                walkPayloadExpr(node, u8"var_init", an);
                return;
            }
            walkExpr(node, an);
            for (const auto &sub : node.subNodes)
            {
                if (!std::holds_alternative<AST>(sub))
                    continue;
                const AST &child = std::get<AST>(sub);
                if (isIr(child, u8"def") || isIr(child, u8"class") || isIr(child, u8"var_def"))
                    walkClassMember(child, an);
            }
        }

        // 类定义（`$IR/class`）：
        //   定义点（**外层**求值）：mixin 实参、类型特化实参；
        //   类体（**内层**求值）：成员预填充函数里求值成员的初始化 / 装饰器表达式，
        //     因此类体是一次**嵌套边界**（fnDepth + 1）。外层函数的局部变量被类体引用时
        //     必须计入捕获，否则预填充函数的定义处 closure 里没有它（class.md §7）。
        //   成员名**不声明**：类成员不绑定为作用域名字（与 irBindMemberDefinition 一致）。
        inline void walkNestedClass(const AST &classNode, Analyzer &an)
        {
            for (const AST *arg : irClassMixinArgsOf(classNode))
                walkExpr(*arg, an);
            // 类型参数约束在**外层**求值；默认表达式在特化 thunk 内求值（内层边界），
            // 因此默认表达式中的外层局部必须计入捕获（与 def 的 walkNestedDef 同规则）。
            auto walkParamExpr = [&an](const AST &owner, const std::u8string_view ruleName) {
                for (const auto &sub : owner.subNodes)
                {
                    if (!std::holds_alternative<AST>(sub))
                        continue;
                    const AST &part = std::get<AST>(sub);
                    if (!isIr(part, ruleName))
                        continue;
                    for (const auto &inner : part.subNodes)
                        if (std::holds_alternative<AST>(inner))
                        {
                            walkExpr(std::get<AST>(inner), an);
                            break;
                        }
                }
            };
            for (const AST *param : irClassSpecParamsOf(classNode))
                walkParamExpr(*param, u8"def_param_type");

            ++an.fnDepth;
            an.pushScope();
            // 类型参数默认值 thunk 是不带参数的独立函数边界。
            for (const AST *param : irClassSpecParamsOf(classNode))
                walkParamExpr(*param, u8"def_param_default");
            for (const AST *member : irClassMembersOf(classNode))
                walkClassMember(*member, an);
            an.popScope();
            --an.fnDepth;

            // 类名是外层的一个 const 变量声明（定义之后可见）
            an.declare(irClassNameOf(classNode));
        }

        // 一个嵌套函数边界（$IR/def）：参数约束在**外层**求值（定义点），参数默认值与
        // 函数体在**内层**（默认值 thunk 是独立生成的函数，见 docs/grammar/def.md §4）。
        // 处理完再在外层声明函数名。
        inline void walkNestedDef(const AST &def, Analyzer &an)
        {
            // ① 定义点（外层）求值的东西：各参数的**类型约束**。
            //    typeArgList（$IR/def_spec 内）与一般参数（subId 1）都可能有约束。
            auto walkParamConstraints = [&an](const AST &owner, size_t subId) {
                for (const AST *param : irDefParamsOf(owner, subId))
                {
                    // 只走 def_param_type；def_param_default 属内层（下一步单独处理）
                    for (const auto &sub : param->subNodes)
                    {
                        if (!std::holds_alternative<AST>(sub))
                            continue;
                        const AST &part = std::get<AST>(sub);
                        if (!isIr(part, u8"def_param_type"))
                            continue;
                        for (const auto &inner : part.subNodes)
                            if (std::holds_alternative<AST>(inner))
                            {
                                walkExpr(std::get<AST>(inner), an);
                                break;
                            }
                    }
                }
            };
            if (const AST *spec = irDefPartOf(def, u8"def_spec"))
                walkParamConstraints(*spec, 0);
            walkParamConstraints(def, 1);

            // ② 内层边界：默认值表达式 + 函数体
            ++an.fnDepth;
            an.pushScope();
            // 参数名在函数体内可见（它们是内层自己的声明，不算捕获）
            auto declareParams = [&an](const AST &owner, size_t subId) {
                for (const AST *param : irDefParamsOf(owner, subId))
                    an.declare(irDefParamNameOf(*param));
            };
            if (const AST *spec = irDefPartOf(def, u8"def_spec"))
                declareParams(*spec, 0);
            declareParams(def, 1);

            // 默认值表达式：在**内层**求值（thunk 是独立函数），可捕获外层变量
            auto walkParamDefaults = [&an](const AST &owner, size_t subId) {
                for (const AST *param : irDefParamsOf(owner, subId))
                    walkPayloadExpr(*param, u8"def_param_default", an);
            };
            if (const AST *spec = irDefPartOf(def, u8"def_spec"))
                walkParamDefaults(*spec, 0);
            walkParamDefaults(def, 1);

            if (const AST *body = irDefPartOf(def, u8"def_body"))
                walkBlock(*body, an);
            an.popScope();
            --an.fnDepth;

            // ③ 回到外层：函数名是外层的一个 const 变量声明（定义之后可见）
            an.declare(irDefNameOf(def));
        }

        inline void walkStmt(const AST &stmt, Analyzer &an)
        {
            if (isIr(stmt, u8"var_def"))
            {
                // 先求值约束 / 初始化（此时名字还不可见，`let x = x` 的右侧看外层），
                // 再声明名字。
                walkPayloadExpr(stmt, u8"var_type", an);
                walkPayloadExpr(stmt, u8"var_init", an);
                an.declare(payloadName(stmt, u8"var_name"));
                return;
            }
            if (isIr(stmt, u8"def"))
            {
                walkNestedDef(stmt, an);
                return;
            }
            if (isIr(stmt, u8"class"))
            {
                // 类体成员的初始化 / 装饰器表达式在成员预填充函数里求值 → 一次嵌套边界
                walkNestedClass(stmt, an);
                return;
            }
            if (isIr(stmt, u8"return"))
            {
                // 返回值表达式（裸 return 无子节点）同样参与捕获分析；复用 walkExpr，
                // 不引入新作用域或声明，边界/遮蔽/槽号规则保持既有逻辑。
                for (const auto &sub : stmt.subNodes)
                    if (std::holds_alternative<AST>(sub))
                        walkExpr(std::get<AST>(sub), an);
                return;
            }
            if (isIr(stmt, u8"assign"))
            {
                for (const auto &sub : stmt.subNodes)
                    if (std::holds_alternative<AST>(sub))
                        walkExpr(std::get<AST>(sub), an);
                return;
            }
            if (isIr(stmt, u8"exp"))
            {
                for (const auto &sub : stmt.subNodes)
                    if (std::holds_alternative<AST>(sub))
                        walkExpr(std::get<AST>(sub), an);
                return;
            }
            if (isIr(stmt, u8"if"))
            {
                for (const auto &sub : stmt.subNodes)
                {
                    if (!std::holds_alternative<AST>(sub))
                        continue;
                    const AST &branch = std::get<AST>(sub);
                    if (!isIr(branch, u8"if_branch"))
                        continue;
                    walkPayloadExpr(branch, u8"if_cond", an);
                    for (const auto &b : branch.subNodes)
                    {
                        if (!std::holds_alternative<AST>(b))
                            continue;
                        const AST &bodyNode = std::get<AST>(b);
                        if (!isIr(bodyNode, u8"if_body"))
                            continue;
                        an.pushScope(); // 分支体是一个块作用域
                        walkBlock(bodyNode, an);
                        an.popScope();
                    }
                }
                return;
            }
            if (isIr(stmt, u8"loop"))
            {
                walkPayloadExpr(stmt, u8"loop_cond", an);
                walkPayloadExpr(stmt, u8"loop_iterable", an);
                const AST *body = irLoopPartOf(stmt, u8"loop_body");
                an.pushScope(); // 区域体是一个块作用域
                // for 的迭代变量在体内可见（区域自己的声明）
                an.declare(irLoopVarNameOf(stmt));
                if (body != nullptr)
                    walkBlock(*body, an);
                an.popScope();
                return;
            }
            // import / pass / break / continue / macro_* 等：不声明、不引用
            (void)stmt;
        }

        inline void walkBlock(const AST &container, Analyzer &an)
        {
            for (const auto &sub : container.subNodes)
            {
                if (!std::holds_alternative<AST>(sub))
                    continue;
                walkStmt(std::get<AST>(sub), an);
            }
        }
    } // namespace closure_detail

    // 一个函数体 → 捕获计划。
    //   body       函数体容器（`$IR/def_body`，或 `$IR/func` 的承载 block）
    //   paramNames 本函数入口声明的参数名（它们在函数体内可见，属本函数自己的声明）
    //   outerNames 已在**更外层**作用域声明的名字（模块级变量 / import 绑定）：它们本来
    //              就活在 closure 链的根（模块 closure）里，内层函数按深度自然可达，
    //              故**不**需要再捕获一份到本函数自己的 closure。分析器把它们当作
    //              「外层声明」（fnDepth 哨兵），引用它们不会触发捕获。
    //   bodyIsOuterScope  body 本身是**模块作用域**承载 block（`$IR/func` subId 0）时为
    //              true：其中声明的 `let` / `const` / `def` 名落模块 closure（链根），
    //              嵌套 `def` 里对它们的引用按「更外层声明」处理，**不**算本函数捕获。
    inline IrClosurePlan irClosurePlanOf(const AST &body,
                                        const std::vector<std::u8string> &paramNames = {},
                                        const std::vector<std::u8string> &outerNames = {},
                                        bool bodyIsOuterScope = false)
    {
        closure_detail::Analyzer an;
        an.bodyIsOuterScope = bodyIsOuterScope;
        // 更外层先压一层（哨兵层号）：引用落在这里 → 不是本函数的变量，不捕获。
        an.fnDepth = closure_detail::kOuterFnDepth;
        an.pushScope();
        for (const std::u8string &name : outerNames)
            an.declare(name);
        an.popScope();
        an.fnDepth = 0;

        an.pushScope(); // 函数体自己的块作用域（层号 0）
        for (const std::u8string &name : paramNames)
            an.declare(name);
        closure_detail::walkBlock(body, an);
        an.popScope();
        an.finish(); // closure 槽号按声明顺序定序
        return std::move(an.plan);
    }
} // namespace biuc

#endif // BIUC_CLOSURE_HPP
