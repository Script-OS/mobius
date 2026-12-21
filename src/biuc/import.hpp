#ifndef BIUC_IMPORT_HPP
#define BIUC_IMPORT_HPP

// import 语句（docs/grammar/import.md）：语法装配 + 三阶段 transform 回调 + $IR 节点构造。
//
// 四种语句形式（macro stmt 表示法，见 docs/grammar/import.md §1 与 macro.md §2.2–§2.5；
// RuleKey 第二段 == 产生式名）：
//   macro stmt importMod       None Keyword("import") + qualifiedName
//   macro stmt importModAlias  None Keyword("import") + qualifiedName + Keyword("as") + Identifier()
//   macro stmt importVar       None Keyword("from") + qualifiedName + Keyword("import") + Identifier()
//                                   + (Symbol(",") + Identifier())(0, inf)
//   macro stmt importVarAlias  None Keyword("from") + qualifiedName + Keyword("import") + Identifier()
//                                   + Keyword("as") + Identifier()
//
// 装配入口 initImportsStmt（与 macro.hpp 的 initMacrosStmt 同款签名）在
// CompileContext::CompileContext 中最后调用（initExpStmtTransforms → initMacrosStmt →
// initVarsStmt → initImportsStmt）：BlockRule::parse 按子规则**逆序**匹配，后注册者优先
//（`import` / `from` / `as` 为关键字 token，expression-stmt 不会误吃）。
// test/grammar_test_util.hpp 的 makeStandardBlock 同步调用（装配双点纪律）。
//
// 三阶段职责（docs/compile.md §5 / docs/grammar/import.md §3）：
//   * SemanticCheck —— 放置检查（文件根 block 下）+ 模块名解析（ROOT/LIBS 头、裸头拒绝、
//     builtin 特例、resolver 逐前缀解析）+ 依赖目标登记（CompileContext::imports）。
//   * VarRegister  —— 绑定名登记进当前模块根 scope（重复定义 → 报错）；公开名由
//     runTransforms 从模块根 scope 统一收集（不再单独维护 import 公开名表）。
//   * SyntaxConvert —— 语句就地转换为 $IR/import 节点（返回 1 个节点 → convertNode 原位
//     替换；不改写父节点向量，避免迭代期失效）。
//
// 编译期状态集中在 ImportState（CompileContext 持有）：CompileContext 在本头仅前置声明，
// 回调经 importStateOf(ctx) 取得状态（定义在 compile.hpp）——这样本头可被文法测试单独
// 包含（makeStandardBlock 只需装配，不驱动 transform）。

