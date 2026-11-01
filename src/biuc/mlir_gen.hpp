// 纯 $IR 规则集 AST → MLIR 生成（docs/compile.md §1 流程⑤ / §3；transform.hpp IR_RULE_SET）
//
// 本头文件实现「输入一个新的 MLIR 上下文、返回一个 ModuleOp 节点」的降级函数
//（MLIR C++ API，mlir/ 头；C API 仅冒烟测试 mlir_smoke_test 仍在使用）：
//   mlir::OwningOpRef<mlir::ModuleOp> generateIR(mlir::MLIRContext &ctx,
//                                                const AST &root,
//                                                std::u8string_view moduleName)
//
// 表驱动：$IR 规则 → MLIR 生成的规则表 irGenTable（RuleKey → 生成回调 IrGenHandler）
// 与通用分派函数 irDispatch——parent 的直接 AST 子节点按表查回调生成 MLIR 节点，
// 全部追加到目标 block（module body；未来 func body 同样走本表）。新增 $IR 规则只需
//「表加一行 + 实现一个 handler」，generateIR / irDispatch 不再改动（例如
// $IR/macro_* 运行期注册语义、func body 的 stmt 级降级属后续轮次，见 §10/roadmap §1）。
//
// - root 必须为 $IR/module（由 builtin/moduleRoot 经 SyntaxConvert 转换得到，
//   见 compile.hpp 注册的 moduleRoot 转换规则）：根节点形态固定为降级入口，
//   不做表项；其子节点生成的 MLIR 节点被添加到当前创建的 MLIR module 节点中
//   （mlir::ModuleOp::create + body 追加）。
// - $IR/func 生成 func.func（mlir::func::FuncOp::create）：函数签名符合 BIU_FN 要求
//   （biu_ptr(runtime_ctx*, biu_ptr, biu_ptr)，docs/runtime/runtime.h）——
//   function_type = (ptr, ptr, ptr) -> ptr；subId 0 = biu_module$init$<名>、
//   subId 1 = biu_module$macro$<名> 入口（docs/runtime/layout.md §6.2），
//   名 = 模块名逐段 mangle（§6.3 由代码生成阶段完成，即 irMangleModuleName）：
//   段内字符全属 [A-Za-z0-9_$] 原样保留、其余整段 base64（b64$ 前缀）、段间 '.' 保留。
//   moduleName 为编译元数据（**规范模块全名**，含 package 首段、点号分隔；AST 不含模块名），
//   由调用方传入——与运行期模块对象 body[0]、moduleCache 路径、import 链的完整名一致。
// - 函数体（func.func 的 body region）本轮生成空 region（1 个空 block）；
//   stmt 级 $IR 降级与 $IR/macro_* 的运行期注册语义（向编译器上下文注册 block/stmt
//   规则）属后续轮次——届时在 irGenerateFunc 内对 funcOp.getBody().front()
//   递归 irDispatch 即可（目标 block 为函数体而非 module body，故 handler 带 block 参数）。
// - 使用 C++ API：调用方需在 MLIRContext 的 DialectRegistry 中注册 func / llvm 方言
//   （本函数内 getOrLoadDialect 确保已加载）；MLIR 上下文由调用方创建并持有
//   （函数只读使用，不创建、不销毁）。
// - 错误语义：root 非 $IR/module、$IR/module 直接子节点非 AST、未知 $IR 节点、
//   $IR/func 的 subId 非法 → 抛 error（file:row:col: 消息，与 parser.hpp 一致）。
//
// header-only（inline）：biuc_core / compiler 目标不链接 MLIR，仅包含本头的目标
//（当前为 test/mlir_gen_test.cpp）需链接 libMLIR.so + 系统 libLLVM-20.so
//（C++ API 实现全部位于 libMLIR.so；libMLIRCAPIIR.a 等 C API 静态库仅冒烟测试使用，
// 见 CMakeLists.txt 与 docs/compile.md §1/§9）。

