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
//   纯 ASCII 段原样保留、含非 ASCII 段整体 base64（b64$ 前缀）、段间 '.' 保留。
//   moduleName 为编译元数据（模块全名，点号分隔），由调用方传入（AST 不含模块名）。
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

#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Location.h" // UnknownLoc（定义于 BuiltinLocationAttributes.h.inc，由 Location.h 包含；本安装无独立 BuiltinLocationAttributes.h 主头）
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"     // func::FuncOp / func::FuncDialect
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"  // LLVM::LLVMDialect
#include "mlir/Dialect/LLVMIR/LLVMTypes.h"    // LLVM::LLVMPointerType

#include "parser.hpp"
#include "transform.hpp" // IR_RULE_SET / BUILTIN_RULE_SET
#include "base64.hpp"    // base64Encode（模块名非 ASCII 段的符号名安全序列化）

namespace biuc
{
    // 模块名 → 入口符号后缀：逐段转换、段间 '.' 保留
    //（docs/runtime/layout.md §6.2/§6.3：biu_module$init$<名> / biu_module$macro$<名>）。
    // - 纯 ASCII 段（模块段字符集 ASCII 子集 [A-Za-z0-9_]）→ 原样保留：'.' 为
    //   MLIR 裸标识符 / LLVM IR 裸标识符合法字符（已实证），不再转下划线；
    // - 含非 ASCII 段（UTF-8 多语言字符，MLIR 符号名无法裸表示）→ 该段整体 base64
    //   （base64Encode：无填充、'+'→'_'、'/'→'$'）并加前缀 "b64$"——'$' 不在模块段
    //   字符集中，保证 base64 段与原样 ASCII 段永不碰撞；
    // - 段间 '.' 分隔符原样保留（便于识别分段）。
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
            if (std::all_of(seg.begin(), seg.end(),
                            [](char8_t c) { return static_cast<unsigned char>(c) < 0x80; }))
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

    // $IR/func → func.func：sym_name 按 subId 区分入口，function_type 符合 BIU_FN。
    // 函数体本轮为空（1 个 region，含 1 个空 block）。
    // 生成的 op 追加到 block（表驱动 handler 契约：生成并挂到目标 block；
    // 未来 func body 降级在此对 funcOp.getBody().front() 递归 irDispatch）。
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

        // 函数体：本轮为空（1 个 region，含 1 个空 block、无 block 参数）
        funcOp.getBody().emplaceBlock();

        // 挂到目标 block（当前为 module body；未来 func body 降级时改为挂到
        // funcOp.getBody().front() 并由 irDispatch 递归生成 stmt 级节点）
        block->push_back(funcOp.getOperation());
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
    //（如 $IR/macro_* 运行期注册语义、func body 的 stmt 级降级属后续轮次）。
    // 规则少故线性查找；后续规则增多可换 std::unordered_map<RuleKey, IrGenHandler>
    //（C++20 提供 std::hash<tuple<u8string, u8string>>）。
    inline const std::array<IrRuleEntry, 1> irGenTable = {{
        {RuleKey{IR_RULE_SET, u8"func"}, &irGenerateFunc},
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
