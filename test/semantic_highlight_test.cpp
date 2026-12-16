// 单元测试：compiler 侧 highlight token 模型、词法类别与语义收集
//
// 测试基准：docs/compile.md §12、docs/cli.md §9
// 测试框架：Catch2 v3（Catch2::Catch2WithMain）。

#include <catch2/catch_all.hpp>

#include "../src/biuc/compile.hpp"
#include "../src/biuc/highlight_tokens.hpp"
#include "../src/biuc/mlir_gen.hpp"

#include <algorithm>
#include <istream>
#include <sstream>
#include <string>
#include <vector>

using namespace biuc;

namespace
{
    mlir::MLIRContext &highlightMlirContext()
    {
        static mlir::DialectRegistry registry = [] {
            mlir::DialectRegistry reg;
            reg.insert<mlir::func::FuncDialect>();
            reg.insert<mlir::LLVM::LLVMDialect>();
            reg.insert<mlir::scf::SCFDialect>();
            reg.insert<mlir::cf::ControlFlowDialect>();
            return reg;
        }();
        static mlir::MLIRContext ctx(registry);
        ctx.getOrLoadDialect<mlir::func::FuncDialect>();
        ctx.getOrLoadDialect<mlir::LLVM::LLVMDialect>();
        ctx.getOrLoadDialect<mlir::scf::SCFDialect>();
        ctx.getOrLoadDialect<mlir::cf::ControlFlowDialect>();
        return ctx;
    }

    std::vector<HighlightTokenSpan> compileTokens(const std::string &source)
    {
        CompileContext ctx("test.biu", source);
        ctx.importState.currentModule =
            package::ModulePath{package::Package{".", "test"}, {}, std::nullopt, false};
        auto ast = ctx.parseTopLevel();
        REQUIRE(ast.has_value());
        (void)ctx.semanticCheck(*ast);
        ctx.resolveImportBindings({});
        AST finalAst = ctx.runTransforms(*ast);
        HighlightTokenCollector collector;
        auto module = generateIR(highlightMlirContext(), finalAst, u8"highlight.mod", true, {},
                                 &collector);
        REQUIRE(module);
        auto tokens = collectLexicalHighlightTokens(ctx.lexer);
        tokens.insert(tokens.end(), collector.tokens().begin(), collector.tokens().end());
        return normalizeHighlightTokens(std::move(tokens));
    }

    std::vector<HighlightTokenSpan> scanLexical(const std::string &source)
    {
        CompileContext ctx("test.biu", source);
        (void)ctx.parseTopLevel();
        return collectLexicalHighlightTokens(ctx.lexer);
    }

    std::string tokenText(const std::string &source, const HighlightTokenSpan &token)
    {
        std::istringstream input(source);
        std::string line;
        for (int row = 1; std::getline(input, line); ++row)
        {
            if (row != token.position.row)
                continue;
            if (token.position.col < 1)
                return {};
            const size_t start = static_cast<size_t>(token.position.col - 1);
            return start < line.size() ? line.substr(start, token.length) : std::string{};
        }
        return {};
    }

    const HighlightTokenSpan *findToken(const std::string &source,
                                        const std::vector<HighlightTokenSpan> &tokens,
                                        HighlightTokenKind kind, std::string_view text,
                                        size_t occurrence = 0)
    {
        size_t seen = 0;
        for (const HighlightTokenSpan &token : tokens)
        {
            if (token.kind != kind)
                continue;
            if (tokenText(source, token) != text)
                continue;
            if (seen == occurrence)
                return &token;
            ++seen;
        }
        return nullptr;
    }

    bool hasModifier(const HighlightTokenSpan &token, uint32_t modifier)
    {
        return (token.modifiers & modifier) != 0;
    }
} // namespace

