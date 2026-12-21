// 一般表达式语法 commonExp 的文法装配（docs/grammar/exp.md、docs/grammar/parser.md §8）
//
// 与 macro.hpp（宏文法，docs/grammar/macro.md §3.3）平行的配置头：把
// builtin/expression-stmt 这条 Expression 从 compile.hpp ctor 中的「空占位」装配为
// 完整 14 层运算符优先级表。装配入口 initCommonExp 被 compile.hpp（CompileContext
// ctor）与 test/grammar_test_util.hpp（makeStandardBlock 复刻）两处调用，须保持同步。
//
// 语法层要点（用户规格 docs/grammar/exp.md，优先级 0 = opTable 下标 0 = 最高）：
//   - 层 0 VarLike：SubExp（'(commonExp)' 括号）/ FuncType（'{' 参数列表 '->' 返回 '}'）；
//   - 层 1 PostUnary：Member（.Identifier）/ FuncCall（含 namedValue = Identifier '='
//     commonExp 与 plain 两分支，named 先试）/ Index（'[...]'，纯 plain）/ TypeSpec
//     （'{...}'，同 FuncCall 的 named/plain 项）——`(`/`[`/`{` 后缀只在 latestValue 时命中，
//     与层 0 的 `(`/`{` 前缀身份无歧义；
//   - 层 2 PreUnary：Neg(-) / LogicNot(not) / BitNot(~)；
//   - 层 3-11 与层 13 Binary（Mul..BitOr / LT..Or / Range(:)），层 12 PreUnary await；
//     层内多运算符按 token.data 匹配（tokenizer 已保证 <=、<<、==、-> 等为单 token）；
//   - 原子：标识符 Var / Int / Str（wordMap 通配词形）+ 关键字 Self（含义 = 表示「当前
//     类型」的无名 TypeVar）与 self（读取当前函数对象 self 槽的值关键字），两者均按词形
//     精确登记。6 个词形运算符关键字 not/is/and/xor/or/await 与 Self/self 必须入
//     keywordSet（词法分类为 KeywordTokenId = subtype-1），否则会被 wordMap 的
//     {Word, IdentifierTokenId, 通配} 当 Var 原子吞掉、永不进入运算符扫描；关键字共用
//     subtype-1 无法区分彼此，故 Self/self 只能按词形登记为独立原子（Expression::wordMap
//     的键含词形，见 parser.hpp wordKey）——入 keywordSet 后保留后亦不可再作标识符 /
//     成员名 / 具名实参名（共 8 个保留字）。
//
// 列表规则忠实规格 (x (',' x)* ','?)?（FuncType/FuncCall/TypeSpec 可空；Index 取同一
// 非空体 x (',' x)* ','?，下标列表至少 1 项、不允许为空——见 exp.md §5/§7.6）：项 =
// 纯值（无逗号后缀）；项间分隔逗号必需且挂在「后一元素」上——(',' 项)* 重复单元的
// 首 token 为逗号，缺分隔符时重复在下一元素前失败、外层闭合符对不上 → 整体解析失败
// （f(a b) 等缺逗号输入不再被静默接受）；尾逗号仅列表末尾允许（独立的可选 ',' 节点）；
// 空列表（f()/x{}/{ -> c}）经 SelectNode 空分支命中；Index 无空分支（a[] 解析失败）。
// Index/FuncType 项为纯 commonExp（plainItems/plainList）；FuncCall/TypeSpec 项为
// namedValue（namedList，named 先试）。
//
// 解析器限制与定向扩展（parser.cpp Expression::parse）：
// 连续前缀无操作数介入（not not a / - -a / ~~a）仍整体解析失败；and/xor/or 同层 11
// → 同优先级左结合。await 保持层 12 的低优先级，但 OpDesc::rightOperandPrefix 允许它
// 作为二元运算符的右操作数（a + await b = a + (await b)，a + await b + c =
// a + (await (b + c))）；该扩展只对显式标记的 await 开放，不改变 not/-/~ 的优先级。
// 详见 exp.md「已知限制」。

