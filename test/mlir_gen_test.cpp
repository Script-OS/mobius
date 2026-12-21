// MLIR 生成测试：纯 $IR 规则集 AST → MLIR（src/biuc/mlir_gen.hpp）
//
// 独立于 unit_test（非 Catch2，单独注册 ctest 用例，仿 mlir_smoke_test）：
// 本用例包含 mlir_gen.hpp（header-only），需链接 libMLIR.so + 系统 libLLVM-20.so
//（C++ API 实现全部位于 libMLIR.so）并持有 MLIR 头路径。
//
// 覆盖（docs/compile.md §3/§9、docs/runtime/layout.md §6.2、docs/runtime/runtime.h）：
// - generateIR 输入一个新的 MLIR 上下文（C++ API：DialectRegistry 注册 func/llvm 方言
//   后构造 MLIRContext），返回 OwningOpRef<ModuleOp>（builtin.module）；
// - 表驱动：$IR 规则 → 生成回调（irGenTable，RuleKey → IrGenHandler），子节点经
//   irDispatch 通用分派；$IR/module 的子节点（$IR/func）生成的 MLIR 节点被添加到
//   当前创建的 MLIR module 中（body 内恰 2 个 func.func）；
// - $IR/func 的 sym_name 按 subId 区分 biu_module$init$<名> / biu_module$macro$<名>
//   （名 = 模块名逐段 mangle：纯 ASCII 段原样（'.' 保留）、含非 ASCII 段整体 base64
//   （b64$ 前缀、'+'→'_'、'/'→'$'、无填充），见 mlir_gen.hpp irMangleModuleName），
//   function_type = (ptr, ptr, ptr) -> ptr（BIU_FN）；
// - 错误路径：根非 $IR/module、未知 $IR 节点、$IR/module 子节点非 AST、$IR/func
//   subId 非法 → 抛 error。

#include "../src/biuc/mlir_gen.hpp"

#include <cstdio>
#include <string>

using namespace biuc;

namespace
{
    int failures = 0;

#define CHECK(cond)                                                                      \
    do                                                                                   \
    {                                                                                    \
        if (!(cond))                                                                     \
        {                                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            ++failures;                                                                  \
        }                                                                                \
    } while (0)

    // 手构 $IR/module：子0 = $IR/func（subId 0，init）承载空 commonBlock、
    // 子1 = $IR/func（subId 1，macro）承载空 commonBlock（本轮不降级函数体）。
    AST makeModule()
    {
        AST module;
        module.rule = RuleKey{IR_RULE_SET, u8"module"};
        module.subId = 0;
        module.filename = std::make_shared<std::string>("test.biu");

        auto makeFunc = [&module](size_t subId) {
            AST func;
            func.rule = RuleKey{IR_RULE_SET, u8"func"};
            func.subId = subId;
            func.filename = module.filename;
            AST block;
            block.rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"};
            block.filename = module.filename;
            func.subNodes = {std::move(block)};
            return func;
        };
        module.subNodes = {makeFunc(0), makeFunc(1)};
        return module;
    }

    // 手构 $IR/import：seg × N + bind（docs/grammar/import.md §5）。
    //   segNames 各段名 + hasSource（是否传 init 符号）；bindSubId 0/1/2；
    //   bindTexts：subId 2 → {变量名, 绑定名}，否则 {绑定名}。
    AST makeImport(const std::string &filename, const std::vector<std::pair<std::string, bool>> &segNames,
                   size_t bindSubId, const std::vector<std::string> &bindTexts,
                   const std::string &pkgName = {}, size_t firstSegIndex = 1)
    {
        auto node = [&filename](const RuleKey &rule, size_t subId, const std::vector<std::string> &texts) {
            AST n;
            n.rule = rule;
            n.subId = subId;
            n.filename = std::make_shared<std::string>(filename);
            for (const auto &text : texts)
            {
                TokenStream::Token tok;
                tok.type = Tokenizer::TokenType::Word;
                tok.subtype = IdentifierTokenId;
                tok.position = {};
                tok.data = std::u8string(text.begin(), text.end());
                n.subNodes.push_back(std::move(tok));
            }
            return n;
        };
        AST imp = node(RuleKey{IR_RULE_SET, u8"import"}, 0, {});
        // import_pkg：package 段（链根）；空名 = 不生成（builtin 等全局模块）
        if (!pkgName.empty())
            imp.subNodes.push_back(node(RuleKey{IR_RULE_SET, u8"import_pkg"}, firstSegIndex, {pkgName}));
        for (const auto &[name, hasSource] : segNames)
            imp.subNodes.push_back(node(RuleKey{IR_RULE_SET, u8"import_seg"}, hasSource ? 1 : 0, {name}));
        imp.subNodes.push_back(node(RuleKey{IR_RULE_SET, u8"import_bind"}, bindSubId, bindTexts));
        return imp;
    }

