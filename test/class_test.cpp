// 单元测试：类定义语句 classStmt、classBlock 专用块、mixin 语句与 classmethod 标记
//（docs/grammar/class.md）
//
// 覆盖：
//   1. 文法：`class` + 名字 + 可选 typeArgList + 缩进体；`class` / `mixin` 是保留关键字
//   2. **专用块**：classBlock 接受 let / const / def / enum / interface / mixin / class，
//      **不接受**普通语句（解析期即 block parse failed.）
//   3. 分组属性：classStmt {1,true,true,true,true}、mixinStmt {0,true,true,false,true}
//   4. 语义检查：mixin 位置与唯一性、mixin 具名实参、类成员重名、类名唯一
//   5. $IR 形状：$IR/class + class_name + 可选 class_spec / class_mixin + 成员（源码顺序）
//   6. **classmethod 是标记对象**：`@classmethod` 产出 subId = 1 的 $IR/decorated，
//      且**不含** $IR/decorator 子节点 —— 生成代码里不为它产生 biu_invoke
//   7. 代码生成：每个 class 恰一次 biu_class_new；实例成员经 biu_member_def 写入；
//      成员预填充函数被合成；类成员写入类对象
//
// 测试框架：Catch2 v3；MLIR 部分用 C++ API（libMLIR.so）。

#include <catch2/catch_all.hpp>

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../src/biuc/class.hpp"     // $IR/class 形状访问器（irIsClassNode / irClassNameOf / …）
#include "../src/biuc/compile.hpp"   // CompileContext（parse + semanticCheck + transforms）
#include "../src/biuc/decorator.hpp" // $IR/decorated 形状
#include "../src/biuc/mlir_gen.hpp"  // generateIR（$IR → MLIR）
#include "grammar_test_util.hpp"     // makeStream / parseAll / parseError / ruleOf

#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Verifier.h"

using namespace biuc;

namespace
{
    // ------------------------------------------------------------------
    // 1. 编译期辅助（parse + SemanticCheck + transforms → 最终 $IR）
    // ------------------------------------------------------------------

    AST compileText(const std::string &text)
    {
        auto ctx = std::make_unique<CompileContext>(
            TokenStream(Tokenizer("class.biu", makeStream(text), false)));
        auto ast = ctx->parseTopLevel();
        REQUIRE(ast.has_value());
        ctx->semanticCheck(*ast);
        ctx->resolveImportBindings({});
        return ctx->runTransforms(*ast);
    }