#ifndef BIUC_EXP_HPP
#define BIUC_EXP_HPP

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include "parser.hpp"
#include "transform.hpp" // TransformRule / CompileContext 前置声明（表达式语句的 $IR 转换规则）

namespace biuc
{
    // commonExp 的 AST subId（docs/grammar/exp.md 优先级表逐行对应）。
    // 命名规避 C++ 保留替代记号：not→LogicNot、and→And、xor→Xor、or→Or；
    // 位运算非的枚举值名为 BitNot（用户规格对 ~ 的「运算符语言内枚举值名」）。
    enum class CommonExpId : size_t
    {
        // 原子操作数（wordMap；Self 为关键字原子，按词形精确登记）
        Var,
        Int,
        Str,
        Self,

        // 层 0：VarLike
        SubExp,
        FuncType,

        // 层 1：PostUnary
        Member,
        FuncCall,
        Index,
        TypeSpec,

        // 层 2：PreUnary
        Neg,
        LogicNot,
        BitNot,

        // 层 3-8：Binary（算术/移位/位）
        Mul,
        Div,
        Mod,
        Add,
        Sub,
        ShiftLeft,
        ShiftRight,
        BitAnd,
        BitXor,
        BitOr,

        // 层 9-10：Binary（比较/类型判断）
        LT,
        LE,
        GT,
        GE,
        EQ,
        NEQ,
        Is,

        // 层 11：Binary（逻辑；同层左结合）
        And,
        Xor,
        Or,

        // 层 12：PreUnary（异步协议，未定义）
        Await,

        // 层 13：Binary（构造 builtin.Range，未定义）
        Range,

        // refExp 组件节点（docs/grammar/ref.md）：**不在**本表达式的 wordMap / opTable
        // 里——它由 ref.hpp 的 makeRefExp 独立装配，经 normalizeRefExp 规整后带此
        // subId 进入求值。追加在末尾以保证既有 id 数值稳定。
        Ref,

        // 浮点字面量原子（词法 TokenType::Float；尾追加保持既有 id 稳定）。
        Float,

        // 层 0 字面量原子（尾追加保持既有 id 稳定）。
        ListLiteral,
        DictLiteral,
        SetLiteral,

        // 小写 self 关键字值原子（尾追加保持既有 id 稳定）：读取当前函数对象 self 槽。
        SelfReceiver,
    };

