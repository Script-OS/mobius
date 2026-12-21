// 编译上下文与 transform 管线（docs/compile.md §2/§3/§4/§5/§6.4）
//
// 本头文件定义编译一个 module 所需的独立编译上下文（CompileContext）：
//   - 词法读取器（①：TokenStream，经 Tokenizer 构造，docs/compile.md §2）
//   - 可扩展的语法解释环境（②：block / expression 规则表，macro 可注入）
//   - 可扩展的 transform 规则表（③：TransformStage / TransformRule，按 RuleKey
//     索引、五阶段回调，macro 可注入；类型定义见 transform.hpp）
//   - 公开内容登记表（publics：非下划线开头名称，docs/compile.md §4）
//
// 构造时装配内置环境（docs/grammar/parser.md §8、docs/grammar/exp.md、
// docs/grammar/macro.md §3.3）：commonBlock = expression-stmt + pass + 宏文法系列；
// expression-stmt 的 commonExp 一般表达式文法（14 层运算符优先级表 + Var/Int/Str/Self/self
// 原子 + not/is/and/xor/or/await 六个词形运算符关键字，Self/self 亦为保留关键字）由
// initCommonExp 装配（exp.hpp）；
// initMacrosStmt 同时注册三条内置 macro 语句规则的 transform TransformRule（语义
// 检查回调校验根 block 放置、SyntaxConvert 回调把语句转换为 $IR/macro_* 追加到
// macro 入口 block，见 macro.hpp；test/grammar_test_util.hpp 的 makeStandardBlock 为其复刻）。
//
// transform 各阶段行为：语义检查阶段已拆分独立（semanticCheck，返回 import 列表；
// import 目标由规则回调登记进 imports 成员，compile() 在语义检查后 emit+等待，
// 见 compile_manager.cpp）；SyntaxConvert 管线机制已实现（convertNode 后序递归 +
// 注册逆序循环，见 runTransforms），现注册四条路径：构造时先注册 builtin/moduleRoot
// 转换规则（最先注册 → 应用逆序最后执行，仅把根 rule 改为 $IR/module），再注册
// builtin/commonBlock 转换规则（把 moduleRoot 子0/子1 两个顶层 commonBlock 包装为
// $IR/func），随后 builtin/pass → $IR/pass 与 builtin/expression-stmt → $IR/exp
// （表达式语句，仅语句层，见 exp.hpp initExpStmtTransforms）；initMacrosStmt 为三条
// 内置 macro 语句规则挂载 SyntaxConvert（向 moduleRoot 子1 追加 $IR/macro_*）；其余
// 阶段留空。macro-import 经编译器注释 #biu:macro 触发（parseCompilerComments，
// docs/compile.md §6.4；支持 ROOT/LIBS 头，返回 ModulePath 列表；解析后 tokenizer
// 重置到文件开始），宏入口实际注入（JIT）未实现；AST→MLIR 降级已实现（generateIR，
// mlir_gen.hpp + mlir_util.hpp + mlir_exp.hpp，MLIR C++ API：输入 MLIRContext&、
// 返回 OwningOpRef<ModuleOp>），并接入 compile()；表达式语句经栈式求值降级
//（帧即求值栈，docs/grammar/exp.md §9）；import 语句已实现
//（docs/compile.md §6.1/§10 与 docs/roadmap.md §1）。

#ifndef BIUC_COMPILE_HPP
#define BIUC_COMPILE_HPP

#include <fstream>
#include <memory>
#include <sstream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "parser.hpp"
#include "tokenizer.hpp"
#include "macro.hpp"
#include "exp.hpp"
#include "import.hpp"
#include "var.hpp"
#include "assign.hpp"
#include "control.hpp"
#include "def.hpp"
#include "return.hpp"
#include "exception.hpp"
#include "enum.hpp"
#include "interface.hpp" // interface 定义语句与 interfaceBlock（docs/grammar/interface.md）
#include "class.hpp"      // 类定义语句与 classBlock（docs/grammar/class.md）
#include "decorator.hpp" // 装饰器语句与 $IR/decorated（docs/grammar/decorator.md）
#include "loop.hpp"
#include "block_category.hpp"
#include "transform.hpp"
#include "package.hpp"