    std::string compileErrorText(const std::string &text)
    {
        try
        {
            compileText(text);
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    // 顶层第 index 条语句（transform 后 module → func → 承载 block，穿透两层）
    const AST *stmtAt(const AST &root, size_t index)
    {
        if (root.subNodes.empty() || !std::holds_alternative<AST>(root.subNodes[0]))
            return nullptr;
        const AST &func = std::get<AST>(root.subNodes[0]);
        if (func.subNodes.empty() || !std::holds_alternative<AST>(func.subNodes[0]))
            return nullptr;
        const AST &block = std::get<AST>(func.subNodes[0]);
        size_t seen = 0;
        for (const auto &sub : block.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                continue;
            if (seen++ == index)
                return &std::get<AST>(sub);
        }
        return nullptr;
    }

    const AST *firstClassNode(const AST &root)
    {
        for (size_t i = 0;; ++i)
        {
            const AST *stmt = stmtAt(root, i);
            if (stmt == nullptr)
                return nullptr;
            if (irIsClassNode(*stmt))
                return stmt;
        }
    }

    // 文法环境（属性 / 装配断言用）
    struct GrammarFixture
    {
        CompileContext ctx;
        explicit GrammarFixture(const std::string &text)
            : ctx(TokenStream(Tokenizer("class.biu", makeStream(text), false))) {}

        StmtRule *stmtRule(const std::u8string &name)
        {
            for (const auto &rule : ctx.commonBlock->subRules)
                if (std::get<1>(rule->rule) == name)
                    return rule.get();
            return nullptr;
        }

        // 规则名为 classBlock 的块（blocks 表里除 commonBlock 之外的那个）
        BlockRule::Ptr classBlock()
        {
            for (const auto &block : ctx.blocks)
                if (std::get<1>(block->rule) == u8"classBlock")
                    return block;
            return nullptr;
        }
    };

    // ------------------------------------------------------------------
    // 2. MLIR 层
    // ------------------------------------------------------------------

    mlir::MLIRContext &mlirContext()
    {
        static mlir::DialectRegistry registry = [] {
            mlir::DialectRegistry reg;
            reg.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
            reg.insert<mlir::scf::SCFDialect, mlir::cf::ControlFlowDialect>();
            return reg;
        }();
        static mlir::MLIRContext ctx(registry);
        ctx.getOrLoadDialect<mlir::func::FuncDialect>();
        ctx.getOrLoadDialect<mlir::LLVM::LLVMDialect>();
        ctx.getOrLoadDialect<mlir::scf::SCFDialect>();
        ctx.getOrLoadDialect<mlir::cf::ControlFlowDialect>();
        return ctx;
    }

    std::string moduleTextOf(const std::string &text, const std::string &moduleName)
    {
        const AST finalAst = compileText(text);
        auto module = generateIR(mlirContext(), finalAst,
                                 std::u8string(moduleName.begin(), moduleName.end()));
        REQUIRE(module);
        if (mlir::failed(mlir::verify(*module)))
            FAIL("generateIR 产物未通过 MLIR verify");
        std::string dumped;
        llvm::raw_string_ostream os(dumped);
        module->print(os);
        return os.str();
    }

    size_t countOf(const std::string &haystack, const std::string &needle)
    {
        size_t count = 0;
        for (size_t at = haystack.find(needle); at != std::string::npos;
             at = haystack.find(needle, at + needle.size()))
            ++count;
        return count;
    }

    // 生成期的错误（`@op` 的「只能用于类方法」在 irGenerateDecorated 判定）需要走一遍
    // 代码生成才能观察到 —— 与 compileErrorText 同款包装，只是把 generateIR 也纳入。
    std::string generateErrorText(const std::string &text, const std::string &moduleName)
    {
        try
        {
            (void)moduleTextOf(text, moduleName);
            return "<no exception>";
        }
        catch (const std::runtime_error &e)
        {
            return e.what();
        }
    }

    // ------------------------------------------------------------------
    // 3. 文法
    // ------------------------------------------------------------------

    TEST_CASE("Class.ParseShapes", "[class]")
    {
        // 最小类：只有一条 let 成员
        const AST ast = parseAll("class C:\n    let x: Int = 1\n");
        const AST *stmt = subAst(ast, 0);
        REQUIRE(stmt != nullptr);
        CHECK(ruleOf(*stmt) == "builtin/classStmt");

        auto info = classInfoOf(*stmt);
        REQUIRE(info.has_value());
        CHECK(info->name == u8"C");
        CHECK(info->specParams.empty()); // 无 typeArgList
        REQUIRE(info->body != nullptr);
        CHECK(ruleOf(*info->body) == "builtin/classBlock");

        // 类体成员
        const std::vector<const AST *> members = classMembersOf(info->body);
        REQUIRE(members.size() == 1);
        CHECK(ruleOf(*members[0]) == "builtin/letStmt");

        // 类型特化参数：`class C{T: Any}`（与 def 的 typeArgList 同形）
        const AST specAst = parseAll("class D{T: Any}:\n    let x: T = 1\n");
        const AST *specStmt = subAst(specAst, 0);
        REQUIRE(specStmt != nullptr);
        auto specInfo = classInfoOf(*specStmt);
        REQUIRE(specInfo.has_value());
        CHECK(specInfo->specParams.size() == 1);
        CHECK(specInfo->specParams[0].name == u8"T");

        // 空类体 `class C: { }` 不存在 —— 类体至少要有缩进内容；这里验证「只有 mixin」的形态
        const AST mixinOnly = parseAll("class E:\n    mixin(A)\n");
        auto mixinInfo = classInfoOf(*subAst(mixinOnly, 0));
        REQUIRE(mixinInfo.has_value());
        CHECK(classMembersOf(mixinInfo->body).size() == 1);
        CHECK(ruleOf(*classMembersOf(mixinInfo->body)[0]) == "builtin/mixinStmt");

        // `class` / `mixin` 已成为保留关键字（不能再作标识符）
        auto keywords = std::make_shared<std::set<std::u8string>>();
        (void)makeStandardBlock(keywords);
        CHECK(keywords->count(u8"class") == 1);
        CHECK(keywords->count(u8"mixin") == 1);
    }

    TEST_CASE("Class.MixinParseShapes", "[class]")
    {
        // 无实参 / 单实参 / 多实参
        for (const char *text : {"class C:\n    mixin()\n",
                                 "class C:\n    mixin(A)\n",
                                 "class C:\n    mixin(A, B)\n"})
        {
            INFO(text);
            const AST ast = parseAll(text);
            auto info = classInfoOf(*subAst(ast, 0));
            REQUIRE(info.has_value());
            const std::vector<const AST *> members = classMembersOf(info->body);
            REQUIRE(members.size() == 1);
            auto mixin = mixinInfoOf(*members[0]);
            REQUIRE(mixin.has_value());
            CHECK(std::count_if(mixin->args.begin(), mixin->args.end(),
                                [](const MixinArg &a) { return a.named; }) == 0);
        }

        // 具名实参能被解析（但语义层拒绝，见 Class.SemanticRejects）
        const AST ast = parseAll("class C:\n    mixin(a = 1)\n");
        auto info = classInfoOf(*subAst(ast, 0));
        REQUIRE(info.has_value());
        auto mixin = mixinInfoOf(*classMembersOf(info->body)[0]);
        REQUIRE(mixin.has_value());
        REQUIRE(mixin->args.size() == 1);
        CHECK(mixin->args[0].named);
        CHECK(mixin->args[0].name == u8"a");
    }

    TEST_CASE("Class.Attributes", "[class]")
    {
        GrammarFixture f("class C:\n    let x: Int = 1\n");

        StmtRule *classStmt = f.stmtRule(u8"classStmt");
        REQUIRE(classStmt != nullptr);
        CHECK(classStmt->attr.category == 1);
        CHECK(classStmt->attr.head);
        CHECK(classStmt->attr.next);
        CHECK(classStmt->attr.tail);      // 每条 class 自成一组
        CHECK(classStmt->attr.tailable);  // 可作 sub-block 末条
        REQUIRE(classStmt->subBlock != nullptr);
        CHECK(std::get<1>(classStmt->subBlock->rule) == u8"classBlock");

        // mixinStmt **只**注册在 classBlock 上（模块级写 mixin 在解析期即失败），
        // 因此从 classBlock 的语句集里查，而不是 commonBlock。
        BlockRule::Ptr classBlock = f.classBlock();
        REQUIRE(classBlock != nullptr);
        StmtRule *mixinStmt = nullptr;
        for (const auto &rule : classBlock->subRules)
            if (std::get<1>(rule->rule) == u8"mixinStmt")
                mixinStmt = rule.get();
        REQUIRE(mixinStmt != nullptr);
        CHECK(mixinStmt->attr.category == 0); // 不参与分组
        CHECK(mixinStmt->attr.head);
        CHECK(mixinStmt->attr.next);
        CHECK(!mixinStmt->attr.tail);
        CHECK(mixinStmt->attr.tailable);
        CHECK(mixinStmt->subBlock == nullptr); // 行尾即结束

        // classBlock 的语句集：复用 commonBlock 的五条成员规则 + mixin + class（+ decorator）
        std::set<std::u8string> names;
        for (const auto &rule : classBlock->subRules)
            names.insert(std::get<1>(rule->rule));
        for (const char8_t *required : {u8"letStmt", u8"constStmt", u8"defStmt", u8"enumStmt",
                                        u8"interfaceStmt", u8"mixinStmt", u8"classStmt"})
            CHECK(names.count(std::u8string(required)) == 1);
        // 类体内也能写装饰器（@classmethod）
        CHECK(names.count(u8"decoratorStmt") == 1);
        // **不装配** expression-stmt ⇒ 类体内的普通语句在解析期即失败
        CHECK(names.count(u8"expression-stmt") == 0);
    }

    TEST_CASE("Class.ParseRejects", "[class]")
    {
        // `class` 缺名字
        CHECK(parseError("class:\n    let x: Int = 1\n") != "<no exception>");
        // 类体内的普通语句
        CHECK(parseError("class C:\n    pass\n") != "<no exception>");
        CHECK(parseError("class C:\n    1 + 2\n") != "<no exception>");
        // mixin 缺右括号
        CHECK(parseError("class C:\n    mixin(A\n") != "<no exception>");
    }

    // ------------------------------------------------------------------
    // 4. 语义检查
    // ------------------------------------------------------------------

    TEST_CASE("Class.SemanticRejects", "[class]")
    {
        // mixin 必须是类体第一条
        CHECK(compileErrorText("class C:\n    let x: Int = 1\n    mixin(A)\n") != "<no exception>");
        // mixin 至多一次
        CHECK(compileErrorText("class C:\n    mixin(A)\n    mixin(B)\n") != "<no exception>");
        // mixin 只接受位置实参
        CHECK(compileErrorText("class C:\n    mixin(a = 1)\n") != "<no exception>");
        // 类成员重名
        CHECK(compileErrorText("class C:\n    let x: Int = 1\n    let x: Int = 2\n") !=
              "<no exception>");
        CHECK(compileErrorText("class C:\n    def m() -> Any:\n        return 1\n    let m: Any = 1\n") !=
              "<no exception>");
        // 类名唯一（与同块 def / let 冲突）
        CHECK(compileErrorText("def C() -> Any:\n    return 1\nclass C:\n    let x: Int = 1\n") !=
              "<no exception>");
        // mixin 在首位且只一次 → 合法
        CHECK(compileErrorText("class C:\n    mixin(A)\n    let x: Int = 1\n") == "<no exception>");
    }

    TEST_CASE("Class.ClassmethodRejects", "[class]")
    {
        // `@classmethod` 只能修饰 def
        CHECK(compileErrorText("def f() -> Any:\n    return 1\n@classmethod\nenum E:\n    A\n") !=
              "<no exception>");
        // `__init__` 不允许被装饰为类方法
        CHECK(compileErrorText("class C:\n    @classmethod\n    def __init__() -> Any:\n        return 1\n") !=
              "<no exception>");
        // 普通成员上的 @classmethod → 合法
        CHECK(compileErrorText(
                  "def deco(f: Any) -> Any:\n    return f\n"
                  "class C:\n    @classmethod\n    def m() -> Any:\n        return 1\n") ==
              "<no exception>");
    }

    // ------------------------------------------------------------------
    // 5. $IR 形状
    // ------------------------------------------------------------------

    TEST_CASE("Class.IrShapes", "[class]")
    {
        const AST ast = compileText(
            "class C:\n"
            "    let x: Int = 1\n"
            "    def m() -> Any:\n"
            "        return 1\n");
        const AST *classNode = firstClassNode(ast);
        REQUIRE(classNode != nullptr);
        CHECK(ruleOf(*classNode) == "$IR/class");
        CHECK(irClassNameOf(*classNode) == u8"C");
        CHECK(irClassSpecParamsOf(*classNode).empty());
        CHECK(irClassMixinArgsOf(*classNode).empty());

        // 成员按源码顺序
        const std::vector<const AST *> members = irClassMembersOf(*classNode);
        REQUIRE(members.size() == 2);
        CHECK(ruleOf(*members[0]) == "$IR/var_def");
        CHECK(ruleOf(*members[1]) == "$IR/def");
        CHECK(irDefNameOf(*members[1]) == u8"m");
    }

    TEST_CASE("Class.IrShapesForSpecAndMixin", "[class]")
    {
        const AST ast = compileText(
            "class C{T: Any}:\n"
            "    mixin(A, B)\n"
            "    let x: T = 1\n");
        const AST *classNode = firstClassNode(ast);
        REQUIRE(classNode != nullptr);
        CHECK(irClassNameOf(*classNode) == u8"C");
        CHECK(irClassSpecParamsOf(*classNode).size() == 1);
        CHECK(irClassMixinArgsOf(*classNode).size() == 2);
        // 载荷节点不混进成员列表
        const std::vector<const AST *> members = irClassMembersOf(*classNode);
        REQUIRE(members.size() == 1);
        CHECK(ruleOf(*members[0]) == "$IR/var_def");
    }

    TEST_CASE("Class.ClassmethodMarkerIsNotADecorator", "[class]")
    {
        // `@classmethod` 是 builtin 导出的**标记对象**（不是函数）：它被编译器识别后
        // 从运行期装饰链里摘掉，$IR/decorated 只记 subId = 1，**不带** $IR/decorator 子节点
        //（docs/grammar/class.md §6）。
        const AST ast = compileText("class C:\n    @classmethod\n    def m() -> Any:\n        return 1\n");
        const AST *classNode = firstClassNode(ast);
        REQUIRE(classNode != nullptr);
        const std::vector<const AST *> members = irClassMembersOf(*classNode);
        REQUIRE(members.size() == 1);
        const AST &member = *members[0];
        CHECK(ruleOf(member) == "$IR/decorated");
        CHECK(member.subId >= 1);                 // 类方法标记
        CHECK(irIsClassmethodMarked(member));
        CHECK(irDecoratorsOf(member).empty());    // 运行时装饰链为空
        const AST *inner = irDecoratedDefinitionOf(member);
        REQUIRE(inner != nullptr);
        CHECK(ruleOf(*inner) == "$IR/def");
        CHECK(irDefNameOf(*inner) == u8"m");

        // 叠加普通装饰器：只有普通装饰器进链，标记仍在
        const AST mixed = compileText(
            "def deco(f: Any) -> Any:\n    return f\n"
            "class C:\n    @classmethod\n    @deco\n    def m() -> Any:\n        return 1\n");
        const AST *mixedClass = firstClassNode(mixed);
        REQUIRE(mixedClass != nullptr);
        const std::vector<const AST *> mixedMembers = irClassMembersOf(*mixedClass);
        REQUIRE(mixedMembers.size() == 1);
        CHECK(irIsClassmethodMarked(*mixedMembers[0]));
        CHECK(irDecoratorsOf(*mixedMembers[0]).size() == 1); // deco 仍在链上
    }

    // ------------------------------------------------------------------
    // 6. 代码生成
    // ------------------------------------------------------------------

    TEST_CASE("Class.MlirInvokes", "[class]")
    {
        const std::string text = moduleTextOf(
            "class C:\n"
            "    let x: Int = 1\n"
            "    const y: Int = 2\n"
            "    def m() -> Any:\n"
            "        return 1\n",
            "class_member");

        // 每个 class 恰一次 biu_class_new
        INFO("--- module ---\n" << text);
        CHECK(countOf(text, "llvm.call @biu_class_new") == 1);
        // 成员预填充函数被合成（一张独立的 llvm.func）
        CHECK(text.find("biu_class_prefill$") != std::string::npos);
        // 实例成员经 biu_member_def 写入
        CHECK(countOf(text, "llvm.call @biu_member_def") > 0);
        // 实例方法在预填充期绑定 self；不写 Self 上下文槽
        CHECK(countOf(text, "llvm.call @biu_func_obj_bind_self(") == 1);
        CHECK(countOf(text, "llvm.call @biu_func_obj_bind_self_type(") == 0);
        // 未写 __init__ 时不伪造：成员索引表照样建（ti 由 tuple_new）
        CHECK(countOf(text, "llvm.call @biu_tuple_new") > 0);
    }

    TEST_CASE("Class.ClassmethodAddsNoInvoke", "[class]")
    {
        // **关键验收点**：classmethod 不是函数 ⇒ 它不产生任何 biu_invoke
        const std::string withMarker = moduleTextOf(
            "class C:\n    @classmethod\n    def m() -> Any:\n        return 1\n", "cls_marked");
        CHECK(countOf(withMarker, "llvm.call @biu_invoke") == 0);
        // 类方法：self 槽不绑定，Self 上下文槽绑定所属 class
        CHECK(countOf(withMarker, "llvm.call @biu_func_obj_bind_self(") == 0);
        CHECK(countOf(withMarker, "llvm.call @biu_func_obj_bind_self_type(") == 1);

        // 对照：普通装饰器会产生一次 biu_invoke
        const std::string withDeco = moduleTextOf(
            "def deco(f: Any) -> Any:\n    return f\n"
            "class C:\n    @deco\n    def m() -> Any:\n        return 1\n",
            "cls_deco");
        CHECK(countOf(withDeco, "llvm.call @biu_invoke") > 0);    }

    TEST_CASE("Class.MixinIsPrefillTuple", "[class]")
    {
        const std::string text = moduleTextOf(
            "class Base:\n    let a: Int = 1\n"
            "class Derived:\n    mixin(Base)\n    let b: Int = 2\n",
            "cls_mixin");
        // 两个类各一次构造
        CHECK(countOf(text, "llvm.call @biu_class_new") == 2);
        // mixin 列表以元组传入 biu_class_new 的第 6 个实参（存在 tuple_set 装配）
        CHECK(countOf(text, "llvm.call @biu_tuple_set") > 0);
    }

    // ------------------------------------------------------------------
    // 6. `@op(Operator.<名>)`（docs/grammar/class.md §6.3）
    // ------------------------------------------------------------------

    // `__init__` 只生成**一份**函数体：类定义处＝类成员原型，预填充改为**派生**
    // （docs/grammar/class.md §7）。
    TEST_CASE("Class.InitPrototype", "[class]")
    {
        const std::string text = moduleTextOf(
            "class C:\n"
            "    let x: Int = 1\n"
            "    def __init__(v: Any) -> Any:\n"
            "        return v\n",
            "ct_init_proto");
        // 两份函数对象：成员预填充函数自身 + `__init__` 原型（**没有**第三份 = 预填充不再生成体）
        CHECK(countOf(text, "llvm.call @biu_func_new(") == 2);
        // 预填充：查原型 → 派生（pin = false）→ 写实例槽
        CHECK(countOf(text, "llvm.call @biu_func_obj_derive(") == 1);
        // 原型写类成员槽时绑定 Self 上下文；实例方法预填充不再绑 self
        CHECK(countOf(text, "llvm.call @biu_func_obj_bind_self_type(") == 1);
        CHECK(countOf(text, "llvm.call @biu_func_obj_bind_self(") == 0);
        // 成员写入：实例 `x` + 实例 `__init__` + 类成员原型 `__init__`
        CHECK(countOf(text, "llvm.call @biu_member_def(") == 3);
    }

    TEST_CASE("Class.OpDecoratorGenerates", "[class]")
    {
        const std::string text = moduleTextOf(
            "class C:\n"
            "    @op(Operator.Add)\n"
            "    def add(o: Self, other: Self) -> Self:\n"
            "        return o\n",
            "cls_op_add");
        // @op 由编译器摘除：不进运行期装饰链（不产生 biu_invoke）
        CHECK(countOf(text, "llvm.call @biu_invoke") == 0);
        // 类成员落点：Self 上下文槽绑定所属 class，self 槽不绑定
        CHECK(countOf(text, "llvm.call @biu_func_obj_bind_self_type(") == 1);
        CHECK(countOf(text, "llvm.call @biu_func_obj_bind_self(") == 0);
        // 登记到 __op_table（每类只构造一次 class 对象）
        CHECK(countOf(text, "llvm.call @biu_op_impl_add(") == 1);
        CHECK(countOf(text, "llvm.call @biu_class_new") == 1);
    }

    TEST_CASE("Class.OpDecoratorWithRuntimeDecorator", "[class]")
    {
        // 叠加普通装饰器：只有它进运行期链，@op 仍被摘除
        const std::string text = moduleTextOf(
            "def deco(f: Any) -> Any:\n    return f\n"
            "class C:\n"
            "    @op(Operator.Add)\n"
            "    @deco\n"
            "    def add(o: Self, other: Self) -> Self:\n"
            "        return o\n",
            "cls_op_deco");
        CHECK(countOf(text, "llvm.call @biu_invoke") == 1);
        CHECK(countOf(text, "llvm.call @biu_op_impl_add(") == 1);
    }

    TEST_CASE("Class.OpDecoratorRejects", "[class]")
    {
        // 只能修饰 def
        CHECK(compileErrorText("@op(Operator.Add)\nenum E:\n    A\n") != "<no exception>");
        // `__init__` 不允许
        CHECK(compileErrorText(
                  "class C:\n"
                  "    @op(Operator.Add)\n"
                  "    def __init__(o: Self, p: Self) -> Self:\n"
                  "        return o\n") != "<no exception>");
        // 实参个数必须恰为 1（含空/多参/具名）
        CHECK(compileErrorText(
                  "class C:\n    @op()\n    def m(o: Self) -> Any:\n        return 1\n") !=
              "<no exception>");
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Add, Operator.Sub)\n"
                  "    def m(o: Self) -> Any:\n        return 1\n") != "<no exception>");
        CHECK(compileErrorText(
                  "class C:\n    @op(operator = Operator.Add)\n"
                  "    def m(o: Self, p: Self) -> Any:\n        return 1\n") != "<no exception>");
        // 实参不是 Operator.<名> / 未知成员
        CHECK(compileErrorText(
                  "class C:\n    @op(1)\n    def m(o: Self) -> Any:\n        return 1\n") !=
              "<no exception>");
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Nope)\n"
                  "    def m(o: Self, p: Self) -> Any:\n        return 1\n") != "<no exception>");
        // 六比较符不占槽位
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.LT)\n"
                  "    def m(o: Self, p: Self) -> Any:\n        return 1\n") != "<no exception>");
        // 参数个数 != arity（Add 要 2 个）
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Add)\n"
                  "    def m(o: Self) -> Any:\n        return 1\n") != "<no exception>");
        // 一元运算符要 1 个
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Neg)\n"
                  "    def m(o: Self, p: Self) -> Any:\n        return 1\n") != "<no exception>");
        // 至少一个参数的约束必须是 Self
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Add)\n"
                  "    def m(o: Any, p: Any) -> Any:\n        return 1\n") != "<no exception>");
        // 同一个 def 上至多一个 @op
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Add)\n    @op(Operator.Sub)\n"
                  "    def m(o: Self, p: Self) -> Any:\n        return 1\n") != "<no exception>");
        // 只能在类体（类方法）：模块级 def 上是生成期错误
        CHECK(generateErrorText(
                  "@op(Operator.Add)\ndef m(o: Self, p: Self) -> Any:\n    return 1\n",
                  "cls_op_top") != "<no exception>");

        // 合法：括号包裹的 Self 也算；@op 单独使用即隐含类方法落点
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Add)\n"
                  "    def m(o: (Self), p: Any) -> Any:\n        return 1\n") ==
              "<no exception>");
        CHECK(compileErrorText(
                  "class C:\n    @op(Operator.Hash)\n"
                  "    def h(o: Self) -> Any:\n        return 1\n") == "<no exception>");
    }
} // namespace