#ifndef BIUC_MLIR_GEN_HPP
#define BIUC_MLIR_GEN_HPP

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/Builders.h"          // OpBuilder（函数体降级的插入点）
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Location.h" // UnknownLoc（定义于 BuiltinLocationAttributes.h.inc，由 Location.h 包含；本安装无独立 BuiltinLocationAttributes.h 主头）
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/SymbolTable.h" // irEnsureDecl：符号可见性检查
#include "mlir/Dialect/Func/IR/FuncOps.h"     // func::FuncOp / func::FuncDialect
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"  // LLVM::LLVMDialect（含 LLVMOps.h.inc：CallOp / NullOp / ConstantOp / GlobalOp / AddressOfOp）
#include "mlir/Dialect/LLVMIR/LLVMTypes.h"    // LLVM::LLVMPointerType / LLVMArrayType

#include "parser.hpp"
#include "transform.hpp" // IR_RULE_SET / BUILTIN_RULE_SET
#include "base64.hpp"    // base64Encode（模块名非 ASCII 段的符号名安全序列化）

namespace biuc
{
    // 模块名 → 入口符号后缀：逐段转换、段间 '.' 保留
    //（docs/runtime/layout.md §6.2/§6.3：biu_module$init$<名> / biu_module$macro$<名>）。
    // - 段内字符全属 MLIR/LLVM 裸标识符安全集 [A-Za-z0-9_$] → 原样保留：'.' 为 MLIR 裸
    //   标识符 / LLVM IR 裸标识符合法字符（已实证），不再转下划线；
    // - 否则该段整体 base64（base64Encode：无填充、'+'→'_'、'/'→'$'）并加前缀 "b64$"——
    //   '$' 不在模块段字符集中，保证 base64 段与原样 ASCII 段永不碰撞。
    //   该分支覆盖两类段：(a) 含非 ASCII 段（UTF-8 多语言字符，MLIR 符号名无法裸表示）；
    //   (b) 含非标识符 ASCII 字符的段——典型是 package 名（package.yaml 的 name 不做
    //   标识符校验，如 "my-lib"），其 '-' 等字符必须在符号名中转义，否则
    //   ModuleOp::verify / JIT 直接失败。
    inline std::u8string irMangleModuleName(std::u8string_view moduleName)
    {
        std::u8string result;
        size_t start = 0;
        while (true)
        {
            size_t dot = moduleName.find(u8'.', start);
            std::u8string_view seg = (dot == std::u8string_view::npos)
                ? moduleName.substr(start)
                : moduleName.substr(start, dot - start);
            if (std::all_of(seg.begin(), seg.end(), [](char8_t c) {
                    return (c >= u8'a' && c <= u8'z') || (c >= u8'A' && c <= u8'Z') ||
                           (c >= u8'0' && c <= u8'9') || c == u8'_' || c == u8'$';
                }))
                result += seg;
            else
                result += u8"b64$" + base64Encode(seg);
            if (dot == std::u8string_view::npos)
                break;
            result += u8'.';
            start = dot + 1;
        }
        return result;
    }

    // RuleKey → "<set>/<name>" 字符串（错误消息用，如 "$IR/func"）。
    inline std::string irRuleName(const RuleKey &key)
    {
        return std::string(reinterpret_cast<const char *>(std::get<0>(key).data()), std::get<0>(key).size())
            + "/" + std::string(reinterpret_cast<const char *>(std::get<1>(key).data()), std::get<1>(key).size());
    }

    // ---- 通用生成辅助（docs/grammar/import.md §5）----

    // 表驱动分派（定义见下：规则表就位后统一实现；$IR/func 的函数体降级需要它）
    inline void irDispatch(mlir::MLIRContext &ctx, const AST &parent, std::u8string_view moduleName,
                           mlir::Block *block);

    inline mlir::Type irPtrType(mlir::MLIRContext &ctx)
    {
        return mlir::LLVM::LLVMPointerType::get(&ctx, 0);
    }