TEST_CASE("SemanticHighlight.LexicalCategories", "[highlight]")
{
    const std::string source =
        "# top comment\n"
        "const n: Int = 42\n"
        "def f(x: Any) -> Any:\n"
        "    let s: Str = \"hello\"\n"
        "    return x\n";

    const auto tokens = scanLexical(source);

    CHECK(std::any_of(tokens.begin(), tokens.end(), [](const HighlightTokenSpan &t) {
        return t.kind == HighlightTokenKind::Comment && t.position.row == 1 && t.position.col == 1 &&
               t.length == 13;
    }));
    CHECK(std::any_of(tokens.begin(), tokens.end(), [](const HighlightTokenSpan &t) {
        return t.kind == HighlightTokenKind::Keyword && t.position.row == 2 && t.position.col == 1 &&
               t.length == 5;
    }));
    CHECK(std::any_of(tokens.begin(), tokens.end(), [](const HighlightTokenSpan &t) {
        return t.kind == HighlightTokenKind::Number && t.position.row == 2 && t.position.col == 16 &&
               t.length == 2;
    }));
    CHECK(std::any_of(tokens.begin(), tokens.end(), [](const HighlightTokenSpan &t) {
        return t.kind == HighlightTokenKind::String && t.position.row == 4 && t.position.col == 18 &&
               t.length == 7;
    }));
    CHECK(std::any_of(tokens.begin(), tokens.end(), [](const HighlightTokenSpan &t) {
        return t.kind == HighlightTokenKind::Operator;
    }));

    // 非关键字标识符留给语义收集路径；词法扫描不能把它们当成 variable 或 keyword。
    for (const HighlightTokenSpan &token : tokens)
        CHECK(token.kind != HighlightTokenKind::Variable);
}

TEST_CASE("SemanticHighlight.LexicalUnicodeLengths", "[highlight]")
{
    const auto tokens = scanLexical("# 注释🙂\nlet x: Any = 1\n");
    REQUIRE_FALSE(tokens.empty());
    const auto comment = std::find_if(tokens.begin(), tokens.end(), [](const HighlightTokenSpan &t) {
        return t.kind == HighlightTokenKind::Comment;
    });
    REQUIRE(comment != tokens.end());
    CHECK(comment->position.row == 1);
    CHECK(comment->position.col == 1);
    CHECK(comment->length == 5); // '#', 空格, 注, 释, emoji 各一个 code point
}