    // 装配 commonExp（docs/grammar/exp.md）：插入 6 个词形运算符关键字与 Self/self 关键字，
    // 并填充 wordTypes / wordMap / 14 层 opTable。commonExp->rule 由调用方（compile.hpp）
    // 预先设为 builtin/expression-stmt；本函数不改动 rule。
    inline void initCommonExp(const Expression::Ptr &commonExp,
                              std::shared_ptr<std::set<std::u8string>> &keywordSet)    {
        // 词形运算符关键字（词法分类为 subtype-1；保留字，不可作标识符/成员名，
        // 见头注释与 docs/grammar/exp.md §终结符）
        keywordSet->insert(u8"not");
        keywordSet->insert(u8"is");
        keywordSet->insert(u8"and");
        keywordSet->insert(u8"xor");
        keywordSet->insert(u8"or");
        keywordSet->insert(u8"await");
        // 关键字原子 Self（表示「当前类型」的 TypeVar，docs/grammar/exp.md §4）：
        // 同样是保留字，词法分类为 subtype-1
        keywordSet->insert(u8"Self");
        // 小写 self：读取当前函数对象 self 槽的值关键字；独立于大写 Self。
        keywordSet->insert(u8"self");

        // 原子操作数：标识符（subtype-0）/ 字符串 / 整数（通配词形），以及关键字
        // `Self`（关键字共用 subtype-1，只能按词形精确登记）
        commonExp->wordTypes.insert(Tokenizer::TokenType::Word);
        commonExp->wordTypes.insert(Tokenizer::TokenType::Str);
        commonExp->wordTypes.insert(Tokenizer::TokenType::Int);
        commonExp->wordTypes.insert(Tokenizer::TokenType::Float);
        commonExp->wordMap[wordKey(Tokenizer::TokenType::Word, IdentifierTokenId)] = static_cast<size_t>(CommonExpId::Var);
        commonExp->wordMap[wordKey(Tokenizer::TokenType::Str, 0)] = static_cast<size_t>(CommonExpId::Str);
        commonExp->wordMap[wordKey(Tokenizer::TokenType::Int, 0)] = static_cast<size_t>(CommonExpId::Int);
        commonExp->wordMap[wordKey(Tokenizer::TokenType::Float, 0)] = static_cast<size_t>(CommonExpId::Float);
        commonExp->wordMap[wordKey(Tokenizer::TokenType::Word, KeywordTokenId, u8"Self")] = static_cast<size_t>(CommonExpId::Self);
        commonExp->wordMap[wordKey(Tokenizer::TokenType::Word, KeywordTokenId, u8"self")] = static_cast<size_t>(CommonExpId::SelfReceiver);

        // namedValue（FuncCall / TypeSpec 列表项）：Identifier '=' commonExp / commonExp。
        // named 分支必须先试——若 plain 先试，`a = 1` 会被 commonExp 在 `=`（非运算符）
        // 处截断而整体失败。
        auto namedValue = SelectNode{{
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8"="},
                commonExp,
            }},
            commonExp,
        }};

        // 列表项序列（非空核心）：首项 + (',' 项)* + 可选尾逗号 ','?——即
        // (x (',' x)* ','?)? 的非空体（docs/grammar/exp.md §5）：
        //   - 项 = 纯值（无逗号后缀）；项间分隔逗号必需——挂在「后一元素」上：重复单元
        //     SeqNode{',', 项} 的首 token 是逗号，缺分隔符时重复在下一元素前失败，外层
        //     闭合符对不上 → 整体解析失败（不再静默接受 f(a b) 等缺分隔符输入）；
        //   - 尾逗号仅允许在列表末尾：独立可选 ',' 节点，而非每项后的后缀。
        // plainList（FuncType 参数，允许为空 { -> c }）= 非空核心 + SelectNode 空分支
        // （空列表 f()/x{}/{ -> c} 经第二分支命中）；namedList 同构（项 = namedValue，
        // FuncCall 实参 / TypeSpec 特化，named 先试）。Index 下标列表不允许为空（a[] 解析
        // 失败）→ 直接装配非空核心 plainItems（无 SelectNode 空分支）。
        auto plainItems = SeqNode{{
            commonExp,
            RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                    commonExp,
                }},
                0, std::string::npos},
            RepeatNode{
                TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                0, 1},
        }};
        auto plainList = SelectNode{{
            plainItems,
            SeqNode{{}},
        }};
        auto namedList = SelectNode{{
            SeqNode{{
                namedValue,
                RepeatNode{
                    SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                        namedValue,
                    }},
                    0, std::string::npos},
                RepeatNode{
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                    0, 1},
            }},
            SeqNode{{}},
        }};

        // Dict 项的 key / value 使用去掉 Range 的 condExp，使 `:` 只作分隔符。
        // condExp 的 opTable 在完整 opTable 装配后回填（因此能递归包含 DictLiteral）。
        auto dictCondExp = std::make_shared<Expression>();
        dictCondExp->rule = commonExp->rule;
        dictCondExp->wordMap = commonExp->wordMap;
        dictCondExp->wordTypes = commonExp->wordTypes;
        auto dictItem = SeqNode{{
            dictCondExp,
            TokenNode{Tokenizer::TokenType::Symbol, 0, u8":"},
            dictCondExp,
        }};
        auto dictItems = SeqNode{{
            dictItem,
            RepeatNode{SeqNode{{
                            TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                            dictItem,
                        }},
                        0, std::string::npos},
            RepeatNode{TokenNode{Tokenizer::TokenType::Symbol, 0, u8","}, 0, 1},
        }};
        auto dictList = dictItems;

        // Set 字面量：非空 condExp 列表；不带顶层 Range/冒号（`:` 只走 Dict）。
        auto setItem = dictCondExp;
        auto setItems = SeqNode{{
            setItem,
            RepeatNode{SeqNode{{
                            TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                            setItem,
                        }},
                        0, std::string::npos},
            RepeatNode{TokenNode{Tokenizer::TokenType::Symbol, 0, u8","}, 0, 1},
        }};
        auto setList = setItems;

        // 14 层优先级表（docs/grammar/exp.md；层内顺序无关——同一 token 至多命中一层，
        // 运算符以 token.data 区分）
        commonExp->opTable = {
            // 层 0：VarLike（仅 !latestValue 尝试；`(` 与 `{` 的前缀身份）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::VarLike,
                    .subId = static_cast<size_t>(CommonExpId::SubExp),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                        commonExp,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::VarLike,
                    .subId = static_cast<size_t>(CommonExpId::ListLiteral),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"["},
                        plainList,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"]"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::VarLike,
                    .subId = static_cast<size_t>(CommonExpId::DictLiteral),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"{"},
                        dictList,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"}"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::VarLike,
                    .subId = static_cast<size_t>(CommonExpId::SetLiteral),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"{"},
                        setList,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"}"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::VarLike,
                    .subId = static_cast<size_t>(CommonExpId::FuncType),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"{"},
                        plainList,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"->"},
                        commonExp,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"}"},
                    }},
                },
            },
            // 层 1：PostUnary（需 latestValue；后缀解析整体消费）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = static_cast<size_t>(CommonExpId::Member),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"."},
                        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = static_cast<size_t>(CommonExpId::FuncCall),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"("},
                        namedList,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8")"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = static_cast<size_t>(CommonExpId::Index),
                    // Index 下标列表不允许为空（a[]/a[ ] 解析失败）→ 非空核心 plainItems，
                    // 无 SelectNode 空分支（FuncType 才经 plainList 允许空 { -> c }）。
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"["},
                        plainItems,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"]"},
                    }},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PostUnary,
                    .subId = static_cast<size_t>(CommonExpId::TypeSpec),
                    .subRule = SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"{"},
                        namedList,
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8"}"},
                    }},
                },
            },
            // 层 2：PreUnary（需 !latestValue 且无挂起；~ 为 Symbol 单字符）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::PreUnary,
                    .subId = static_cast<size_t>(CommonExpId::Neg),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"-"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PreUnary,
                    .subId = static_cast<size_t>(CommonExpId::LogicNot),
                    .subRule = TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"not"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::PreUnary,
                    .subId = static_cast<size_t>(CommonExpId::BitNot),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"~"},
                },
            },
            // 层 3：Mul / Div / Mod
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Mul),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"*"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Div),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"/"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Mod),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"%"},
                },
            },
            // 层 4：Add / Sub
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Add),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"+"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Sub),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"-"},
                },
            },
            // 层 5：ShiftLeft（<<）/ ShiftRight（>>）——tokenizer 单 token（data 匹配）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::ShiftLeft),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"<<"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::ShiftRight),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8">>"},
                },
            },
            // 层 6：BitAnd（&）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::BitAnd),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"&"},
                },
            },
            // 层 7：BitXor（^）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::BitXor),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"^"},
                },
            },
            // 层 8：BitOr（|）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::BitOr),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"|"},
                },
            },
            // 层 9：LT / LE / GT / GE（比较运算符统一经 Compare 协议重载，见 exp.md）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::LT),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"<"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::LE),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"<="},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::GT),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8">"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::GE),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8">="},
                },
            },
            // 层 10：EQ / NEQ / Is（==、!= 为单 token；is 判断左对象是否实现右类型）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::EQ),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"=="},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::NEQ),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8"!="},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Is),
                    .subRule = TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"is"},
                },
            },
            // 层 11：And / Xor / Or（逻辑；同层 → 同优先级左结合）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::And),
                    .subRule = TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"and"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Xor),
                    .subRule = TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"xor"},
                },
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Or),
                    .subRule = TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"or"},
                },
            },
            // 层 12：PreUnary await（异步协议未定义，仅文法占位）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::PreUnary,
                    .subId = static_cast<size_t>(CommonExpId::Await),
                    .subRule = TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"await"},
                    .rightOperandPrefix = true, // a + await b（但仍保持 await 的低优先级）
                },
            },
            // 层 13：Range（: 构造 builtin.Range，类型定义未定）
            {
                Expression::OpDesc{
                    .type = Expression::OpType::Binary,
                    .subId = static_cast<size_t>(CommonExpId::Range),
                    .subRule = TokenNode{Tokenizer::TokenType::Symbol, 0, u8":"},
                },
            },
        };

        // Dict 项的 condExp：复用完整 opTable，但移除 Range（`:` 归 Dict 分隔符）。
        dictCondExp->opTable = commonExp->opTable;
        for (auto &level : dictCondExp->opTable)
            level.erase(std::remove_if(level.begin(), level.end(),
                                       [](const Expression::OpDesc &op) {
                                           return op.type == Expression::OpType::Binary &&
                                                  op.subId == static_cast<size_t>(CommonExpId::Range);
                                       }),
                        level.end());
    }

    // VarLike 节点规整（求值 lowering 的前置）：`(expr)` 括号与 `{参数 -> 返回}` 函数类型
    // 是层 0 的 VarLike 运算符，但解析引擎对 VarLike 的处理是「把子规则的解析结果直接
    // 入栈」（Expression::parse 的 VarLike 分支），因此这两类节点在语法树上**没有
    // rule/subId**（rule 为空、subId 0），只有子规则结果的 token 树。
    //
    // 求值 lowering 需要统一的节点身份，故在转 $IR 时把它们规整成具名节点：
    // builtin/expression-stmt + subId = SubExp / FuncType。判别依据忠实于文法——层 0 的
    // 两个 VarLike 子规则的**首 token** 分别是 '(' 与 '{'（docs/grammar/exp.md 层 0 表格）；
    // 其余无 rule 节点（列表载荷等）不含这两种首 token，原样返回。
    inline void normalizeCommonExpVarLike(AST &node)
    {
        for (auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                normalizeCommonExpVarLike(std::get<AST>(sub));
        if (!std::get<0>(node.rule).empty() || !std::get<1>(node.rule).empty())
            return; // 已成形的节点（原子 / 后缀 / 前缀 / 二元）：无需规整
        if (node.subNodes.empty() || !std::holds_alternative<TokenStream::Token>(node.subNodes[0]))
            return;
        const std::u8string &head = std::get<TokenStream::Token>(node.subNodes[0]).data;
        CommonExpId id;
        if (head == u8"(")
            id = CommonExpId::SubExp;
        else if (head == u8"[")
            id = CommonExpId::ListLiteral;
        else if (head == u8"{")
        {
            // FuncType 的 `->` 是 VarLike 结果的直接 token；嵌套 Dict 值里的函数类型
            // 位于子 AST 中，不能递归扫描，否则外层 Dict 会被误判为 FuncType。
            // FuncType / Dict / Set 的 `->` / `:` 是 VarLike 结果的直接 token；嵌套
            // 子表达式中的符号位于子 AST，不能递归扫描。`{}` 已无产生式。
            bool arrow = false;
            for (const auto &sub : node.subNodes)
                if (std::holds_alternative<TokenStream::Token>(sub) &&
                    std::get<TokenStream::Token>(sub).data == u8"->")
                    arrow = true;
            // Dict 的顶层 `:` 位于 `{` 后的 list → item 节点内（depth 2），不是
            // 根节点的直接 token；Set 的元素全部是 condExp，顶层 `:` 只可能更深地
            // 出现在括号 / 嵌套字面量里。因此只检查 depth 2 的直接 token。
            bool colon = false;
            for (const auto &list : node.subNodes)
                if (std::holds_alternative<AST>(list))
                    for (const auto &item : std::get<AST>(list).subNodes)
                        if (std::holds_alternative<AST>(item))
                            for (const auto &tok : std::get<AST>(item).subNodes)
                                if (std::holds_alternative<TokenStream::Token>(tok) &&
                                    std::get<TokenStream::Token>(tok).data == u8":")
                                    colon = true;
            id = arrow ? CommonExpId::FuncType
                       : (colon ? CommonExpId::DictLiteral : CommonExpId::SetLiteral);
        }
        else
            return;
        node.rule = RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"};
        node.subId = static_cast<size_t>(id);
    }

    // 表达式语句的 `$IR` 转换规则（docs/compile.md §3/§5、docs/grammar/exp.md §9）：
    // builtin/expression-stmt → $IR/exp（subNodes[0] = 原表达式子树，不做表达式层的
    // $IR 拆分——表达式节点的 subId 已是 CommonExpId，运算符身份在文法层即确定）。
    //
    // 语句层 vs 表达式层的判定：语句节点与表达式节点**共用同一 RuleKey**，靠父节点
    // 区分——只有直接挂在 builtin/commonBlock 下的才是语句（与 commonBlock 转换规则
    // 的「仅顶层」判据同款）；表达式内部节点恒等返回。convertNode 后序遍历保证先子后父，
    // 故语句被转换时其表达式子树已完整（且未被本规则改动）。
    //
    // 注册位置：compile.hpp ctor 在 builtin/pass 之后调用 —— 晚于
    // builtin/commonBlock 的注册，故 SyntaxConvert 阶段早于 commonBlock 包装执行。
    inline void initExpStmtTransforms(std::vector<TransformRule> &transforms)
    {
        transforms.push_back(TransformRule{
            RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"},
            std::nullopt, std::nullopt, std::nullopt, std::nullopt,
            [](CompileContext &, AST &node) -> std::vector<AST> {
                // 语句层判定：直接挂在 block 下。两类父节点都算——`builtin/commonBlock`
                //（文件根 block / 语句体子块）与 `$IR/if_body`（控制流分支体：控制语句的
                // SyntaxConvert 应用更早，子块包装已展平成 if_body，见 control.hpp）。
                const bool statementLevel =
                    node.parent != nullptr &&
                    (node.parent->rule == RuleKey{BUILTIN_RULE_SET, u8"commonBlock"} ||
                     node.parent->rule == RuleKey{IR_RULE_SET, u8"if_body"} ||
                     node.parent->rule == RuleKey{IR_RULE_SET, u8"loop_body"} ||
                     node.parent->rule == RuleKey{IR_RULE_SET, u8"def_body"} ||
                     node.parent->rule == RuleKey{IR_RULE_SET, u8"try_body"});
                if (!statementLevel)
                    return {std::move(node)}; // 表达式内部节点：恒等返回
                // 语句节点本身只是一层包装（rule 与表达式相同、subId 恒 0），故把它的
                // 表达式子树直接搬进 $IR/exp —— IR 里不留多余的一层。
                AST stmt;
                stmt.rule = RuleKey{IR_RULE_SET, u8"exp"};
                stmt.subId = 0;
                stmt.filename = node.filename;
                stmt.position = node.position;
                stmt.subNodes = std::move(node.subNodes); // 表达式根（builtin/expression-stmt）
                for (auto &sub : stmt.subNodes)
                    if (std::holds_alternative<AST>(sub))
                        std::get<AST>(sub).parent = nullptr; // 父链由后续 linkParents 重建
                normalizeCommonExpVarLike(std::get<AST>(stmt.subNodes.front()));
                return {std::move(stmt)};
            },
        });
    }
}
#endif // BIUC_EXP_HPP