TEST_CASE("Class.OpDecoratorConvert", "[class]")
{
    // Convert 的声明形状与其他一元运算符一致：1 个 Self 参数；返回类型即目标（运行期注册校验）
    CHECK(compileErrorText(
              "class C:\n    @op(Operator.Convert)\n"
              "    def m(o: Self) -> Any:\n        return o\n") == "<no exception>");
    // 0 / 2 个参数
    CHECK(compileErrorText(
              "class C:\n    @op(Operator.Convert)\n"
              "    def m() -> Any:\n        return 1\n") != "<no exception>");
    CHECK(compileErrorText(
              "class C:\n    @op(Operator.Convert)\n"
              "    def m(o: Self, p: Self) -> Any:\n        return o\n") != "<no exception>");
    // 参数约束不是 Self
    CHECK(compileErrorText(
              "class C:\n    @op(Operator.Convert)\n"
              "    def m(o: Any) -> Any:\n        return o\n") != "<no exception>");
    // __init__ 不允许
    CHECK(compileErrorText(
              "class C:\n    @op(Operator.Convert)\n"
              "    def __init__(o: Self) -> Any:\n        return o\n") != "<no exception>");
    // 类体外
    CHECK(generateErrorText(
              "@op(Operator.Convert)\ndef m(o: Self) -> Any:\n    return o\n",
              "cls_op_convert_top") != "<no exception>");
    // Convert 没有中缀语法；`convert(a, B)` 只是普通函数调用
    CHECK(compileErrorText("a convert b\n") != "<no exception>");
}