#include "parser.hpp"
#include "package.hpp"
#include "transform.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace biuc
{
    // 公开内容判定（docs/compile.md §4）：非空且首字符非 '_' 的名称视为可在其他 module
    // 中访问的信息。定义于此（import 的 from-引入检查需要），compile.hpp 复用同一实现。
    inline bool isPublicName(std::u8string_view name) noexcept
    {
        return !name.empty() && name.front() != u8'_';
    }

    // 语句是否位于模块根（文件根 block）。BlockCategory 会把 category=1 的 def / class /
    // enum / interface 包进分组 block（builtin/commonBlock，subId != 0），故除了文件根
    // block 的直接子节点，也接受「文件根 block 下单条分组 block 的子节点」。
    inline bool importIsModuleRootStmt(const AST &node)
    {
        const AST *parent = node.parent;
        if (parent == nullptr ||
            parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"} ||
            parent->parent == nullptr)
            return false;
        if (parent->parent->rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"moduleRoot"})
            return true;
        return parent->subId != 0 &&
               parent->parent->rule == RuleKey{std::u8string(BUILTIN_RULE_SET), u8"commonBlock"} &&
               parent->parent->parent != nullptr &&
               parent->parent->parent->rule ==
                   RuleKey{std::u8string(BUILTIN_RULE_SET), u8"moduleRoot"};
    }

    struct CompileContext; // 完整定义见 compile.hpp（importStateOf 定义于该头）

    // ---- 语句形式（docs/grammar/import.md §1）----
    enum class ImportKind
    {
        Mod,      // import a.b             → 绑定根模块（首段名）
        ModAlias, // import a.b as x        → 绑定末段模块（别名）
        Var,      // from a.b import v…     → 绑定被引入变量（同名）
        VarAlias, // from a.b import v as x → 绑定被引入变量（别名）
    };

    // ---- builtin 模块的公开名字表（docs/builtin.md §3 变量表，与 builtin.c 的 closure
    // 顺序一致；builtin_test 用真实 biu_module$init$builtin 对表守护）----
    inline const std::vector<std::u8string> &importBuiltinPublics()
    {
        static const std::vector<std::u8string> names = {
            u8"None", u8"Any", u8"Class", u8"Func", u8"TypeSpec", u8"TypeVar",
            u8"Enum", u8"Symbol", u8"Interface", u8"TypeExp", u8"Module",
            u8"Bool", u8"False", u8"True", u8"Operator", u8"Int",
            // 迭代协议的两个接口（docs/grammar/iter.md §1；尾部追加，与 builtin_var_enum.h 同序）
            u8"Iterable", u8"Iterator",
            // 类方法标记函数（docs/grammar/class.md §6；尾部追加，与 builtin_var_enum.h 同序）
            u8"classmethod",
            // 运算符实现装饰器（docs/grammar/class.md §6.3；尾部追加，与 builtin_var_enum.h 同序）
            u8"op",
            // 类型转换入口（docs/grammar/exp.md §5.3；尾部追加，与 builtin_var_enum.h 同序）
            u8"convert",
            // UTF-8 字符串类型（docs/runtime/string.md；尾部追加，与 builtin_var_enum.h 同序）
            u8"Str",
            // 64 位浮点类型（docs/runtime/float.md；尾部追加，与 builtin_var_enum.h 同序）
            u8"Float",
            // 泛型可变顺序容器（docs/runtime/list.md；尾部追加，与 builtin_var_enum.h 同序）
            u8"List", u8"Dict", u8"Exception", u8"Set",
        };
        return names;
    }

    // 一条 import 语句的解析结果（SemanticCheck 登记；SyntaxConvert 按 (row, col) 回查）
    struct ImportEntry
    {
        ImportKind kind = ImportKind::Mod;
        std::vector<std::u8string> segments;     // 模块名各段（已去掉 ROOT/LIBS 头；绑定名用）
        std::vector<Tokenizer::CodePosition> segmentPositions; // 与 segments 对齐
        std::vector<std::u8string> vars;         // 被引入的变量名（Mod* 形式为空）
        std::vector<Tokenizer::CodePosition> varPositions; // 与 vars 对齐
        std::optional<std::u8string> alias;      // 别名（仅 *Alias 形式）
        std::optional<Tokenizer::CodePosition> aliasPosition;
        bool builtinTarget = false;              // 目标为 runtime 内置 builtin 模块
        std::vector<package::ModulePath> levels; // 各前缀层（长度 = segments.size()）
        std::vector<bool> levelHasSource;        // 各层是否有源文件（→ 是否传 init 符号）
        bool packageHasSource = false;           // 目标 package 根是否有可选实现文件
        std::optional<std::filesystem::path> packageSourceFile; // 包根实现文件（可选）

        // 规范 module 名相关（docs/module.md §5.4）：package 名段 + 规范模块段
        std::u8string packageName;               // 目标 package 名（builtinTarget → 空：无 package 段）
        std::vector<std::u8string> canonicalParts; // = levels.back().parts（规范模块段，不含 package 段）
        std::vector<bool> canonicalHasSource;    // 与 canonicalParts 等长：该段是否有源文件
        size_t firstSegIndex = 0;                // 首段模块在链中的下标（0 = package 段本身）

        std::string filename;                    // 语句所在文件（错误消息用）
        size_t row = 0;
        size_t col = 0;
    };

    // 当前模块根 scope 的一个名字（VarRegister 登记）；rule 记录声明来源，
    // 供 runTransforms 生成 CompileContext::publics 时保留规则键。
    struct ScopeEntry
    {
        std::u8string name;
        bool isConst = true;
        RuleKey rule;
    };

    // 目标模块的公开名字集合（目标编译完成后由 compile() 收集）
    struct ResolvedImport
    {
        package::ModulePath path;
        std::vector<std::u8string> publics;
    };

    // import 的编译期状态（CompileContext 成员）
    struct ImportState
    {
        package::ModuleResolver *resolver = nullptr; // 由 compile() 设置（NULL → 需解析时报错）
        package::ModulePath currentModule;           // 由 compile() 设置（resolveModule 的 current）
        std::vector<ImportEntry> entries;            // 按源码顺序
        std::vector<ScopeEntry> rootScope;           // 当前模块根 scope
        std::vector<ResolvedImport> results;         // 目标 publics（resolveImportBindings 填充）
        std::vector<package::ModulePath> *targets = nullptr; // 指向 CompileContext::imports
    };

    // CompileContext → ImportState（定义见 compile.hpp）
    ImportState *importStateOf(CompileContext &ctx);

    // ---- 语句结构抽取 ----

    // 子树内全部 Word token（关键字 / 标识符），按源码顺序
    inline void importCollectWords(const AST &node, std::vector<const TokenStream::Token *> &out)
    {
        for (const auto &sub : node.subNodes)
        {
            if (std::holds_alternative<TokenStream::Token>(sub))
            {
                const auto &tok = std::get<TokenStream::Token>(sub);
                if (tok.type == Tokenizer::TokenType::Word)
                    out.push_back(&tok);
            }
            else if (std::holds_alternative<AST>(sub))
            {
                importCollectWords(std::get<AST>(sub), out);
            }
        }
    }

    struct ImportStmtInfo
    {
        ImportKind kind = ImportKind::Mod;
        std::vector<std::u8string> segments;
        std::vector<Tokenizer::CodePosition> segmentPositions;
        std::vector<std::u8string> vars;
        std::vector<Tokenizer::CodePosition> varPositions;
        std::optional<std::u8string> alias;
        std::optional<Tokenizer::CodePosition> aliasPosition;
    };

    inline std::optional<ImportStmtInfo> importStmtInfo(const AST &stmt)
    {
        std::vector<const TokenStream::Token *> words;
        importCollectWords(stmt, words);
        ImportStmtInfo info;
        const std::u8string &ruleName = std::get<1>(stmt.rule);
        if (ruleName == u8"importMod")
        {
            info.kind = ImportKind::Mod;
            for (size_t i = 1; i < words.size(); ++i) // words[0] = import
            {
                info.segments.push_back(words[i]->data);
                info.segmentPositions.push_back(words[i]->position);
            }
        }
        else if (ruleName == u8"importModAlias")
        {
            info.kind = ImportKind::ModAlias;
            if (words.size() < 4) // import + ≥1 段 + as + 别名
                return std::nullopt;
            info.alias = words.back()->data;
            info.aliasPosition = words.back()->position;
            for (size_t i = 1; i + 2 < words.size(); ++i) // 去掉首 import 与尾 as + 别名
            {
                info.segments.push_back(words[i]->data);
                info.segmentPositions.push_back(words[i]->position);
            }
        }
        else if (ruleName == u8"importVar" || ruleName == u8"importVarAlias")
        {
            const bool withAlias = ruleName == u8"importVarAlias";
            info.kind = withAlias ? ImportKind::VarAlias : ImportKind::Var;
            size_t importPos = words.size();
            for (size_t i = 1; i < words.size(); ++i)
            {
                if (words[i]->data == u8"import")
                {
                    importPos = i;
                    break;
                }
            }
            if (importPos == words.size())
                return std::nullopt;
            if (withAlias && words.size() < importPos + 4) // import + 变量 + as + 别名
                return std::nullopt;
            for (size_t i = 1; i < importPos; ++i) // words[0] = from
            {
                info.segments.push_back(words[i]->data);
                info.segmentPositions.push_back(words[i]->position);
            }
            const size_t varEnd = withAlias ? words.size() - 2 : words.size(); // 去尾 as + 别名
            for (size_t i = importPos + 1; i < varEnd; ++i)
            {
                info.vars.push_back(words[i]->data);
                info.varPositions.push_back(words[i]->position);
            }
            if (withAlias)
            {
                info.alias = words.back()->data;
                info.aliasPosition = words.back()->position;
            }
            if (info.vars.empty())
                return std::nullopt;
        }
        else
        {
            return std::nullopt;
        }
        if (info.segments.empty())
            return std::nullopt;
        return info;
    }

    // 模块名各段 → "a.b.c"
    inline std::string importJoinName(const std::vector<std::u8string> &segments)
    {
        std::string out;
        for (size_t i = 0; i < segments.size(); ++i)
        {
            if (i > 0)
                out += '.';
            out.append(segments[i].begin(), segments[i].end());
        }
        return out;
    }

    // 剥掉 ROOT / LIBS 头（docs/module.md §1）：首段恰为 ROOT/LIBS → 去掉该段。
    // 返回的是「模块名各段」（语义检查解析、$IR/import_seg、绑定名首段都基于它）。
    inline std::vector<std::u8string> importStripPrefix(const std::vector<std::u8string> &segments,
                                                        package::Prefix *prefix = nullptr)
    {
        std::vector<std::u8string> parts = segments;
        package::Prefix p = package::Prefix::UNKNOWN;
        if (!parts.empty() && parts.front() == u8"ROOT")
        {
            p = package::Prefix::ROOT;
            parts.erase(parts.begin());
        }
        else if (!parts.empty() && parts.front() == u8"LIBS")
        {
            p = package::Prefix::LIBS;
            parts.erase(parts.begin());
        }
        if (prefix != nullptr)
            *prefix = p;
        return parts;
    }

    // 只含 token 的 AST 节点（$IR/import_seg、$IR/import_bind 的载荷）
    inline AST importMakeNode(const RuleKey &rule, size_t subId, const std::shared_ptr<std::string> &filename,
                              const std::vector<Tokenizer::CodePosition> &positions,
                              const std::vector<std::u8string> &texts)
    {
        AST node;
        node.rule = rule;
        node.subId = subId;
        node.filename = filename;
        node.position = positions.empty() ? Tokenizer::CodePosition{} : positions.front();
        for (size_t i = 0; i < texts.size(); ++i)
        {
            node.subNodes.push_back(TokenStream::Token{
                .type = Tokenizer::TokenType::Word,
                .subtype = IdentifierTokenId,
                .position = i < positions.size() ? positions[i] : node.position,
                .data = texts[i],
            });
        }
        return node;
    }

    // ---- 目标 public 表的变量存在性检查（compile() 在目标编译完成后调用）----
    inline void resolveImportBindings(ImportState &state, const std::vector<ResolvedImport> &results)
    {
        state.results = results;
        static const std::vector<std::u8string> emptyPublics;
        for (const auto &entry : state.entries)
        {
            if (entry.kind != ImportKind::Var && entry.kind != ImportKind::VarAlias)
                continue;
            const std::vector<std::u8string> *table = nullptr;
            if (entry.builtinTarget)
            {
                table = &importBuiltinPublics();
            }
            else
            {
                for (const auto &r : results)
                {
                    if (r.path.package.path == entry.levels.back().package.path &&
                        r.path.package.name == entry.levels.back().package.name &&
                        r.path.parts == entry.levels.back().parts)
                    {
                        table = &r.publics;
                        break;
                    }
                }
                if (table == nullptr)
                {
                    // 包根 / 无实现文件的目录 module 没有公开名表：这是语义上的空集合，
                    // 不能跳过校验；后续逐变量检查会给出编译期“import 变量不存在”。
                    if (!entry.levelHasSource.back())
                    {
                        table = &emptyPublics;
                    }
                    else
                    {
                        // 有源目标本应在本轮编译结果中；缺失说明编译/结果收集链路异常，
                        // 必须显式报错，不能默默放行到运行期。
                        const Tokenizer::CodePosition pos{static_cast<int>(entry.row),
                                                          static_cast<int>(entry.col)};
                        throw error(entry.filename, pos,
                                    "import 目标模块缺少编译结果：" + importJoinName(entry.segments));
                    }
                }
            }
            for (const auto &v : entry.vars)
            {
                const Tokenizer::CodePosition pos{static_cast<int>(entry.row), static_cast<int>(entry.col)};
                if (!isPublicName(v))
                    throw error(entry.filename, pos,
                                "import 语句引入的变量名不是公开名：" + std::string(v.begin(), v.end()));
                const bool found =
                    std::any_of(table->begin(), table->end(), [&v](const std::u8string &n) { return n == v; });
                if (!found)
                    throw error(entry.filename, pos,
                                "import 变量不存在：" + importJoinName(entry.segments) + "." +
                                    std::string(v.begin(), v.end()));
            }
        }
    }

    // ---- 装配入口 ----

    inline void initImportsStmt(BlockRule::Ptr &commonBlock,
                                std::shared_ptr<std::set<std::u8string>> &keywords,
                                std::vector<TransformRule> &transforms)
    {
        keywords->insert(u8"import"); // 幂等（initMacrosStmt 亦注册；保留本头独立可用性）
        keywords->insert(u8"from");
        keywords->insert(u8"as");

        // qualifiedName = (Identifier() + Symbol("."))(0, inf) + Identifier()
        //（与 macro.hpp 的局部构造同构；文档见 docs/grammar/import.md §1）
        auto qualifiedName = SeqNode{{
            RepeatNode{
                SeqNode{{
                    TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                    TokenNode{Tokenizer::TokenType::Symbol, 0, u8"."},
                }},
                0, std::string::npos},
            TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
        }};

        // macro stmt importMod None Keyword("import") + qualifiedName
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"importMod"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"import"},
                qualifiedName,
            }},
            nullptr));

        // macro stmt importModAlias None Keyword("import") + qualifiedName + Keyword("as") + Identifier()
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"importModAlias"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"import"},
                qualifiedName,
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"as"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            }},
            nullptr));

        // macro stmt importVar None Keyword("from") + qualifiedName + Keyword("import")
        //     + Identifier() + (Symbol(",") + Identifier())(0, inf)
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"importVar"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"from"},
                qualifiedName,
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"import"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                RepeatNode{
                    SeqNode{{
                        TokenNode{Tokenizer::TokenType::Symbol, 0, u8","},
                        TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                    }},
                    0, std::string::npos},
            }},
            nullptr));

        // macro stmt importVarAlias None Keyword("from") + qualifiedName + Keyword("import")
        //     + Identifier() + Keyword("as") + Identifier()
        commonBlock->subRules.push_back(std::make_shared<StmtRule>(
            RuleKey{std::u8string(BUILTIN_RULE_SET), u8"importVarAlias"},
            0,
            SeqNode{{
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"from"},
                qualifiedName,
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"import"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
                TokenNode{Tokenizer::TokenType::Word, KeywordTokenId, u8"as"},
                TokenNode{Tokenizer::TokenType::Word, IdentifierTokenId},
            }},
            nullptr));

        // ---- SemanticCheck：放置检查 + 模块名解析 + 依赖登记 ----
        auto importSemanticCheck = [](CompileContext &ctx, AST &node) {
            ImportState &state = *importStateOf(ctx);
            if (node.parent == nullptr || node.parent->parent == nullptr ||
                node.parent->parent->rule != RuleKey{std::u8string(BUILTIN_RULE_SET), u8"moduleRoot"})
                throw error(*node.filename, node.position, "import 语句必须在文件根 block 下");
            auto info = importStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "import 语句结构非法");

            // ROOT / LIBS 头（docs/module.md §1）：首段恰为 ROOT/LIBS → 对应 Prefix，其余段
            // 为解析名；非首段的 ROOT/LIBS 为普通标识符段。裸头（无后续段）拒绝。
            package::Prefix prefix = package::Prefix::UNKNOWN;
            std::vector<std::u8string> queryParts = importStripPrefix(info->segments, &prefix);
            if (queryParts.empty())
                throw error(*node.filename, node.position, "import 语句的模块名不能只是 LIBS/ROOT");

            ImportEntry entry;
            entry.kind = info->kind;
            entry.segments = queryParts;
            entry.segmentPositions = info->segmentPositions;
            if (entry.segmentPositions.size() > queryParts.size())
                entry.segmentPositions.erase(entry.segmentPositions.begin()); // ROOT / LIBS
            entry.vars = info->vars;
            entry.varPositions = info->varPositions;
            entry.alias = info->alias;
            entry.aliasPosition = info->aliasPosition;
            entry.filename = *node.filename;
            entry.row = static_cast<size_t>(node.position.row);
            entry.col = static_cast<size_t>(node.position.col);

            // builtin 特例：runtime 内置模块，不经 resolver、不登记依赖（init 符号由
            // libbiu_rt 提供，docs/builtin.md §5）
            if (prefix == package::Prefix::UNKNOWN && queryParts.size() == 1 &&
                queryParts.front() == u8"builtin")
            {
                entry.builtinTarget = true;
                entry.levels.push_back(
                    package::ModulePath{state.currentModule.package, queryParts, std::nullopt, false});
                entry.levelHasSource.push_back(true);
            }
            else
            {
                if (state.resolver == nullptr)
                    throw error(*node.filename, node.position, "import 语句缺少 module 解析器");
                // 逐前缀解析（长度 1..N）：每层决定是否有源文件（→ 是否传 init 符号）
                for (size_t i = 1; i <= queryParts.size(); ++i)
                {
                    std::vector<std::u8string> prefixParts(queryParts.begin(), queryParts.begin() + i);
                    package::ModulePath query{state.currentModule.package, prefixParts, std::nullopt, false};
                    auto resolved = state.resolver->resolveModule(state.currentModule, prefix, query);
                    if (!resolved.has_value())
                        throw error(*node.filename, node.position,
                                    "import 模块解析失败：" + importJoinName(queryParts));
                    entry.levelHasSource.push_back(resolved->sourceFile.has_value());
                    entry.levels.push_back(std::move(*resolved));
                }
            }

            // 包根 module 的可选实现文件：<package 根>/<package.yaml name>.biu。
            // 即便查询只解析到子 module 前缀（ROOT.sub），包根初始化也要进入 import
            // 链；这里直接按包名检查文件（与 ModuleResolver 的包根解析同一约定）。
            if (!entry.builtinTarget && !entry.levels.empty())
            {
                const package::Package &pkg = entry.levels.front().package;
                if (!pkg.name.empty())
                {
                    std::filesystem::path impl = pkg.path / (pkg.name + ".biu");
                    if (std::filesystem::is_regular_file(impl))
                    {
                        entry.packageHasSource = true;
                        entry.packageSourceFile = impl;
                    }
                }
            }

            // 规范 module 名（docs/module.md §5.4 / docs/grammar/import.md §5）：
            // 运行期模块全名 = package 名 + "." + 规范模块段。此处在编译期把「链的起点」
            // 定下来——链 = [package 段] + canonicalParts：
            //   * builtinTarget → 无 package 段（runtime 内置全局名 "builtin"）；
            //   * 其余 → packageName = levels.front().package.name，canonicalParts =
            //     levels.back().parts（**不用** segments：LIBS.pkg 的 levels[0].parts 为空、
            //     LIBS.pkg.mod 的 levels[0]/[1] 段数不齐，句法段与规范段不等价）；
            //     firstSegIndex = 首段模块在链中的下标（levels.front().parts.size()：
            //     LIBS.pkg(.…) → 0 = package 段本身；其余 → 1）。
            if (entry.builtinTarget)
            {
                entry.canonicalParts = entry.segments;
                entry.canonicalHasSource.assign(entry.canonicalParts.size(), true);
                entry.firstSegIndex = 0;
            }
            else
            {
                // 跨包一致性：链式 biu_import 只能在同一个 package 前缀下向下构造；
                // Prefix::UNKNOWN 的逐前缀解析理论上可落到不同 package（前缀按 ROOT 命中、
                // 更深层退回 LIBS 命中）→ 无法表达，拒绝对应输入。
                for (const auto &level : entry.levels)
                {
                    if (level.package.name != entry.levels.front().package.name ||
                        level.package.path != entry.levels.front().package.path)
                        throw error(*node.filename, node.position,
                                    "import 模块名跨越 package 边界：" + importJoinName(queryParts));
                }
                entry.packageName.assign(entry.levels.front().package.name.begin(),
                                         entry.levels.front().package.name.end());
                entry.canonicalParts = entry.levels.back().parts;
                entry.firstSegIndex = entry.levels.front().parts.size();

                // 前缀自洽：各层 parts 须是规范段的递增前缀（防御解析器行为变化）
                entry.canonicalHasSource.assign(entry.canonicalParts.size(), false);
                for (size_t i = 0; i < entry.levels.size(); ++i)
                {
                    const std::vector<std::u8string> &parts = entry.levels[i].parts;
                    const bool isPrefix = parts.size() <= entry.canonicalParts.size() &&
                                          std::equal(parts.begin(), parts.end(), entry.canonicalParts.begin());
                    if (!isPrefix || (i > 0 && parts.size() <= entry.levels[i - 1].parts.size()))
                        throw error(*node.filename, node.position,
                                    "import 解析结果不自洽：" + importJoinName(queryParts));
                    if (parts.empty())
                        continue; // 包根层：无模块段（包根 init 由 import_pkg 单独携带）
                    entry.canonicalHasSource[parts.size() - 1] = entry.levelHasSource[i];
                }
            }

            // 依赖目标登记（去重）：仅登记有源文件的层（目录型 module 无需编译）
            if (state.targets != nullptr && !entry.builtinTarget)
            {
                for (size_t i = 0; i < entry.levels.size(); ++i)
                {
                    if (!entry.levelHasSource[i])
                        continue;
                    const package::ModulePath &level = entry.levels[i];
                    const bool exists = std::any_of(
                        state.targets->begin(), state.targets->end(), [&level](const package::ModulePath &t) {
                            return t.package.path == level.package.path && t.package.name == level.package.name &&
                                   t.parts == level.parts && t.sourceFile == level.sourceFile;
                        });
                    if (!exists)
                        state.targets->push_back(level);
                }
                // 包根源文件是 import 链根的初始化依赖；当前 module 自己就是该包根时
                // 不需要登记自依赖（${IR 生成会直接复用当前 module 作为链根）。
                if (entry.packageHasSource)
                {
                    const package::Package &pkg = entry.levels.front().package;
                    const bool currentIsRoot = state.currentModule.parts.empty() &&
                                               state.currentModule.package.path == pkg.path &&
                                               state.currentModule.package.name == pkg.name;
                    if (!currentIsRoot)
                    {
                        package::ModulePath root{pkg, {}, entry.packageSourceFile, true};
                        const bool exists = std::any_of(
                            state.targets->begin(), state.targets->end(),
                            [&root](const package::ModulePath &t) {
                                return t.package.path == root.package.path &&
                                       t.package.name == root.package.name && t.parts == root.parts &&
                                       t.sourceFile == root.sourceFile;
                            });
                        if (!exists)
                            state.targets->push_back(std::move(root));
                    }
                }
            }
            state.entries.push_back(std::move(entry));
        };

        // ---- VarRegister：绑定名登记（当前模块根 scope；公开名由 scope 统一收集）----
        auto importVarRegister = [](CompileContext &ctx, AST &node) {
            ImportState &state = *importStateOf(ctx);
            auto info = importStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "import 语句结构非法");
            std::vector<std::u8string> bindNames;
            // 绑定名基于「模块名各段」（ROOT/LIBS 头已剥离）：无别名 mod 形式绑首段
            const std::vector<std::u8string> queryParts = importStripPrefix(info->segments);
            if (queryParts.empty())
                throw error(*node.filename, node.position, "import 语句的模块名不能只是 LIBS/ROOT");
            switch (info->kind)
            {
            case ImportKind::Mod:
                bindNames.push_back(queryParts.front()); // 首段（根模块）
                break;
            case ImportKind::ModAlias:
                bindNames.push_back(*info->alias);
                break;
            case ImportKind::Var:
                bindNames = info->vars; // 同名绑定
                break;
            case ImportKind::VarAlias:
                bindNames.push_back(*info->alias);
                break;
            }
            for (const auto &bindName : bindNames)
            {
                const bool exists = std::any_of(state.rootScope.begin(), state.rootScope.end(),
                                                [&bindName](const ScopeEntry &e) { return e.name == bindName; });
                if (exists)
                    throw error(*node.filename, node.position,
                                "import 名字与当前模块根 scope 已定义的名字冲突：" +
                                    std::string(bindName.begin(), bindName.end()));
                state.rootScope.push_back(
                    ScopeEntry{bindName, true, RuleKey{std::u8string(BUILTIN_RULE_SET), u8"import"}});
            }
        };

        // ---- SyntaxConvert：就地转换为 $IR/import（返回 1 个节点 → 原位置替换）----
        auto importSyntaxConvert = [](CompileContext &ctx, AST &node) -> std::vector<AST> {
            ImportState &state = *importStateOf(ctx);
            auto info = importStmtInfo(node);
            if (!info.has_value())
                throw error(*node.filename, node.position, "import 语句结构非法");
            // 按 (row, col) 回查 SemanticCheck 登记的解析结果（树拷贝位置不变）
            const ImportEntry *entry = nullptr;
            for (const auto &candidate : state.entries)
            {
                if (candidate.row == static_cast<size_t>(node.position.row) &&
                    candidate.col == static_cast<size_t>(node.position.col))
                {
                    entry = &candidate;
                    break;
                }
            }
            if (entry == nullptr)
                throw error(*node.filename, node.position,
                            "import 语句缺少语义检查结果（未执行 semanticCheck？）");

            AST ir;
            ir.rule = RuleKey{std::u8string(IR_RULE_SET), u8"import"};
            ir.subId = 0;
            ir.filename = node.filename;
            ir.position = node.position;
            auto sourcePosition = [&](const std::vector<Tokenizer::CodePosition> &positions,
                                      size_t index) -> Tokenizer::CodePosition {
                return index < positions.size() ? positions[index] : node.position;
            };
            auto segmentPosition = [&](size_t index) -> Tokenizer::CodePosition {
                return sourcePosition(entry->segmentPositions, index);
            };
            auto canonicalPosition = [&](size_t index) -> Tokenizer::CodePosition {
                // 非 builtin 的 canonicalParts 是 package 段之后的源模块段。
                return sourcePosition(entry->segmentPositions,
                                      entry->builtinTarget ? index : index + 1);
            };
            // package 段（链根）：非 builtin 目标才有；subId = 首段模块在链中的下标
            //（0 = package 段本身，如 LIBS.pkg / LIBS.pkg.mod；1 = 包内第一段）。
            // 第二个 token 是包根实现标记（"1" 有 <package name>.biu / "0" 无），
            // 供 irGenerateImport 决定链根 biu_import 是否传 init。
            if (!entry->builtinTarget)
                ir.subNodes.push_back(importMakeNode(RuleKey{std::u8string(IR_RULE_SET), u8"import_pkg"},
                                                     entry->firstSegIndex, node.filename,
                                                     {segmentPosition(0), segmentPosition(0)},
                                                     {entry->packageName,
                                                      entry->packageHasSource ? u8"1" : u8"0"}));
            // 规范模块段（不含 package 段）：subId = 1 该段有源文件（传 init 符号）/ 0 目录型
            for (size_t j = 0; j < entry->canonicalParts.size(); ++j)
                ir.subNodes.push_back(importMakeNode(RuleKey{std::u8string(IR_RULE_SET), u8"import_seg"},
                                                     entry->canonicalHasSource[j] ? 1 : 0, node.filename,
                                                     {canonicalPosition(j)}, {entry->canonicalParts[j]}));
            // 绑定节点：0 = 根模块（首段）；1 = 末段模块；2 = 末段模块的成员变量
            switch (entry->kind)
            {
            case ImportKind::Mod:
                ir.subNodes.push_back(importMakeNode(RuleKey{std::u8string(IR_RULE_SET), u8"import_bind"}, 0,
                                                     node.filename, {segmentPosition(0)},
                                                     {entry->segments.front()}));
                break;
            case ImportKind::ModAlias:
                ir.subNodes.push_back(importMakeNode(RuleKey{std::u8string(IR_RULE_SET), u8"import_bind"}, 1,
                                                     node.filename,
                                                     {entry->aliasPosition.value_or(node.position)},
                                                     {*entry->alias}));
                break;
            case ImportKind::Var:
                for (size_t i = 0; i < entry->vars.size(); ++i)
                {
                    const auto position = sourcePosition(entry->varPositions, i);
                    ir.subNodes.push_back(importMakeNode(RuleKey{std::u8string(IR_RULE_SET), u8"import_bind"}, 2,
                                                         node.filename, {position, position},
                                                         {entry->vars[i], entry->vars[i]}));
                }
                break;
            case ImportKind::VarAlias:
                ir.subNodes.push_back(importMakeNode(
                    RuleKey{std::u8string(IR_RULE_SET), u8"import_bind"}, 2, node.filename,
                    {sourcePosition(entry->varPositions, 0),
                     entry->aliasPosition.value_or(node.position)},
                    {entry->vars.front(), *entry->alias}));
                break;
            }
            return {std::move(ir)};
        };

        static constexpr std::array<std::u8string_view, 4> importRuleNames{
            u8"importMod", u8"importModAlias", u8"importVar", u8"importVarAlias"};
        for (const auto &ruleName : importRuleNames)
        {
            transforms.push_back(TransformRule{
                RuleKey{std::u8string(BUILTIN_RULE_SET), std::u8string(ruleName)},
                importSemanticCheck, std::nullopt, importVarRegister, std::nullopt, importSyntaxConvert});
        }
    }
} // namespace biuc

#endif // BIUC_IMPORT_HPP