namespace biuc
{
    // 公开内容判定 isPublicName 见 import.hpp（docs/compile.md §4；import 的 from-引入
    // 检查复用同一实现）。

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
    // 另含关键字词表（keywords，tokenizer 子类型判定用）、公开内容登记表（publics）
    // 与 import 目标收集表（imports：语义检查阶段由规则回调登记，semanticCheck 返回）。
    struct CompileContext
    {
        TokenStream lexer;
        std::shared_ptr<std::set<std::u8string>> keywords;
        std::vector<BlockRule::Ptr> blocks;
        std::vector<Expression::Ptr> expressions;
        BlockRule::Ptr commonBlock;
        std::vector<TransformRule> transforms;
        std::vector<PublicEntry> publics;
        // import 目标收集表（docs/compile.md §5/§6.1）：语义检查阶段（semanticCheck）
        // 中各规则回调（签名 void(CompileContext&, AST&)）把 import 目标登记到此，
        // semanticCheck 结束后返回本列表，由 compile() 对每个目标 emit + co_await。
        // 当前无 import 语句规则注册（语法未实现），恒为空——机制本身已实现可测。
        std::vector<package::ModulePath> imports;
        // import 语句的编译期状态（docs/grammar/import.md §3）：语义检查登记的解析结果、
        // 当前模块根 scope 与目标 publics；targets 指向上面的 imports 成员
        //（同一份依赖目标列表，语义检查后由 compile() 取出 emit）。
        ImportState importState;

        // 从文件路径构造（文件词法读取器；docs/compile.md §2 组件①）。
        explicit CompileContext(const std::string &filename)
            : CompileContext(TokenStream(Tokenizer(filename, std::make_unique<std::ifstream>(filename), false)))
        {
        }

        // 从文件名与内存源码构造（LSP 未保存文档 / 测试用）：语义与构造 TokenStream
        // 的路径完全相同，仅将磁盘 ifstream 换成 istringstream。
        explicit CompileContext(const std::string &filename, const std::string &source)
            : CompileContext(TokenStream(Tokenizer(filename, std::make_unique<std::istringstream>(source), false)))
        {
        }