    // 手构「$IR/module + 1 个 init 入口 $IR/func」，函数体携带给定语句序列
    AST makeModuleWith(const std::vector<AST> &stmts)
    {
        AST module;
        module.rule = RuleKey{IR_RULE_SET, u8"module"};
        module.subId = 0;
        module.filename = std::make_shared<std::string>("test.biu");
        AST func;
        func.rule = RuleKey{IR_RULE_SET, u8"func"};
        func.subId = 0; // init 入口
        func.filename = module.filename;
        AST block;
        block.rule = RuleKey{BUILTIN_RULE_SET, u8"commonBlock"};
        block.filename = module.filename;
        for (const auto &stmt : stmts)
            block.subNodes.push_back(stmt);
        func.subNodes = {std::move(block)};
        module.subNodes = {std::move(func)};
        return module;
    }

    // 手构 `$IR/exp`（表达式语句）：subNodes = [表达式子树]。
    // 表达式子树为 commonExp 节点（subId = CommonExpId::Var，第 0 个 token = 标识符）。
    AST makeExpVar(const std::string &filename, const std::string &name)
    {
        AST var;
        var.rule = RuleKey{BUILTIN_RULE_SET, u8"expression-stmt"}; // 表达式节点与语句共用 RuleKey
        var.subId = static_cast<size_t>(CommonExpId::Var);
        var.filename = std::make_shared<std::string>(filename);
        var.position = Tokenizer::CodePosition{1, 1};
        TokenStream::Token tok;
        tok.type = Tokenizer::Tokenizer::TokenType::Word;
        tok.subtype = IdentifierTokenId;
        tok.position = Tokenizer::CodePosition{1, 1};
        tok.data = std::u8string(name.begin(), name.end());
        var.subNodes.push_back(std::move(tok));

        AST exp;
        exp.rule = RuleKey{IR_RULE_SET, u8"exp"};
        exp.subId = 0;
        exp.filename = var.filename;
        exp.position = Tokenizer::CodePosition{1, 1};
        exp.subNodes = {std::move(var)};
        return exp;
    }

    // 统计函数体内指定 callee 的 llvm.call 数量（扫描整个函数 region：表达式 guard
    // 会把函数体拆成多个 CFG 块）
    unsigned countCalls(mlir::Block &body, llvm::StringRef callee)
    {
        unsigned count = 0;
        auto countCall = [&count, callee](mlir::LLVM::CallOp call) {
            auto attr = call.getCalleeAttr();
            if (attr && attr.getValue() == callee)
                ++count;
        };
        if (mlir::Region *region = body.getParent())
            region->walk([&countCall](mlir::LLVM::CallOp call) { countCall(call); });
        else
            body.walk([&countCall](mlir::LLVM::CallOp call) { countCall(call); });
        return count;
    }

    template <typename OpTy>
    unsigned countOps(mlir::Block &body)
    {
        unsigned count = 0;
        auto countOp = [&count](OpTy) { ++count; };
        if (mlir::Region *region = body.getParent())
            region->walk([&countOp](OpTy op) { countOp(op); });
        else
            body.walk([&countOp](OpTy op) { countOp(op); });
        return count;
    }

    // module body 中第一个 func.func 的函数体 block（无 func → nullptr）
    mlir::Block *firstFuncBody(mlir::Block &moduleBody)
    {
        for (auto fn : moduleBody.getOps<mlir::func::FuncOp>())
            return &fn.getBody().front();
        return nullptr;
    }