TEST_CASE("SemanticHighlight.VariablesParametersFunctions", "[highlight]")
{
    const std::string source =
        "# comment\n"
        "const answer: Int = 42\n"
        "def greet(name: Any) -> Any:\n"
        "    let local: Any = name\n"
        "    return local\n"
        "greet(answer)\n";
    const auto tokens = compileTokens(source);

    const auto *answerDecl = findToken(source, tokens, HighlightTokenKind::Variable, "answer", 0);
    const auto *answerRef = findToken(source, tokens, HighlightTokenKind::Variable, "answer", 1);
    REQUIRE(answerDecl != nullptr);
    REQUIRE(answerRef != nullptr);
    CHECK(hasModifier(*answerDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*answerDecl, HIGHLIGHT_MOD_READONLY));
    CHECK_FALSE(hasModifier(*answerRef, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*answerRef, HIGHLIGHT_MOD_READONLY));

    const auto *greetDecl = findToken(source, tokens, HighlightTokenKind::Function, "greet", 0);
    const auto *greetRef = findToken(source, tokens, HighlightTokenKind::Function, "greet", 1);
    REQUIRE(greetDecl != nullptr);
    REQUIRE(greetRef != nullptr);
    CHECK(hasModifier(*greetDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK_FALSE(hasModifier(*greetRef, HIGHLIGHT_MOD_DECLARATION));

    const auto *nameDecl = findToken(source, tokens, HighlightTokenKind::Parameter, "name", 0);
    const auto *nameRef = findToken(source, tokens, HighlightTokenKind::Parameter, "name", 1);
    REQUIRE(nameDecl != nullptr);
    REQUIRE(nameRef != nullptr);
    CHECK(hasModifier(*nameDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK_FALSE(hasModifier(*nameRef, HIGHLIGHT_MOD_DECLARATION));

    const auto *localDecl = findToken(source, tokens, HighlightTokenKind::Variable, "local", 0);
    const auto *localRef = findToken(source, tokens, HighlightTokenKind::Variable, "local", 1);
    REQUIRE(localDecl != nullptr);
    REQUIRE(localRef != nullptr);
    CHECK(hasModifier(*localDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK_FALSE(hasModifier(*localRef, HIGHLIGHT_MOD_DECLARATION));

    const auto *intRef = findToken(source, tokens, HighlightTokenKind::Class, "Int");
    const auto *anyRef = findToken(source, tokens, HighlightTokenKind::Class, "Any");
    REQUIRE(intRef != nullptr);
    REQUIRE(anyRef != nullptr);
    CHECK(hasModifier(*intRef, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
    CHECK(hasModifier(*intRef, HIGHLIGHT_MOD_READONLY));
    CHECK(hasModifier(*anyRef, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
}

TEST_CASE("SemanticHighlight.TypesMembersAndParameters", "[highlight]")
{
    const std::string source =
        "enum E:\n"
        "    A\n"
        "    B\n"
        "interface I:\n"
        "    const p: Any\n"
        "    def f(a: Int) -> Any\n"
        "class C:\n"
        "    let prop: Any = 1\n"
        "    const ro: Any = 2\n"
        "    def method(a: Any) -> Any:\n"
        "        pass\n";
    const auto tokens = compileTokens(source);

    const auto *enumDecl = findToken(source, tokens, HighlightTokenKind::Enum, "E");
    REQUIRE(enumDecl != nullptr);
    CHECK(hasModifier(*enumDecl, HIGHLIGHT_MOD_DECLARATION));
    for (const char *item : {"A", "B"})
    {
        const auto *itemDecl = findToken(source, tokens, HighlightTokenKind::EnumMember, item);
        REQUIRE(itemDecl != nullptr);
        CHECK(hasModifier(*itemDecl, HIGHLIGHT_MOD_DECLARATION));
    }

    const auto *interfaceDecl = findToken(source, tokens, HighlightTokenKind::Interface, "I");
    REQUIRE(interfaceDecl != nullptr);
    CHECK(hasModifier(*interfaceDecl, HIGHLIGHT_MOD_DECLARATION));
    const auto *interfaceProp = findToken(source, tokens, HighlightTokenKind::Property, "p");
    REQUIRE(interfaceProp != nullptr);
    CHECK(hasModifier(*interfaceProp, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*interfaceProp, HIGHLIGHT_MOD_READONLY));
    const auto *interfaceMethod = findToken(source, tokens, HighlightTokenKind::Method, "f");
    REQUIRE(interfaceMethod != nullptr);
    CHECK(hasModifier(*interfaceMethod, HIGHLIGHT_MOD_DECLARATION));

    const auto *classDecl = findToken(source, tokens, HighlightTokenKind::Class, "C");
    REQUIRE(classDecl != nullptr);
    CHECK(hasModifier(*classDecl, HIGHLIGHT_MOD_DECLARATION));
    const auto *propDecl = findToken(source, tokens, HighlightTokenKind::Property, "prop");
    const auto *roDecl = findToken(source, tokens, HighlightTokenKind::Property, "ro");
    const auto *methodDecl = findToken(source, tokens, HighlightTokenKind::Method, "method");
    REQUIRE(propDecl != nullptr);
    REQUIRE(roDecl != nullptr);
    REQUIRE(methodDecl != nullptr);
    CHECK(hasModifier(*propDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK_FALSE(hasModifier(*propDecl, HIGHLIGHT_MOD_READONLY));
    CHECK(hasModifier(*roDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*roDecl, HIGHLIGHT_MOD_READONLY));
    CHECK(hasModifier(*methodDecl, HIGHLIGHT_MOD_DECLARATION));

    const auto *interfaceParam = findToken(source, tokens, HighlightTokenKind::Parameter, "a", 0);
    const auto *methodParam = findToken(source, tokens, HighlightTokenKind::Parameter, "a", 1);
    REQUIRE(interfaceParam != nullptr);
    REQUIRE(methodParam != nullptr);
    CHECK(hasModifier(*interfaceParam, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*methodParam, HIGHLIGHT_MOD_DECLARATION));
}

TEST_CASE("SemanticHighlight.MemberReferences", "[highlight]")
{
    const std::string source =
        "class C:\n"
        "    let prop: Any = 1\n"
        "    def method(a: Any) -> Any:\n"
        "        pass\n"
        "let c: Any = C()\n"
        "c.prop\n"
        "c.method(1)\n";
    const auto tokens = compileTokens(source);

    const auto *propDecl = findToken(source, tokens, HighlightTokenKind::Property, "prop", 0);
    const auto *propRef = findToken(source, tokens, HighlightTokenKind::Property, "prop", 1);
    const auto *methodDecl = findToken(source, tokens, HighlightTokenKind::Method, "method", 0);
    const auto *methodRef = findToken(source, tokens, HighlightTokenKind::Method, "method", 1);
    REQUIRE(propDecl != nullptr);
    REQUIRE(propRef != nullptr);
    REQUIRE(methodDecl != nullptr);
    REQUIRE(methodRef != nullptr);
    CHECK(hasModifier(*propDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK_FALSE(hasModifier(*propRef, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*methodDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK_FALSE(hasModifier(*methodRef, HIGHLIGHT_MOD_DECLARATION));
}

TEST_CASE("SemanticHighlight.ImportsAndBuiltinBindings", "[highlight]")
{
    const std::string source =
        "import builtin\n"
        "import builtin as B\n"
        "from builtin import Int\n"
        "from builtin import Int as MyInt\n"
        "let x: MyInt = 1\n"
        "pass\n";
    const auto tokens = compileTokens(source);

    // 第一行 import 的路径段与模块绑定同位置，normalize 合并声明/只读/默认库修饰符。
    const auto *builtinPathBind = findToken(source, tokens, HighlightTokenKind::Namespace, "builtin", 0);
    const auto *builtinPathAlias = findToken(source, tokens, HighlightTokenKind::Namespace, "builtin", 1);
    const auto *moduleAlias = findToken(source, tokens, HighlightTokenKind::Namespace, "B");
    REQUIRE(builtinPathBind != nullptr);
    REQUIRE(builtinPathAlias != nullptr);
    REQUIRE(moduleAlias != nullptr);
    CHECK(hasModifier(*builtinPathBind, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*builtinPathBind, HIGHLIGHT_MOD_READONLY));
    CHECK(hasModifier(*builtinPathBind, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
    CHECK_FALSE(hasModifier(*builtinPathAlias, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*builtinPathAlias, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
    CHECK(hasModifier(*moduleAlias, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*moduleAlias, HIGHLIGHT_MOD_READONLY));
    CHECK(hasModifier(*moduleAlias, HIGHLIGHT_MOD_DEFAULT_LIBRARY));

    const auto *importedDecl = findToken(source, tokens, HighlightTokenKind::Variable, "Int", 0);
    const auto *importedAliasSource = findToken(source, tokens, HighlightTokenKind::Variable, "Int", 1);
    const auto *aliasDecl = findToken(source, tokens, HighlightTokenKind::Variable, "MyInt", 0);
    const auto *aliasRef = findToken(source, tokens, HighlightTokenKind::Variable, "MyInt", 1);
    REQUIRE(importedDecl != nullptr);
    REQUIRE(importedAliasSource != nullptr);
    REQUIRE(aliasDecl != nullptr);
    REQUIRE(aliasRef != nullptr);
    CHECK(hasModifier(*importedDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*importedDecl, HIGHLIGHT_MOD_READONLY));
    CHECK(hasModifier(*importedDecl, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
    CHECK_FALSE(hasModifier(*importedAliasSource, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*importedAliasSource, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
    CHECK(hasModifier(*aliasDecl, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*aliasDecl, HIGHLIGHT_MOD_READONLY));
    CHECK(hasModifier(*aliasDecl, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
    CHECK_FALSE(hasModifier(*aliasRef, HIGHLIGHT_MOD_DECLARATION));
    CHECK(hasModifier(*aliasRef, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
}

TEST_CASE("SemanticHighlight.BuiltinTokenKinds", "[highlight]")
{
    const std::string source =
        "True\n"
        "Bool\n"
        "Iterable\n"
        "op\n"
        "None\n";
    const auto tokens = compileTokens(source);

    const auto *trueToken = findToken(source, tokens, HighlightTokenKind::EnumMember, "True");
    const auto *boolToken = findToken(source, tokens, HighlightTokenKind::Enum, "Bool");
    const auto *iterableToken = findToken(source, tokens, HighlightTokenKind::Interface, "Iterable");
    const auto *opToken = findToken(source, tokens, HighlightTokenKind::Function, "op");
    const auto *noneToken = findToken(source, tokens, HighlightTokenKind::Variable, "None");
    REQUIRE(trueToken != nullptr);
    REQUIRE(boolToken != nullptr);
    REQUIRE(iterableToken != nullptr);
    REQUIRE(opToken != nullptr);
    REQUIRE(noneToken != nullptr);
    for (const HighlightTokenSpan *token : {trueToken, boolToken, iterableToken, opToken, noneToken})
    {
        CHECK(hasModifier(*token, HIGHLIGHT_MOD_DEFAULT_LIBRARY));
        CHECK(hasModifier(*token, HIGHLIGHT_MOD_READONLY));
    }
}