        // 从已有 TokenStream 构造（测试 / REPL 复用）。
        explicit CompileContext(TokenStream &&lexer)
            : lexer(std::move(lexer)),
              keywords(std::make_shared<std::set<std::u8string>>())
        {
            initStandardTokenStream(this->lexer, keywords);
            importState.targets = &imports; // 依赖目标共用同一列表（docs/grammar/import.md §3）

            // 顶层语法装配（docs/grammar/parser.md §8、docs/grammar/exp.md）。
            auto commonExp = std::make_shared<Expression>();
            commonExp->rule = RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"};
            // commonExp 一般表达式文法（docs/grammar/exp.md）：14 层运算符优先级表、
            // Var/Int/Str/Self/self 原子（Self = 关键字原子，表示当前类型的 TypeVar；
            // self 读取当前函数对象接收者槽）与 not/is/and/xor/or/await 六个词形运算符关键字。与 macro.hpp
            // 平行：装配函数在 test/grammar_test_util.hpp 的 makeStandardBlock 复刻处同样调用。
            initCommonExp(commonExp, keywords);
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
            // macro stmt 三条语句规则，并在 transforms 表注册三条宏语句规则的 transform
            // TransformRule（语义检查回调校验根 block 放置、SyntaxConvert 回调把语句
            // 转换为 $IR/macro_* 追加到 macro 入口 block，见 macro.hpp）。
            //
            // $IR 规则集转换（docs/compile.md §3/§5）：moduleRoot 规则最先注册、
            // commonBlock 规则次之、macro 规则最后（initMacrosStmt）——SyntaxConvert
            // 按注册逆序应用：macro 规则先向 moduleRoot 子1（macro 入口 block）追加
            // $IR/macro_* 节点，commonBlock 规则把子0/子1 两个顶层 commonBlock 包装为
            // $IR/func，moduleRoot 规则（最后执行）把根 rule 改为 $IR/module 收齐。
            transforms.push_back(TransformRule{
                RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"}, // 最先注册 → 应用逆序最后执行
                std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                [](CompileContext &, AST &node) -> std::vector<AST> {
                    // node：builtin/moduleRoot；两个子节点已由 commonBlock 转换规则
                    // 包装为 $IR/func（subId 0 = biu_module$init$ 入口、subId 1 =
                    // biu_module$macro$ 入口）——本回调仅把根 rule 改为 $IR/module。
                    node.rule = RuleKey{IR_RULE_SET, u8"module"};
                    return {std::move(node)}; // 恰 1 个节点 → 根替换（wrong rule. 检查通过）
                },
            });
            // builtin/commonBlock 转换规则：**BlockCategory 阶段**把连续的同号分组语句
            // 打包成子 block（docs/compile.md §5.3；属性见 parser.hpp 的 StmtAttr），
            // **SyntaxConvert 阶段**按 subId 二分：
            //   * subId == 0（普通 block）→ moduleRoot 子0/子1 两个顶层 commonBlock 包装为
            //     $IR/func（subId = 在 parent.subNodes 中的下标 0/1，block 作 subNodes[0] 并
            //     置空 parent——父链由后续 linkParents 重建）；非顶层 commonBlock（语句体，
            //     已被 control.hpp 展平进 $IR/if_body）原样返回；
            //   * subId != 0（**分组 block**）→ 组装成控制流节点：当前只有 category 2 的
            //     if/elif/else 链 → `$IR/if`（control.hpp 的 irMakeIfFromGroup，
            //     docs/grammar/if.md §2）。此时子节点已由控制语句规则降级为
            //     $IR/if_branch（控制语句在 ctor 末尾注册 → SyntaxConvert 最先应用）。
            //
            // **一个 RuleKey 只能有一条 TransformRule**：runNodeDriven 按 RuleKey 找第一条
            // 匹配即 break，同键的第二条规则在节点驱动阶段永不触发。故 BlockCategory 与
            // 分组降级都不另起表项，而是补在本条规则的对应位上。
            transforms.push_back(TransformRule{
                RuleKey{BUILTIN_RULE_SET, u8"commonBlock"},
                std::nullopt,
                makeBlockCategoryCallback(commonBlock), // ← BlockCategory（docs/compile.md §5.3）
                std::nullopt, std::nullopt,
                [](CompileContext &, AST &node) -> std::vector<AST> {
                    // 分组 block 按**分组编号**分派降级出口（编号与语句属性的 category 同源）：
                    //   1 → defStmt / enumStmt（同组号，靠 tail 各自收尾；按**唯一子节点的
                    //       规则**分派：$IR/def → 展平（def.md §2）、$IR/enum → 展平（enum.md §2））
                    //   2 → if-elif-else 链 → $IR/if（control.hpp）
                    //   3 → 循环/块区域（含可选标签）→ $IR/loop（loop.hpp）
                    //   4 → try / except / finally → $IR/try（exception.hpp）
                    if (node.subId == 1)
                    {
                        // category 1 的组 = [N × $IR/decorator, 1 × 定义]（docs/grammar/decorator.md §2）：
                        // 装饰器可叠加多层；定义必须在最后且唯一（已由 decoratorStmt 的
                        // tailable=false 与定义的 tail=true 在 BlockCategory 阶段保证，
                        // 这里再防御性校验一次）。
                        std::vector<const AST *> decorators;
                        const AST *definition = nullptr;
                        for (const auto &sub : node.subNodes)
                        {
                            if (!std::holds_alternative<AST>(sub))
                                continue;
                            const AST &part = std::get<AST>(sub);
                            if (irIsDecoratorNode(part))
                            {
                                decorators.push_back(&part);
                                continue;
                            }
                            if (definition != nullptr)
                                throw error(*part.filename, part.position,
                                            "分组 block（category = 1）只能含一条定义"
                                            "（def / enum / interface）（docs/grammar/decorator.md §1）");
                            definition = &part;
                        }
                        if (definition == nullptr)
                            throw error(*node.filename, node.position,
                                        "分组 block（category = 1）缺少 def / enum / interface 语句"
                                        "（docs/grammar/interface.md §2）");
                        // 含装饰器 → 组装 $IR/decorated（装饰链在代码生成阶段应用）
                        if (!decorators.empty())
                            return {irMakeDecoratedFromGroup(node)};
                        if (irIsEnumNode(*definition))
                            return {irMakeEnumFromGroup(node)}; // enum 定义（展平，docs/grammar/enum.md §2）
                        if (irIsInterfaceNode(*definition))
                            return {irMakeInterfaceFromGroup(node)}; // interface 定义（展平，interface.md §2）
                        if (irIsClassNode(*definition))
                            return {irMakeClassFromGroup(node)}; // class 定义（展平，docs/grammar/class.md §1）
                        return {irMakeDefFromGroup(node)};      // 函数定义（展平，docs/grammar/def.md §2）
                    }
                    if (node.subId == 2)
                        return {irMakeIfFromGroup(node)};
                    if (node.subId == 3)
                        return {irMakeLoopFromGroup(node)};
                    if (node.subId == 4)
                        return {irMakeTryFromGroup(node)};
                    if (node.subId != 0)
                        throw error(*node.filename, node.position,
                                    "未知的分组编号（category = " + std::to_string(node.subId) +
                                        "）：只有 1（函数定义 / enum 定义）、2（条件控制）与 "
                                        "3（循环/块区域）、4（异常处理）有降级出口");
                    if (node.parent == nullptr ||
                        node.parent->rule != RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"})
                        return {std::move(node)}; // 非顶层 commonBlock：恒等返回
                    size_t subId = 0;
                    for (size_t i = 0; i < node.parent->subNodes.size(); ++i)
                        if (std::holds_alternative<AST>(node.parent->subNodes[i]) &&
                            &std::get<AST>(node.parent->subNodes[i]) == &node)
                        {
                            subId = i;
                            break;
                        }
                    AST func;
                    func.rule = RuleKey{IR_RULE_SET, u8"func"};
                    func.subId = static_cast<decltype(func.subId)>(subId);
                    func.filename = node.filename;
                    func.position = node.position;
                    func.subNodes = {std::move(node)};
                    std::get<AST>(func.subNodes[0]).parent = nullptr; // 父链由后续 linkParents 重建
                    return {std::move(func)}; // 恰 1 节点 → 替换进 moduleRoot.subNodes[下标]
                },
            });
            // builtin/pass → $IR/pass（无操作语句）：$IR/func 的 body 现在会递归降级，
            // pass 必须降到 $IR 才能通过生成侧的规则表（docs/compile.md §3）。
            transforms.push_back(TransformRule{
                RuleKey{BUILTIN_RULE_SET, u8"pass"},
                std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                [](CompileContext &, AST &node) -> std::vector<AST> {
                    node.rule = RuleKey{IR_RULE_SET, u8"pass"};
                    return {std::move(node)};
                },
            });
            // builtin/expression-stmt → $IR/exp（表达式语句，docs/grammar/exp.md §9）：
            // 仅语句层（直接挂在 commonBlock 下）替换，表达式内部节点同规则但恒等返回；
            // 晚于 builtin/commonBlock 注册 → SyntaxConvert 阶段早于其包装执行。
            initExpStmtTransforms(transforms);
            initMacrosStmt(commonBlock, keywords, transforms);
            // import 语句（docs/grammar/import.md）：四条语句规则 + 语义检查 / 变量名
            // 注册 / 语法转换三阶段回调（就地替换为 $IR/import，早于 commonBlock 包装）。
            // 变量定义与初始化语句（docs/grammar/var.md）：let / const 两条语句规则 +
            // 语义检查 / 变量名查重（当前控制流级词法作用域）/ 语法转换三阶段回调。
            // 注册于 initImportsStmt 之前（import 保持「早于 commonBlock 包装应用」的既有
            // 约定）。需要 commonExp 作为类型约束与初始化子表达式的语法。
            initVarsStmt(commonBlock, commonExp, keywords, transforms);
            // 赋值语句（docs/grammar/assign.md）：`commonExp + "=" + commonExp`。
            // 逆序匹配意义：在 vars 之后注册 → 比 let/const 与 expression-stmt **先**尝试
            //（`a = 1` 必须先试赋值，表达式语句会在 `=` 处失败）；首 token 为关键字者
            //（let/const/macro/import/pass）与之不重叠。
            initAssignStmt(commonBlock, commonExp, keywords, transforms);
            initImportsStmt(commonBlock, keywords, transforms);
            // 条件控制语句（docs/grammar/if.md）：if / elif / else 三条 category = 2 的
            // 语句规则 + 语义检查 / 语法转换（→ $IR/if_branch）。注册在 import 之后 →
            // SyntaxConvert **最先**应用：分组 block 组装成 $IR/if 时（commonBlock 规则，
            // 注册早 → 应用晚），其子节点已是 $IR/if_branch。语句体用 commonBlock 自递归。
            initControlStmt(commonBlock, commonExp, keywords, transforms);
            // 循环 / 块区域控制语句（docs/grammar/loop.md）：while / for / block / label /
            // break / continue 六条规则（前三条 category = 3 + 缩进子块，后三条无子块）。
            // 注册在 initControlStmt 之后 → SyntaxConvert 应用更早：分组 block（category 3）
            // 组装成 $IR/loop 时（commonBlock 规则，注册早 → 应用晚），其子节点已是
            // $IR/loop_while / loop_for / loop_block / loop_label。
            initLoopStmt(commonBlock, commonExp, keywords, transforms);
            // 函数定义语句（docs/grammar/def.md）：defStmt（category = 1 + 缩进子块），
            // 规则名 defStmt、属性 {1, true, true, true, true}；三阶段回调（语义检查 /
            // 变量名注册（const）/ → $IR/def）。注册在 initLoopStmt 之后 → SyntaxConvert
            // 应用最早：分组 block（category 1）组装成 $IR/def 时（commonBlock 规则，
            // 注册早 → 应用晚），其子节点已是 $IR/def。
            initDefStmt(commonBlock, commonExp, keywords, transforms);
            // 返回语句（docs/grammar/return.md）：returnStmt（category = 0，无缩进子块），
            // `Keyword("return") + (refExp | commonExp)(0, 1)`；三阶段回调（语义检查
            // 含「只能在 def 函数体内」+ → $IR/return）。注册在 initDefStmt 之后 →
            // SyntaxConvert 应用最早；首 token 是关键字，与既有规则不重叠。
            initReturnStmt(commonBlock, commonExp, keywords, transforms);
            initExceptionStmt(commonBlock, commonExp, keywords, transforms);
            // enum 定义语句与 enum 专用 block（docs/grammar/enum.md）：`enumBlock` 只装配
            // enumItem（**没有** expression 规则）、`enumStmt` 属性 {1, true, true, true,
            // true} + 缩进子块 = enumBlock；三阶段回调（语义检查 / 变量名注册（const）/
            // → $IR/enum）。注册在 initReturnStmt 之后 → SyntaxConvert 应用最早；
            // 首 token 是保留关键字 `enum`，与既有规则不重叠。返回的 enumBlock 注册进
            // 语法解释环境的 block 表（第二个内置 block）。
            BlockRule::Ptr enumBlock = initEnumStmt(commonBlock, keywords, transforms);

            // interface 定义语句与 interface 专用 block（docs/grammar/interface.md）：
            // `interfaceBlock` 只装配 iVar / iFunc（**没有** expression 规则）、
            // `interfaceStmt` 属性 {1, true, true, true, true} + 缩进子块 = interfaceBlock；
            // 三阶段回调（语义检查 / 变量名注册（const）/ → $IR/interface）。注册在
            // initEnumStmt 之后 → SyntaxConvert 应用最早；首 token 是保留关键字
            // `interface`，与既有规则不重叠。返回的 interfaceBlock 注册进语法解释环境的
            // block 表（第三个内置 block）。
            BlockRule::Ptr interfaceBlock =
                initInterfaceStmt(commonBlock, commonExp, keywords, transforms);

            // 类定义语句与 classBlock（docs/grammar/class.md）：`classBlock` 复用
            // commonBlock 已注册的 let/const/def/enum/interface 规则对象（同一 shared_ptr），
            // 追加 mixinStmt 与 classStmt（自递归 → 类可嵌套）；**没有** expression 规则。
            // `classStmt` 属性 {1, true, true, true, true} + 缩进子块 = classBlock；
            // 三阶段回调（语义检查 / 类名注册（const）/ → $IR/class）。注册在
            // initDecoratorStmt 之前 → SyntaxConvert 应用晚于装饰器规则，于是
            // category 1 分组出口看到的子节点已是 `$IR/decorator`。
            BlockRule::Ptr classBlock = initClassStmt(commonBlock, commonExp, keywords, transforms);

            // 装饰器语句（docs/grammar/decorator.md）：`macro stmt decoratorStmt None
            // Symbol("@") + commonExp`，属性 {category=1, head, next, tail=false,
            // tailable=false} → 与它装饰的定义（def / enum / interface / class）同属一个
            // category 1 分组，可叠加多层。**最后注册** → parse 最先尝试（`@` 不是任何其它
            // 规则的首 token）；SyntaxConvert 也最先应用，于是分组出口看到的子节点已经是
            // `$IR/decorator`（compile.hpp 的 category 1 分支据此组装 `$IR/decorated`）。
            initDecoratorStmt(commonBlock, commonExp, keywords, transforms);
            // 类体里也要能写装饰器（`@classmethod`）：decoratorStmt 直到上一步才注册，
            // 故在此把它追加进 classBlock（docs/grammar/class.md §6）。
            classAttachDecoratorStmt(commonBlock, classBlock);

            blocks.push_back(commonBlock); // blocks[0] 恒为解析入口 commonBlock
            blocks.push_back(enumBlock);
            blocks.push_back(interfaceBlock);
            blocks.push_back(classBlock);
            expressions.push_back(commonExp);
        }

        // 顶层解析：commonBlock->parse(lexer, 0)（多行模式：跳过 EOL、
        // 逆序匹配子规则、EOF 结束；失败抛异常，docs/compile.md §2）。
        std::optional<AST> parseTopLevel(bool preserveComments = false)
        {
            const int commentStart = lexer.getPos();
            AST fileRoot = commonBlock->parse(lexer, 0);
            std::vector<CommentTrivia> comments;
            if (preserveComments)
                comments = lexer.commentsInRange(commentStart, lexer.getPos());
            // 文件名与位置先取副本：subNodes 初始化式里 std::move(fileRoot) 会搬走
            // fileRoot.filename，若第二个元素再读 fileRoot.filename 就得到 NULL
            //（聚合初始化的求值顺序；NULL 文件名会让后续错误消息 / debug() 崩溃）。
            // 位置同理——包装节点自身没有源位置，继承文件根 block 的位置（首 token，
            // 通常 1:1）：这是 MLIR `FileLineColLoc` / DWARF 行表的可用锚点，也让
            // `$IR/module` 与 `biu_module$macro` 入口不再带 line 0（docs/compile.md §11）。
            std::shared_ptr<std::string> filename = fileRoot.filename;
            Tokenizer::CodePosition position = fileRoot.position;
            return AST{
                .rule = RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"},
                .subId = 0,
                .filename = filename,
                .position = position,
                .subNodes = {
                    std::move(fileRoot), // 文件根block默认用于承载biu_module$init入口
                    AST{
                        .rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"},
                        .subId = 0,
                        .filename = filename,
                        .position = position,
                        .subNodes = {},
                    }, // 增补一个节点，用于承载biu_module$macro入口
                },
                .comments = std::move(comments),
            };
        }

        // 编译器注释解析（docs/compile.md §6.4）：文件开头「空行 / #! 行 / #biu: 行」
        // 构成的注释段；段结束 = EOF / 非 EOL token（普通代码行）/ 其它 '#' 注释行
        //（规格字面：仅 空行、#!、#biu: 属于段）。解析完成后将 tokenizer 重置到文件
        // 开始（reset(0)，由本解析函数完成）。
        //
        // 每条 #biu:macro 指令的 qualified_name 支持 ROOT/LIBS 头（首段恰为 "ROOT" /
        // "LIBS" → Prefix::ROOT / Prefix::LIBS，其余段为解析名；无头 → UNKNOWN，
        // docs/module.md §1），经 resolver 解析为 ModulePath；解析失败（module 不存在、
        // LIBS 裸头等）静默跳过。返回已解析目标的 ModulePath 列表（顺序与指令一致）；
        // 格式错误（未知指令、缺少模块名、非法段、以 '.' 结尾、多余内容）抛
        //「编译器注释格式错误：…」（file:row:col: 格式，rc 1 语义）。
        std::vector<package::ModulePath> parseCompilerComments(const package::ModulePath &current, package::ModuleResolver &resolver)
        {
            std::vector<package::ModulePath> result;
            while (true)
            {
                auto token = lexer.next();
                if (token.type == Tokenizer::TokenType::EndOfFile)
                    break;
                if (token.type != Tokenizer::TokenType::EOL)
                    break; // 普通代码行 → 注释段结束
                if (!token.data.starts_with(u8"#biu:"))
                {
                    if (token.data.starts_with(u8"#!"))
                        continue; // 兼容性内容，忽略（无实际语义）
                    break;        // 其它 '#' 注释行 → 不符合段规则 → 段结束（规格字面）
                }
                // 指令解析：#biu:<命令字> <qualified_name>；命令字须为 "macro"。
                size_t i = 5; // 跳过 "#biu:" 前缀
                auto skipWs = [&] {
                    while (i < token.data.size() && (token.data[i] == u8' ' || token.data[i] == u8'\t'))
                        ++i;
                };
                auto word = [&] {
                    size_t j = i;
                    while (j < token.data.size() && token.data[j] != u8' ' && token.data[j] != u8'\t')
                        ++j;
                    std::u8string w = token.data.substr(i, j - i);
                    i = j;
                    return w;
                };
                skipWs();
                if (word() != u8"macro")
                    throw error(*lexer.filename, token.position, "编译器注释格式错误：未知指令（当前仅支持 #biu:macro <模块名>）");
                skipWs();
                if (i >= token.data.size())
                    throw error(*lexer.filename, token.position, "编译器注释格式错误：缺少模块名");
                // qualified_name：'.' 分隔的标识符段；每段须全段匹配 IdentifierRE
                //（关键字不再受限——ModuleResolver 已移除关键字列表，docs/module.md §1/§5）。
                std::vector<std::u8string> parts;
                while (true)
                {
                    size_t j = i;
                    while (j < token.data.size() && token.data[j] != u8'.' && token.data[j] != u8' ' && token.data[j] != u8'\t')
                        ++j;
                    std::u8string seg = token.data.substr(i, j - i);
                    regexp::MatchResult matched;
                    bool fullMatch = regexp::regexp_match(seg, matched, biuc::constants::IdentifierRE) &&
                                     (matched[0].second - matched[0].first) == seg.length();
                    if (!fullMatch)
                        throw error(*lexer.filename, token.position, "编译器注释格式错误：模块名段不是有效标识符：" + std::string(seg.begin(), seg.end()));
                    parts.push_back(seg);
                    if (j < token.data.size() && token.data[j] == u8'.')
                    {
                        i = j + 1;
                        if (i >= token.data.size())
                            throw error(*lexer.filename, token.position, "编译器注释格式错误：模块名不能以 '.' 结尾");
                        continue;
                    }
                    i = j;
                    break;
                }
                skipWs();
                if (i != token.data.size())
                    throw error(*lexer.filename, token.position, "编译器注释格式错误：模块名后存在多余内容");
                // ROOT/LIBS 头判定（docs/module.md §1）：首段恰为 "ROOT" / "LIBS" →
                // 对应 Prefix，其余段为解析名；否则整体按 UNKNOWN 解析。非首段的
                // ROOT/LIBS 为普通标识符段。
                package::Prefix prefix = package::Prefix::UNKNOWN;
                std::vector<std::u8string> queryParts = std::move(parts);
                if (!queryParts.empty() && queryParts[0] == u8"ROOT")
                {
                    prefix = package::Prefix::ROOT;
                    queryParts.erase(queryParts.begin());
                }
                else if (!queryParts.empty() && queryParts[0] == u8"LIBS")
                {
                    prefix = package::Prefix::LIBS;
                    queryParts.erase(queryParts.begin());
                }
                package::ModulePath query{current.package, std::move(queryParts), std::nullopt, false};
                auto target = resolver.resolveModule(current, prefix, query);
                if (!target)
                    continue; // 解析失败（module 不存在 / LIBS 裸头空 parts）→ 静默跳过
                result.push_back(std::move(*target));
            }
            lexer.reset(0); // 重置到文件开始（由本解析函数完成），供后续正常编译流程使用
            return result;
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

        // 节点驱动：先序遍历 AST 树（逆序压栈 → 弹栈按源码顺序），逐节点按 RuleKey
        // 分发到 transforms 表对应规则的该阶段回调（规则表按 RuleKey 索引，规则唯一）。
        void runNodeDriven(AST &root, TransformStage stage)
        {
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
        }

        // 语义检查阶段（docs/compile.md §5/§6.1）：独立于 runTransforms 拆分——
        // linkParents 建立 parent 链（parser.md §3.1）→ 节点驱动 SemanticCheck 阶段。
        // 语义检查回调（TransformRule::semanticCheck，签名 void）把 import 目标登记进
        // imports 成员；本方法返回 import 列表（docs/compile.md §6.1：语义检查后
        // compile() 对每个 import 目标 emit + co_await，再继续 runTransforms）。
        // import 语句语法尚未实现（无 import 规则注册）→ 本轮恒返回空列表；
        // 机制本身已实现（compile_test 以自定义规则回调验证）。
        std::vector<package::ModulePath> semanticCheck(AST &root)
        {
            linkParents(root);
            runNodeDriven(root, TransformStage::SemanticCheck);
            return std::move(imports);
        }

        // import 绑定解析（docs/grammar/import.md §3）：在全部 import 目标编译完成之后由
        // compile() 调用——用目标 module 的 publics 校验 `from … import v` 的变量确实存在
        //（含 builtin 的静态公开表），并把结果保存在 importState.results 供后续阶段使用。
        void resolveImportBindings(const std::vector<ResolvedImport> &results)
        {
            biuc::resolveImportBindings(importState, results);
        }

        // transform 管线（docs/compile.md §5）：先 linkParents 建立 parent 链（parser.md
        // §3.1，幂等；语义检查阶段已拆分独立为 semanticCheck，compile() 在其后调用），
        // 再按阶段顺序驱动其余节点驱动阶段与语法转换；内层遍历方式按阶段要求选择：
        //   - 节点驱动（BlockCategory / VarRegister / VarAnalysis）：按源码顺序先序
        //     遍历 AST 树，逐节点按 RuleKey 匹配 transforms 表并调用该阶段回调；
        //   - 规则驱动（SyntaxConvert）：按注册逆序逐条规则、对整棵树后序递归转换
        //     （convertNode）：AST 子节点先转换、结果 splice 进父节点、非 AST 子节点
        //     （token）原样保留；仅对规则匹配的节点（ast.rule == transformer.rule）调用
        //     syntaxConvert 回调，不匹配节点直接恒等返回；根转换结果必须恰为 1 个节点，
        //     否则抛 wrong rule.（先注册的语法不会使用后注册的语法规则，docs/compile.md §5）。
        // 当前已注册 SyntaxConvert 的规则：builtin/moduleRoot 转换规则（ctor，最先
        // 注册 → 应用逆序最后执行，把根 rule 改为 $IR/module）、builtin/commonBlock
        // 转换规则（ctor，把 moduleRoot 子0/子1 两个顶层 commonBlock 包装为 $IR/func）
        // 与三条内置 macro 语句规则（macro.hpp initMacrosStmt，→ $IR/macro_* 追加到
        // moduleRoot 子1 并返回空数组）；其余阶段无注册规则时为无操作。
        AST runTransforms(AST &root)
        {
            linkParents(root);

            // 节点驱动阶段（语义检查已由 semanticCheck 独立驱动，此处不再包含）：
            // block-category / 变量名注册 / 变量分析。
            // 注：BlockCategory 是**第一个会改写树**的节点驱动阶段（commonBlock 的子节点
            // 被重新分组，docs/compile.md §5.3）；它的回调（applyBlockCategory）在改写后
            // 自行 `linkParentsRec` 重链子树，故紧随其后的 VarRegister 拿到的 parent 链
            // 仍然有效。
            runNodeDriven(root, TransformStage::BlockCategory);
            runNodeDriven(root, TransformStage::VarRegister);
            // 模块公开名来自模块根 scope（docs/compile.md §4）：VarRegister 阶段已把
            // 模块级声明与 import 绑定全部登记进 rootScope；此处收集所有非下划线名字，
            // 并保留来源规则键。模块根 scope 已做重名检查，不会产生重复条目。
            for (const auto &entry : importState.rootScope)
                if (isPublicName(entry.name))
                    publics.push_back(PublicEntry{entry.name, entry.rule});
            runNodeDriven(root, TransformStage::VarAnalysis);

            // 语法转换（SyntaxConvert）为规则驱动：按注册逆序逐条规则遍历 AST
            //（docs/compile.md §5）。
            AST result = root;
            for (size_t i = transforms.size(); i > 0; --i)
            {
                auto &tr = transforms[i - 1];
                if (!tr.syntaxConvert)
                    continue;
                // result 为 root 的拷贝（其节点 parent 指针仍指向调用方原树），且
                // convertNode 的后序递归会 move 各节点（结果 splice 进父节点）使上一轮
                // 建立的 parent 链失效——故每轮应用前对 result 重链 parent（幂等，
                // parser.hpp linkParents）。SyntaxConvert 回调（如内置 macro 规则经
                // node.parent->parent 向 moduleRoot 子1 追加 $IR/macro_*）依赖有效
                // 的 parent 链（docs/compile.md §5/§6.2）。
                linkParents(result);
                auto converted = convertNode(*this, result, tr);
                if (converted.size() != 1) {
                    throw std::runtime_error("wrong rule.");
                }
                result = converted.front();
            }

            // 位置补齐（docs/compile.md §11 / grammar/parser.md §3.2）：转换阶段新建的
            // $IR 节点（$IR/module、$IR/func、$IR/exp …）未必带源码位置，而位置是 MLIR
            // `FileLineColLoc` 与 DWARF 行表的唯一来源。此处对最终 $IR 树做一次后序补齐
            //（缺失处继承父节点，根兜底 {1,1}）——必须在全部 SyntaxConvert 之后，以免
            //影响转换回调内部按位置做的比较。
            fillMissingPositions(result);
            // 最后一轮 SyntaxConvert 后父链可能已失效；语义高亮需要从 Member 节点查
            // 其是否为调用目标（method/property），因此在最终 $IR 上重建父链。
            linkParents(result);
            return result;
        }
    };

    // CompileContext → ImportState（import.hpp 的 transform 回调经此取得编译期状态；
    // 声明在 import.hpp，定义在此处——使 import.hpp 可被文法测试单独包含）。
    inline ImportState *importStateOf(CompileContext &ctx)
    {
        return &ctx.importState;
    }
} // namespace biuc

#endif // BIUC_COMPILE_HPP