    // 断言 op 为 func.func 且 sym_name / function_type 符合 BIU_FN 契约。
    void checkFuncOp(mlir::func::FuncOp op, const char *expectSymName)
    {
        // op 名 = "func.func"
        CHECK(op->getName().getStringRef() == "func.func");
        // sym_name == 期望入口符号
        CHECK(op.getSymName() == expectSymName);
        // function_type：FunctionType，3 入 1 出，全部为 llvm.ptr（BIU_FN 签名）
        mlir::FunctionType ft = op.getFunctionType();
        CHECK(ft.getNumInputs() == 3);
        CHECK(ft.getNumResults() == 1);
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getInput(0)));
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getInput(1)));
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getInput(2)));
        CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(ft.getResult(0)));
        // 函数体：1 个 region、1 个 block；3 个入口参数（BIU_FN 的 ctx / callee / args，
        // 全 !llvm.ptr）+ 末尾 func.return（返回 callee = 构造好的 module 对象）
        CHECK(static_cast<bool>(op.getBody().hasOneBlock()));
        mlir::Block &bodyBlock = op.getBody().front();
        CHECK(bodyBlock.getNumArguments() == 3);
        for (unsigned i = 0; i < 3; ++i)
            CHECK(mlir::isa<mlir::LLVM::LLVMPointerType>(bodyBlock.getArgument(i).getType()));
        CHECK(!bodyBlock.empty());
        CHECK(bodyBlock.back().getName().getStringRef() == "func.return");
    }
} // namespace