    // 函数体 block → 所属 module 的 body block（全局字符串常量挂在这里）
    inline mlir::Block *irModuleBodyOf(mlir::Block *funcBody)
    {
        mlir::Operation *owner = funcBody->getParentOp();
        if (owner == nullptr)
            return nullptr;
        auto moduleOp = owner->getParentOfType<mlir::ModuleOp>();
        if (!moduleOp)
            return nullptr;
        return &moduleOp.getBodyRegion().front();
    }

    // 字符串常量 → !llvm.ptr：module 级 llvm.mlir.global internal constant（带结尾 NUL）
    // + llvm.mlir.addressof。每次调用新建一个全局（名字按既有全局数递增，模块内唯一）。
    // 注：本安装的 MLIR 无 `Op::create` 静态工厂 → 一律经 OpBuilder::create<T>。
    inline mlir::Value irStringPtr(mlir::OpBuilder &builder, mlir::Block *funcBody, const std::u8string &text)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        mlir::Block *moduleBody = irModuleBodyOf(funcBody);
        if (moduleBody == nullptr)
            throw std::runtime_error("generateIR：无法定位 module body（函数体未挂接到 module）");
        size_t index = 0;
        for ([[maybe_unused]] auto global : moduleBody->getOps<mlir::LLVM::GlobalOp>())
            ++index;
        std::string name = "__biu_str_" + std::to_string(index);
        std::string data(reinterpret_cast<const char *>(text.data()), text.size());
        data.push_back('\0');
        mlir::OpBuilder moduleBuilder(moduleBody, moduleBody->begin());
        auto arrayTy = mlir::LLVM::LLVMArrayType::get(mlir::IntegerType::get(ctx, 8), data.size());
        moduleBuilder.create<mlir::LLVM::GlobalOp>(mlir::UnknownLoc::get(ctx), arrayTy, /*isConstant=*/true,
                                                   mlir::LLVM::Linkage::Internal, name,
                                                   mlir::StringAttr::get(ctx, data));
        return builder.create<mlir::LLVM::AddressOfOp>(mlir::UnknownLoc::get(ctx), irPtrType(*ctx),
                                                       mlir::FlatSymbolRefAttr::get(ctx, name));
    }

    // 立即量：i64 / i1
    inline mlir::Value irI64(mlir::OpBuilder &builder, int64_t value)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return builder.create<mlir::LLVM::ConstantOp>(mlir::UnknownLoc::get(ctx), mlir::IntegerType::get(ctx, 64),
                                                      builder.getI64IntegerAttr(value));
    }

    inline mlir::Value irBool(mlir::OpBuilder &builder, bool value)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return builder.create<mlir::LLVM::ConstantOp>(mlir::UnknownLoc::get(ctx), mlir::IntegerType::get(ctx, 1),
                                                     builder.getBoolAttr(value));
    }

    // 空指针常量（!llvm.ptr 的 0）
    inline mlir::Value irNull(mlir::OpBuilder &builder)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        return builder.create<mlir::LLVM::ZeroOp>(mlir::UnknownLoc::get(ctx), irPtrType(*ctx));
    }

    // 外部符号声明（llvm.func，无 body）：LLVM 方言要求被 llvm.call / llvm.mlir.addressof
    // 引用的符号在本 module 作用域内可见（否则验证失败「does not reference a symbol in
    // the current scope」）。已存在同名符号 → 恒等返回。
    inline void irEnsureDecl(mlir::Block *moduleBody, llvm::StringRef name, mlir::Type result,
                             llvm::ArrayRef<mlir::Type> inputs)
    {
        mlir::Operation *moduleOp = moduleBody->getParentOp();
        mlir::MLIRContext *ctx = moduleOp->getContext();
        if (mlir::SymbolTable::lookupSymbolIn(moduleOp, name) != nullptr)
            return;
        mlir::OpBuilder moduleBuilder(moduleBody, moduleBody->begin());
        auto fnType = mlir::LLVM::LLVMFunctionType::get(result, inputs);
        moduleBuilder.create<mlir::LLVM::LLVMFuncOp>(mlir::UnknownLoc::get(ctx), name, fnType);
    }

    // runtime C 函数声明（签名见 src/biu_rt/ops.h；全部 !llvm.ptr 参与）
    inline void irDeclareRuntimeFns(mlir::Block *moduleBody)
    {
        mlir::MLIRContext *ctx = moduleBody->getParentOp()->getContext();
        mlir::Type ptr = irPtrType(*ctx);
        mlir::Type i64 = mlir::IntegerType::get(ctx, 64);
        mlir::Type i1 = mlir::IntegerType::get(ctx, 1);
        mlir::Type voidTy = mlir::LLVM::LLVMVoidType::get(ctx);
        irEnsureDecl(moduleBody, "biu_bytes_new", ptr, {ptr, ptr, i64, i1});
        irEnsureDecl(moduleBody, "biu_import", ptr, {ptr, ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_get", ptr, {ptr, ptr, ptr});
        irEnsureDecl(moduleBody, "biu_scope_define", voidTy, {ptr, ptr, ptr, ptr, i1});
    }

    // 目标 module 的 init 入口声明（BIU_FN：biu_ptr(runtime_ctx*, biu_ptr, biu_ptr)）
    inline void irDeclareInitFn(mlir::Block *moduleBody, llvm::StringRef symbol)
    {
        mlir::MLIRContext *ctx = moduleBody->getParentOp()->getContext();
        mlir::Type ptr = irPtrType(*ctx);
        irEnsureDecl(moduleBody, symbol, ptr, {ptr, ptr, ptr});
    }

    // biu_bytes_new(ctx, data, len, pin) —— 名字载体（见下方 pin 说明）
    //
    // pin = false：名称 bytes 在**同一次调用内即被消费**——要么经 biu_import 复制进
    // 完整名（ops.h §5），要么写进 module 变量环境的 var_desc（biu_scope_define）后
    // 由模块可达。本 runtime 的 GC 不在分配路径上触发（只有显式 GCCollect/GCLoop），
    // 故两次调用之间不可能被回收；若将来改为分配触发 GC，须改 pin=true 并显式解除
    // （`unpinGCItem` 是 gc.h 的宏、没有可调用的符号，故当前不能在 IR 里调用它）。
    inline mlir::Value irBytesLiteral(mlir::OpBuilder &builder, mlir::Block *funcBody, mlir::Value ctxValue,
                                      const std::u8string &text)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        mlir::Location loc = mlir::UnknownLoc::get(ctx);
        mlir::Type ptr = irPtrType(*ctx);
        mlir::Value data = irStringPtr(builder, funcBody, text);
        mlir::Value len = irI64(builder, static_cast<int64_t>(text.size()));
        mlir::Value pin = irBool(builder, false);
        auto call = builder.create<mlir::LLVM::CallOp>(loc, mlir::TypeRange{ptr},
                                                       mlir::FlatSymbolRefAttr::get(ctx, "biu_bytes_new"),
                                                       mlir::ValueRange{ctxValue, data, len, pin});
        return call.getResult();
    }

    // 外部 C 函数调用（全部 !llvm.ptr / 立即量参与，可选 !llvm.ptr 返回值）
    inline mlir::Value irCall(mlir::OpBuilder &builder, llvm::StringRef callee, bool hasResult, mlir::ValueRange args)
    {
        mlir::MLIRContext *ctx = builder.getContext();
        mlir::Location loc = mlir::UnknownLoc::get(ctx);
        mlir::TypeRange results = hasResult ? mlir::TypeRange{irPtrType(*ctx)} : mlir::TypeRange{};
        auto call = builder.create<mlir::LLVM::CallOp>(loc, results, mlir::FlatSymbolRefAttr::get(ctx, callee), args);
        return hasResult ? call.getResult() : mlir::Value{};
    }


    // node 的 AST 子节点（$IR/import 的 seg / bind）
    inline std::vector<const AST *> irAstChildren(const AST &node)
    {
        std::vector<const AST *> out;
        for (const auto &sub : node.subNodes)
            if (std::holds_alternative<AST>(sub))
                out.push_back(&std::get<AST>(sub));
        return out;
    }

    // 只含 token 的 $IR 节点的 token 文本
    inline std::u8string irTokenText(const AST &node, size_t index)
    {
        size_t seen = 0;
        for (const auto &sub : node.subNodes)
        {
            if (!std::holds_alternative<TokenStream::Token>(sub))
                continue;
            if (seen++ == index)
                return std::get<TokenStream::Token>(sub).data;
        }
        return u8"";
    }

    // $IR/import（docs/grammar/import.md §5）：[package 段 +] 逐段 biu_import 链 + scope 绑定
    inline void irGenerateImport(mlir::MLIRContext &ctx, const AST &node, std::u8string_view moduleName,
                                 mlir::Block *block)
    {
        (void)moduleName;
        mlir::OpBuilder builder(&ctx);
        builder.setInsertionPointToEnd(block);
        mlir::Location loc = mlir::UnknownLoc::get(&ctx);
        mlir::Type ptr = irPtrType(ctx);

        const AST *pkg = nullptr;
        std::vector<const AST *> segs;
        std::vector<const AST *> binds;
        for (const AST *child : irAstChildren(node))
        {
            if (std::get<1>(child->rule) == u8"import_pkg")
            {
                if (pkg != nullptr)
                    throw error(*node.filename, node.position, "generateIR：$IR/import 只能有一个 import_pkg");
                pkg = child;
            }
            else if (std::get<1>(child->rule) == u8"import_seg")
                segs.push_back(child);
            else if (std::get<1>(child->rule) == u8"import_bind")
                binds.push_back(child);
            else
                throw error(*node.filename, node.position,
                            "generateIR：$IR/import 的子节点只能是 import_pkg / import_seg / import_bind");
        }
        if (binds.empty() || (segs.empty() && pkg == nullptr))
            throw error(*node.filename, node.position, "generateIR：$IR/import 缺少 import_pkg/import_seg 或 import_bind");

        mlir::Value ctxValue = block->getArgument(0);
        mlir::Value moduleValue = block->getArgument(1);
        // LLVM 方言要求被引用符号在本 module 作用域内可见 → 先声明 runtime C 函数
        mlir::Block *moduleBody = irModuleBodyOf(block);
        if (moduleBody == nullptr)
            throw error(*node.filename, node.position, "generateIR：$IR/import 未挂接在 module 下");
        irDeclareRuntimeFns(moduleBody);

        // 链根：package 段（目录型空白 module：包根 module 恒无实现文件，init = NULL）。
        // modules[i] = 链上第 i 个模块实例；首段模块的下标由 import_pkg.subId 给出
        //（0 = package 段本身；1 = 包内第一段）。builtin 等全局模块无 import_pkg（链根 = NULL）。
        mlir::Value base; // 空 = 根模块（NULL base_mod）
        std::vector<mlir::Value> modules;
        std::u8string fullName;
        size_t firstIdx = 0;
        if (pkg != nullptr)
        {
            const std::u8string pkgName = irTokenText(*pkg, 0);
            if (pkgName.empty())
                throw error(*node.filename, node.position, "generateIR：$IR/import_pkg 缺少 package 名 token");
            if (pkg->subId > 1)
                throw error(*node.filename, node.position, "generateIR：$IR/import_pkg 的 subId 非法");
            firstIdx = pkg->subId;
            mlir::Value pkgBytes = irBytesLiteral(builder, block, ctxValue, pkgName);
            base = irCall(builder, "biu_import", /*hasResult=*/true,
                          mlir::ValueRange{ctxValue, irNull(builder), pkgBytes, irNull(builder)});
            modules.push_back(base);
            fullName = pkgName;
        }
        // 规范模块段逐段下行：完整名 = package 名 + "." + 段…（模块对象 body[0] 与入口符号
        // 的 mangle 输入即该完整名，与 compile_manager 的 moduleFullName 一致）
        for (const AST *seg : segs)
        {
            const std::u8string segment = irTokenText(*seg, 0);
            if (segment.empty())
                throw error(*node.filename, node.position, "generateIR：$IR/import_seg 缺少段名 token");
            if (!fullName.empty())
                fullName += u8'.';
            fullName += segment;
            mlir::Value nameBytes = irBytesLiteral(builder, block, ctxValue, segment);
            // 第 4 实参 = 目标 init 入口（BIU_FN）；目录型 module（无源文件）传 NULL
            mlir::Value initFn;
            if (seg->subId != 0)
            {
                std::u8string symbol = u8"biu_module$init$" + irMangleModuleName(fullName);
                llvm::StringRef symbolRef(reinterpret_cast<const char *>(symbol.data()), symbol.size());
                irDeclareInitFn(moduleBody, symbolRef);
                initFn = builder.create<mlir::LLVM::AddressOfOp>(loc, ptr,
                                                                mlir::FlatSymbolRefAttr::get(&ctx, symbolRef));
            }
            else
            {
                initFn = irNull(builder);
            }
            mlir::Value baseArg = base ? base : irNull(builder); // 无 package 段的首个调用 → 根模块
            mlir::Value imported = irCall(builder, "biu_import", /*hasResult=*/true,
                                          mlir::ValueRange{ctxValue, baseArg, nameBytes, initFn});
            base = imported;
            modules.push_back(imported);
        }

        if (firstIdx >= modules.size())
            throw error(*node.filename, node.position,
                        "generateIR：$IR/import_pkg 的首段下标超出链长（缺 import_seg）");

        for (const AST *bind : binds)
        {
            const size_t kind = bind->subId; // 0 = 首段模块；1 = 末段模块；2 = 末段模块成员变量
            if (kind > 2)
                throw error(*node.filename, node.position, "generateIR：$IR/import_bind 的 subId 非法");
            mlir::Value value;
            std::u8string bindName;
            if (kind == 2)
            {
                const std::u8string varName = irTokenText(*bind, 0);
                bindName = irTokenText(*bind, 1);
                if (varName.empty() || bindName.empty())
                    throw error(*node.filename, node.position, "generateIR：$IR/import_bind 缺少变量名/绑定名 token");
                mlir::Value varBytes = irBytesLiteral(builder, block, ctxValue, varName);
                value = irCall(builder, "biu_get", /*hasResult=*/true,
                               mlir::ValueRange{ctxValue, modules.back(), varBytes});
            }
            else
            {
                bindName = irTokenText(*bind, 0);
                if (bindName.empty())
                    throw error(*node.filename, node.position, "generateIR：$IR/import_bind 缺少绑定名 token");
                // kind 0（首段模块）在链上的下标由 import_pkg.subId 给出（0 = package 段本身）
                value = kind == 0 ? modules[firstIdx] : modules.back();
            }
            mlir::Value bindBytes = irBytesLiteral(builder, block, ctxValue, bindName);
            mlir::Value isConst = irBool(builder, true);
            irCall(builder, "biu_scope_define", /*hasResult=*/false,
                   mlir::ValueRange{ctxValue, moduleValue, bindBytes, value, isConst});
        }
    }

    // $IR/pass 与 $IR/macro_*：无生成代码（pass 为无操作；macro 的运行期注册语义留空，
    // docs/compile.md §6.2）。
    inline void irGenerateNoop(mlir::MLIRContext &, const AST &, std::u8string_view, mlir::Block *) {}

    // $IR/func → func.func：sym_name 按 subId 区分入口，function_type 符合 BIU_FN。
    // 函数体：3 个 !llvm.ptr 块参数（ctx / callee / args），按表降级承载 block 的子节点，
    // 末尾 func.return %callee（init 入口返回构造好的 module 对象，docs/runtime/layout.md §6.2）。
    inline void irGenerateFunc(mlir::MLIRContext &ctx, const AST &node, std::u8string_view moduleName, mlir::Block *block)
    {
        if (node.subId != 0 && node.subId != 1)
            throw error(*node.filename, node.position, "generateIR：$IR/func 的 subId 必须为 0（init）或 1（macro）");

        std::u8string symName = (node.subId == 0 ? u8"biu_module$init$" : u8"biu_module$macro$") + irMangleModuleName(moduleName);

        // function_type = (ptr, ptr, ptr) -> ptr（BIU_FN：biu_ptr(runtime_ctx*, biu_ptr, biu_ptr)）
        mlir::Type ptr = mlir::LLVM::LLVMPointerType::get(&ctx, 0);
        mlir::Type inputs[3] = {ptr, ptr, ptr};
        mlir::Type outputs[1] = {ptr};
        mlir::FunctionType fnType = mlir::FunctionType::get(&ctx, inputs, outputs);

        // sym_name / function_type 属性由 FuncOp::create 内建
        //（StringRef 构造自 u8string：经 irMangleModuleName 后必为纯 ASCII——
        // 原样 ASCII 段或 "b64$" + base64 段，裸标识符安全）
        mlir::func::FuncOp funcOp = mlir::func::FuncOp::create(
            mlir::UnknownLoc::get(&ctx),
            llvm::StringRef(reinterpret_cast<const char *>(symName.data()), symName.size()),
            fnType);

        // 先挂到 module body：函数体的降级需要经父链定位 module（全局字符串常量）
        block->push_back(funcOp.getOperation());

        // 函数体：1 个 region、1 个 block；addEntryBlock 按 function_type 自动补 3 个
        // 入口参数（!llvm.ptr × 3 = BIU_FN 的 ctx / callee / args）
        mlir::Block *body = funcOp.addEntryBlock();

        // 承载 block = subNodes[0]（builtin/commonBlock，语法转换后仍属 builtin 规则集）
        if (node.subNodes.empty() || !std::holds_alternative<AST>(node.subNodes[0]))
            throw error(*node.filename, node.position, "generateIR：$IR/func 缺少承载 block 子节点");
        const AST &carrier = std::get<AST>(node.subNodes[0]);
        irDispatch(ctx, carrier, moduleName, body);

        // 末尾返回被构造的 module 对象（callee = body 的第二个参数）
        mlir::OpBuilder builder(&ctx);
        builder.setInsertionPointToEnd(body);
        builder.create<mlir::func::ReturnOp>(mlir::UnknownLoc::get(&ctx), mlir::ValueRange{body->getArgument(1)});
    }

    // 表驱动：$IR 规则 → 生成回调。handler 契约：按 node 生成 MLIR 节点并追加到
    // 目标 block（module body 或未来 func body——handler 自行决定挂载位置）。
    using IrGenHandler = void (*)(mlir::MLIRContext &ctx, const AST &node,
                                  std::u8string_view moduleName, mlir::Block *block);

    // 一条 $IR 规则的表项：RuleKey → handler（风格同 transform.hpp TransformRule）。
    struct IrRuleEntry
    {
        RuleKey key;
        IrGenHandler handler;
    };

    // $IR 规则表：新增规则 = 表加一行 + 实现 handler，generateIR / irDispatch 不再改动
    //（$IR/import 及其 import_pkg/import_seg/import_bind 载荷由 docs/grammar/import.md §5
    // 定义；$IR/pass 与 $IR/macro_* 无生成代码）。
    // 规则少故线性查找；后续规则增多可换 std::unordered_map<RuleKey, IrGenHandler>
    //（C++20 提供 std::hash<tuple<u8string, u8string>>）。
    inline const std::array<IrRuleEntry, 9> irGenTable = {{
        {RuleKey{IR_RULE_SET, u8"func"}, &irGenerateFunc},
        {RuleKey{IR_RULE_SET, u8"import"}, &irGenerateImport},
        {RuleKey{IR_RULE_SET, u8"import_pkg"}, &irGenerateNoop},   // 仅作 $IR/import 的载荷
        {RuleKey{IR_RULE_SET, u8"import_seg"}, &irGenerateNoop},   // 同上
        {RuleKey{IR_RULE_SET, u8"import_bind"}, &irGenerateNoop},  // 同上
        {RuleKey{IR_RULE_SET, u8"pass"}, &irGenerateNoop},
        {RuleKey{IR_RULE_SET, u8"macro_block"}, &irGenerateNoop},     // $IR/macro_* 运行期注册留空
        {RuleKey{IR_RULE_SET, u8"macro_block_add"}, &irGenerateNoop}, // 同上
        {RuleKey{IR_RULE_SET, u8"macro_stmt"}, &irGenerateNoop},      // 同上
    }};

    // 通用分派：parent 的直接 AST 子节点按 irGenTable 查回调生成 MLIR 节点并追加到
    // block；未注册的 $IR 规则 / 非 AST 子节点 → 抛 error（消息见头部注释错误语义）。
    inline void irDispatch(mlir::MLIRContext &ctx, const AST &parent, std::u8string_view moduleName, mlir::Block *block)
    {
        for (const auto &sub : parent.subNodes)
        {
            if (!std::holds_alternative<AST>(sub))
                throw error(*parent.filename, parent.position, "generateIR：" + irRuleName(parent.rule) + " 的子节点必须为 AST 节点");
            const AST &child = std::get<AST>(sub);
            const auto it = std::find_if(irGenTable.begin(), irGenTable.end(),
                                         [&](const IrRuleEntry &entry) { return entry.key == child.rule; });
            if (it == irGenTable.end())
                throw error(*child.filename, child.position,
                            "generateIR：未实现的 $IR 节点（" + irRuleName(child.rule) + "）");
            it->handler(ctx, child, moduleName, block);
        }
    }

    // 纯 $IR 规则集 AST → MLIR（docs/compile.md §1 流程⑤ / §3）：
    // 输入一个新的 MLIR 上下文（调用方创建并持有，函数只读使用），返回 ModuleOp。
    // root 固定为 $IR/module（降级入口，不做表项）；子节点经 irDispatch 按表分派，
    // 生成的 MLIR 节点全部追加到当前创建的 MLIR module 节点中。
    inline mlir::OwningOpRef<mlir::ModuleOp> generateIR(mlir::MLIRContext &ctx, const AST &root, std::u8string_view moduleName)
    {
        if (root.rule != RuleKey{IR_RULE_SET, u8"module"})
            throw error(*root.filename, root.position, "generateIR：根节点必须为 $IR/module");

        // 加载 func / llvm 方言（func.func 与 llvm.ptr 需要；注册于调用方上下文的
        // DialectRegistry，此处经 getOrLoadDialect 确保已加载）
        ctx.getOrLoadDialect<mlir::func::FuncDialect>();
        ctx.getOrLoadDialect<mlir::LLVM::LLVMDialect>();

        // 创建 module op 并取 body block（「返回一个 ModuleOp 节点」；
        // ModuleOp::create 已建 region + 1 个空 block）
        mlir::ModuleOp moduleOp = mlir::ModuleOp::create(mlir::UnknownLoc::get(&ctx));
        mlir::Block *body = &moduleOp.getBodyRegion().front();

        // $IR/module 的子节点 → MLIR 节点，按表分派并追加到 module body
        irDispatch(ctx, root, moduleName, body);

        return mlir::OwningOpRef<mlir::ModuleOp>(moduleOp);
    }
} // namespace biuc

#endif // BIUC_MLIR_GEN_HPP