int main()
{
    // 输入一个新的 MLIR 上下文（C++ API：注册 func / llvm 方言后构造；调用方持有，
    // 函数只读使用。OwningOpRef 声明于其后 → 先于 ctx 析构，顺序正确）。
    mlir::DialectRegistry registry;
    registry.insert<mlir::func::FuncDialect, mlir::LLVM::LLVMDialect>();
    mlir::MLIRContext ctx(registry);

    // 正常路径：$IR/module → ModuleOp
    auto module = generateIR(ctx, makeModule(), u8"test.mod");
    CHECK(module); // OwningOpRef 非空

    // module op 名 = "builtin.module"
    CHECK(module->getOperationName() == "builtin.module");

    // body 内恰 2 个 func.func：init 入口在前、macro 入口在后
    auto funcs = module->getBodyRegion().front().getOps<mlir::func::FuncOp>();
    auto it = funcs.begin();
    CHECK(it != funcs.end());
    checkFuncOp(*it, "biu_module$init$test.mod");
    ++it;
    CHECK(it != funcs.end());
    checkFuncOp(*it, "biu_module$macro$test.mod");
    ++it;
    CHECK(it == funcs.end());

    // 正常路径（UTF-8 模块名）：非 ASCII 段整体 base64（b64$ 前缀）、段间 '.' 保留。
    // 精确值：base64Encode("测试") = "5rWL6K_V"（标准 base64 "5rWL6K+V" 的 '+'→'_'）、
    //         base64Encode("模块") = "5qih5Z2X"（无 +/ 变体字符）。
    {
        auto zh = generateIR(ctx, makeModule(), u8"测试.模块");
        CHECK(zh); // OwningOpRef 非空
        auto funcs2 = zh->getBodyRegion().front().getOps<mlir::func::FuncOp>();
        auto it2 = funcs2.begin();
        CHECK(it2 != funcs2.end());
        checkFuncOp(*it2, "biu_module$init$b64$5rWL6K_V.b64$5qih5Z2X");
        ++it2;
        CHECK(it2 != funcs2.end());
        checkFuncOp(*it2, "biu_module$macro$b64$5rWL6K_V.b64$5qih5Z2X");
        ++it2;
        CHECK(it2 == funcs2.end());
        // 字符集断言：mangle 后符号仅含 [A-Za-z0-9_$.]（无 '+'、'/'、'='）
        for (auto op : funcs2)
        {
            llvm::StringRef name = op.getSymName();
            for (char c : name)
                CHECK((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
                      || c == '_' || c == '$' || c == '.');
        }
    }

    // 正常路径（混合段）：ASCII 段原样保留、非 ASCII 段单独 base64，段间 '.' 保留
    {
        auto mixed = generateIR(ctx, makeModule(), u8"a.测试");
        CHECK(mixed); // OwningOpRef 非空
        auto funcs3 = mixed->getBodyRegion().front().getOps<mlir::func::FuncOp>();
        auto it3 = funcs3.begin();
        CHECK(it3 != funcs3.end());
        checkFuncOp(*it3, "biu_module$init$a.b64$5rWL6K_V");
        ++it3;
        CHECK(it3 != funcs3.end());
        checkFuncOp(*it3, "biu_module$macro$a.b64$5rWL6K_V");
        ++it3;
        CHECK(it3 == funcs3.end());
    }

    // $IR/import 与 $IR/pass 生成（docs/grammar/import.md §5）：
    //   `import a.b as C` → 2 × biu_import（第 1 段目录型传 NULL、第 2 段传 init 符号）
    //   + 1 × biu_scope_define（绑定末段模块）；每段/绑定名各 1 个 global 字符串常量，
    //   用毕 unpinGCItem（4 次：2 个段名 + 1 个绑定名 … 本用例为 3 次 + 0）；
    //   `pass` 不生成任何 MLIR 指令；ModuleOp 通过 verify()。
    {
        auto stmts = std::vector<AST>{
            makeImport("test.biu", {{"a", false}, {"b", true}}, /*bindSubId=*/1, {"C"}),
            AST{.rule = RuleKey{IR_RULE_SET, u8"pass"},
                .subId = 0,
                .filename = std::make_shared<std::string>("test.biu"),
                .position = {},
                .subNodes = {}},
        };
        auto imp = generateIR(ctx, makeModuleWith(stmts), u8"test.mod");
        CHECK(imp);
        CHECK(mlir::succeeded(imp->verify()));
        mlir::Block &body = imp->getBodyRegion().front();
        // 恰 1 个 func.func（init 入口）
        unsigned funcCount = 0;
        for ([[maybe_unused]] auto fn : body.getOps<mlir::func::FuncOp>())
            ++funcCount;
        CHECK(funcCount == 1);
        mlir::Block *fnBody = firstFuncBody(body);
        CHECK(fnBody != nullptr);
        if (fnBody == nullptr)
            return 1;
        CHECK(countCalls(*fnBody, "biu_import") == 2);
        CHECK(countCalls(*fnBody, "biu_scope_define") == 1);
        CHECK(countCalls(*fnBody, "biu_get") == 0);       // 模块形式不取成员
        CHECK(countCalls(*fnBody, "biu_bytes_new") == 3); // 2 段名 + 1 绑定名
        // module 级全局字符串常量：3 个（internal constant）
        unsigned globalCount = 0;
        for ([[maybe_unused]] auto g : body.getOps<mlir::LLVM::GlobalOp>())
            ++globalCount;
        CHECK(globalCount == 3);
        // 首段目录型（无源文件）→ 第 4 实参为 llvm.mlir.zero；第 2 段传 addressof
        unsigned zeroCount = countOps<mlir::LLVM::ZeroOp>(*fnBody);
        unsigned addressOfCount = countOps<mlir::LLVM::AddressOfOp>(*fnBody);
        CHECK(zeroCount == 2);      // base 初值 1 个 + 首段目录型 initFn 1 个
        CHECK(addressOfCount == 4); // 3 个字符串地址 + 1 个 init 符号
    }

    // $IR/import（变量形式）：`from a import v as x` → biu_get 取成员 + 1 次 scope 定义
    {
        auto stmts = std::vector<AST>{
            makeImport("test.biu", {{"a", true}}, /*bindSubId=*/2, {"v", "x"}),
        };
        auto imp = generateIR(ctx, makeModuleWith(stmts), u8"test.mod");
        CHECK(imp);
        CHECK(mlir::succeeded(imp->verify()));
        mlir::Block *fnBody = firstFuncBody(imp->getBodyRegion().front());
        CHECK(fnBody != nullptr);
        if (fnBody == nullptr)
            return 1;
        CHECK(countCalls(*fnBody, "biu_import") == 1);
        CHECK(countCalls(*fnBody, "biu_get") == 1);
        CHECK(countCalls(*fnBody, "biu_scope_define") == 1);
        CHECK(countCalls(*fnBody, "biu_bytes_new") == 3); // 段名 + 变量名 + 绑定名
    }

    // $IR/import_pkg（package 段 = 链根）：`import a.b as C`（package "pkg"）→
    //   3 次 biu_import（pkg / a / b）、1 次 scope 定义；
    //   字符串常量 4 个（pkg 名 + a + b + 绑定名 C）；zero 3 个（pkg 的 base 与 init 各 1、
    //   首段 a 目录型 init 1）；addressof 5 个（4 个字符串地址 + init 符号
    //   @biu_module$init$pkg.a.b —— 完整名含 package 首段）
    {
        auto stmts = std::vector<AST>{
            makeImport("test.biu", {{"a", false}, {"b", true}}, /*bindSubId=*/1, {"C"},
                       /*pkgName=*/"pkg", /*firstSegIndex=*/1),
        };
        auto imp = generateIR(ctx, makeModuleWith(stmts), u8"pkg.test");
        CHECK(imp);
        CHECK(mlir::succeeded(imp->verify()));
        mlir::Block &body = imp->getBodyRegion().front();
        mlir::Block *fnBody = firstFuncBody(body);
        CHECK(fnBody != nullptr);
        if (fnBody == nullptr)
            return 1;
        CHECK(countCalls(*fnBody, "biu_import") == 3);
        CHECK(countCalls(*fnBody, "biu_scope_define") == 1);
        CHECK(countCalls(*fnBody, "biu_get") == 0);
        CHECK(countCalls(*fnBody, "biu_bytes_new") == 4); // pkg 名 + 2 段名 + 绑定名
        unsigned globalCount = 0;
        for ([[maybe_unused]] auto g : body.getOps<mlir::LLVM::GlobalOp>())
            ++globalCount;
        CHECK(globalCount == 4);
        unsigned zeroCount = countOps<mlir::LLVM::ZeroOp>(*fnBody);
        unsigned addressOfCount = countOps<mlir::LLVM::AddressOfOp>(*fnBody);
        CHECK(zeroCount == 3);
        CHECK(addressOfCount == 5);
        std::string text;
        llvm::raw_string_ostream os(text);
        imp->print(os);
        // 完整名 = package 首段 + 规范模块段
        CHECK(os.str().find("@biu_module$init$pkg.a.b") != std::string::npos);
    }

    // 符号 mangle：package 名含非标识符 ASCII（如 "my-lib" 的 '-'）→ 该段整段 base64
    //（'-' 不在 MLIR / LLVM 裸标识符安全集 [A-Za-z0-9_$] 内，原样保留会让 verify 失败）
    {
        auto stmts = std::vector<AST>{
            makeImport("test.biu", {{"mod", true}}, /*bindSubId=*/0, {"mod"},
                       /*pkgName=*/"my-lib", /*firstSegIndex=*/0),
        };
        auto imp = generateIR(ctx, makeModuleWith(stmts), u8"my-lib.test");
        CHECK(imp);
        CHECK(mlir::succeeded(imp->verify())); // 符号名合法（base64 段）
        mlir::Block &body = imp->getBodyRegion().front();
        // 当前 module 的入口符号同样整段 base64：my-lib → b64$bXktbGli
        {
            auto funcs = body.getOps<mlir::func::FuncOp>();
            auto it = funcs.begin();
            CHECK(it != funcs.end());
            CHECK((*it).getSymName() == "biu_module$init$b64$bXktbGli.test");
        }
        std::string text;
        llvm::raw_string_ostream os(text);
        imp->print(os);
        CHECK(os.str().find("@biu_module$init$b64$bXktbGli.mod") != std::string::npos);
    }

    // 错误路径 1：根非 $IR/module → 抛错
    {
        AST bad;
        bad.rule = RuleKey{BUILTIN_RULE_SET, u8"moduleRoot"};
        bad.filename = std::make_shared<std::string>("bad.biu");
        try
        {
            generateIR(ctx, bad, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("$IR/module") != std::string::npos);
        }
    }

    // 错误路径 2：$IR/module 直接子节点为未知 $IR 节点 → 抛「未实现」
    {
        AST unknown;
        unknown.rule = RuleKey{IR_RULE_SET, u8"no_such_rule"}; // 未注册的 $IR 规则
        unknown.filename = std::make_shared<std::string>("u.biu");
        AST mod2;
        mod2.rule = RuleKey{IR_RULE_SET, u8"module"};
        mod2.filename = unknown.filename;
        mod2.subNodes = {std::move(unknown)};
        try
        {
            generateIR(ctx, mod2, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("未实现") != std::string::npos);
        }
    }

    // 错误路径 3：$IR/func 的 subId 非法 → 抛错
    {
        AST func;
        func.rule = RuleKey{IR_RULE_SET, u8"func"};
        func.subId = 7;
        func.filename = std::make_shared<std::string>("f.biu");
        AST mod3;
        mod3.rule = RuleKey{IR_RULE_SET, u8"module"};
        mod3.filename = func.filename;
        mod3.subNodes = {std::move(func)};
        try
        {
            generateIR(ctx, mod3, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("subId") != std::string::npos);
        }
    }

    // 错误路径 4：$IR/module 直接子节点为非 AST（Token）→ 抛「子节点必须为 AST 节点」
    {
        TokenStream::Token tok;
        tok.type = Tokenizer::TokenType::Word;
        tok.subtype = 0;
        tok.position = {};
        tok.data = u8"x";
        AST mod4;
        mod4.rule = RuleKey{IR_RULE_SET, u8"module"};
        mod4.filename = std::make_shared<std::string>("t.biu");
        mod4.subNodes = {std::move(tok)};
        try
        {
            generateIR(ctx, mod4, u8"x");
            CHECK(false); // 不应到达
        }
        catch (const std::exception &e)
        {
            CHECK(std::string(e.what()).find("子节点必须为 AST 节点") != std::string::npos);
        }
    }

    // 调试信息（docs/compile.md §11）：
    // 1) 手构 AST 无位置（position = {0,0}）→ 不崩；函数带 DISubprogram 且 line >= 1
    //    （DWARF 里 line 0 表示「无行号」，绝不能出现），body 调用为 UnknownLoc。
    {
        auto dbg = generateIR(ctx, makeModule(), u8"test.mod");
        CHECK(dbg);
        for (auto fn : dbg->getBodyRegion().front().getOps<mlir::func::FuncOp>())
        {
            auto fused = mlir::dyn_cast<mlir::FusedLoc>(fn.getLoc());
            CHECK(fused != nullptr);
            if (!fused)
                continue;
            auto subprogram = mlir::dyn_cast<mlir::LLVM::DISubprogramAttr>(fused.getMetadata());
            CHECK(subprogram != nullptr);
            if (!subprogram)
                continue;
            CHECK(subprogram.getLine() >= 1);
            CHECK(subprogram.getScopeLine() >= 1);
            CHECK(subprogram.getFile().getName().getValue() == "test.biu");
        }
        mlir::Block *body = firstFuncBody(dbg->getBodyRegion().front());
        CHECK(body != nullptr);
        if (body != nullptr)
            for (auto call : body->getOps<mlir::LLVM::CallOp>())
                CHECK(mlir::isa<mlir::UnknownLoc>(call.getLoc()));
    }
    // 2) emitDebugInfo = false → 函数与指令全为 UnknownLoc（等价旧行为）
    {
        auto plain = generateIR(ctx, makeModule(), u8"test.mod", /*emitDebugInfo=*/false);
        CHECK(plain);
        for (auto fn : plain->getBodyRegion().front().getOps<mlir::func::FuncOp>())
            CHECK(mlir::isa<mlir::UnknownLoc>(fn.getLoc()));
        mlir::Block *body = firstFuncBody(plain->getBodyRegion().front());
        CHECK(body != nullptr);
        if (body != nullptr)
            for (auto call : body->getOps<mlir::LLVM::CallOp>())
                CHECK(mlir::isa<mlir::UnknownLoc>(call.getLoc()));
    }

    // 词法作用域与变量位置分配（docs/grammar/exp.md §9.8）：
    // 1) 标识符经编译期解析 → 按槽号直取（biu_closure_var_at / biu_builtin_var_at），
    //    不再生成名字常量与 biu_get。
    {
        // ambientVars = {"x"} → x 占模块 closure 槽 0 → `x` 生成 biu_callee_closure +
        // biu_closure_var_at(槽 0)
        const std::vector<std::u8string> ambient{u8"x"};
        auto scoped = generateIR(ctx, makeModuleWith({makeExpVar("test.biu", "x")}), u8"test.mod",
                                /*emitDebugInfo=*/false, ambient);
        CHECK(scoped);
        CHECK(mlir::succeeded(scoped->verify()));
        mlir::Block *fnBody = firstFuncBody(scoped->getBodyRegion().front());
        CHECK(fnBody != nullptr);
        if (fnBody != nullptr)
        {
            CHECK(countCalls(*fnBody, "biu_callee_closure") == 1);
            CHECK(countCalls(*fnBody, "biu_closure_var_at") == 1);
            CHECK(countCalls(*fnBody, "biu_closure_parent") == 0); // depth 0
            CHECK(countCalls(*fnBody, "biu_get") == 0);            // 无运行期名字查找
            // 表达式级异常 guard：变量读取后检查 pending 并生成 CFG 分支
            CHECK(countCalls(*fnBody, "biu_exception_pending") >= 1);
            std::string guardText;
            llvm::raw_string_ostream guardOs(guardText);
            scoped->print(guardOs);
            CHECK(guardText.find("cf.cond_br") != std::string::npos);
        }
    }
    // 2) builtin 导出变量默认可见：`Int` → biu_builtin_var_at(BIU_BUILTIN_INT)
    {
        auto scoped = generateIR(ctx, makeModuleWith({makeExpVar("test.biu", "Int")}), u8"test.mod",
                                /*emitDebugInfo=*/false);
        CHECK(scoped);
        CHECK(mlir::succeeded(scoped->verify()));
        mlir::Block *fnBody = firstFuncBody(scoped->getBodyRegion().front());
        CHECK(fnBody != nullptr);
        if (fnBody != nullptr)
        {
            CHECK(countCalls(*fnBody, "biu_builtin_var_at") == 1);
            CHECK(countCalls(*fnBody, "biu_callee_closure") == 0);
            // 下标立即量 == BIU_BUILTIN_INT
            for (auto call : fnBody->getOps<mlir::LLVM::CallOp>())
            {
                auto attr = call.getCalleeAttr();
                if (!attr || attr.getValue() != "biu_builtin_var_at")
                    continue;
                auto cst = call.getOperand(1).getDefiningOp<mlir::LLVM::ConstantOp>();
                CHECK(cst != nullptr);
                if (cst)
                    CHECK(mlir::cast<mlir::IntegerAttr>(cst.getValue()).getInt() ==
                          static_cast<int64_t>(BIU_BUILTIN_INT));
            }
        }
    }
    // 3) 三级查找全未命中 → 编译期抛错（不产出 MLIR）
    {
        bool threw = false;
        try
        {
            auto bad = generateIR(ctx, makeModuleWith({makeExpVar("test.biu", "no_such_var")}), u8"test.mod");
            (void)bad;
        }
        catch (const std::runtime_error &e)
        {
            threw = true;
            CHECK(std::string(e.what()).find("未定义的标识符") != std::string::npos);
            CHECK(std::string(e.what()).find("no_such_var") != std::string::npos);
        }
        CHECK(threw);
    }
    // 4) import 绑定经预扫描编号：`import a as C` 的绑定 C 占槽 0 → `C` 取槽 0
    {
        auto stmts = std::vector<AST>{
            makeImport("test.biu", {{"a", true}}, /*bindSubId=*/1, {"C"}),
            makeExpVar("test.biu", "C"),
        };
        auto scoped = generateIR(ctx, makeModuleWith(stmts), u8"test.mod", /*emitDebugInfo=*/false);
        CHECK(scoped);
        CHECK(mlir::succeeded(scoped->verify()));
        mlir::Block *fnBody = firstFuncBody(scoped->getBodyRegion().front());
        CHECK(fnBody != nullptr);
        if (fnBody != nullptr)
        {
            CHECK(countCalls(*fnBody, "biu_scope_define") == 1);
            CHECK(countCalls(*fnBody, "biu_closure_var_at") == 1); // 读 C
            for (auto call : fnBody->getOps<mlir::LLVM::CallOp>())
            {
                auto attr = call.getCalleeAttr();
                if (!attr || attr.getValue() != "biu_closure_var_at")
                    continue;
                auto cst = call.getOperand(2).getDefiningOp<mlir::LLVM::ConstantOp>();
                CHECK(cst != nullptr);
                if (cst)
                    CHECK(mlir::cast<mlir::IntegerAttr>(cst.getValue()).getInt() == 0); // 首个绑定
            }
        }
    }

    // 结尾：module（OwningOpRef）先于 ctx 析构；MLIRContext 析构自动清理。
    if (failures != 0)
    {
        std::fprintf(stderr, "mlir_gen_test: %d failure(s)\n", failures);
        return 1;
    }
    return 0;
}
