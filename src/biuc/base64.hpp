// RFC 4648 §4 base64 编码工具（header-only，供 MLIR 符号名序列化使用）。
//
// 背景（docs/runtime/layout.md §6.2）：模块名允许 UTF-8 多语言字符（模块名段
// 字符集 _*\p{L}[\p{L}\d_]*，\p{L} 为 Unicode 字母），但 MLIR 符号名不支持裸
// UTF-8（已实证：mlir-opt 词法器拒绝字符串字面量中的原始非 ASCII 字节，仅接受
// \xx 转义；裸标识符字符集为 (letter|[_]) (letter|digit|[_$.])*）。因此所有
// MLIR 涉及模块名处默认 base64 序列化以保证可表示。
//
// 变体选择：RFC 4648 §4 标准 base64 输出含 '+' 与 '/'，二者均不在 MLIR 裸
// 标识符 / LLVM IR 裸标识符（[a-zA-Z$._][a-zA-Z$._0-9]*）的字符集内 →
// 替换为 '_' 与 '$'；且无填充（避免 '='）。输出仅含 [A-Za-z0-9_$]，对
// MLIR / LLVM IR / ELF 符号名均安全。
//
// 当前使用方：biuc::irMangleModuleName（mlir_gen.hpp）按模块名段调用；
// 后续 MLIR 涉及模块名的场合（func body 降级、$IR/macro_* 运行期注册等）
// 复用本函数。

#ifndef BIUC_BASE64_HPP
#define BIUC_BASE64_HPP

#include <cstdint>
#include <string>
#include <string_view>

namespace biuc
{
    // RFC 4648 §4 base64：无填充（无 '='）；'+'→'_'、'/'→'$'（符号名安全变体）。
    // 输入任意字节串（UTF-8 模块名段等），输出纯 ASCII（仅 [A-Za-z0-9_$]）。
    inline std::u8string base64Encode(std::u8string_view data)
    {
        // 标准字母表 A-Za-z0-9+/，其中 '+' 与 '/' 替换为 '_' 与 '$'
        //（见文件头注释：MLIR/LLVM 裸标识符不支持 '+' 与 '/'）。
        static constexpr char8_t table[] = u8"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_$";
        std::u8string result;
        result.reserve((data.size() + 2) / 3 * 4);
        size_t i = 0;
        for (; i + 3 <= data.size(); i += 3)
        {
            uint32_t v = (static_cast<uint32_t>(static_cast<uint8_t>(data[i])) << 16)
                       | (static_cast<uint32_t>(static_cast<uint8_t>(data[i + 1])) << 8)
                       | static_cast<uint32_t>(static_cast<uint8_t>(data[i + 2]));
            result += table[(v >> 18) & 0x3F];
            result += table[(v >> 12) & 0x3F];
            result += table[(v >> 6) & 0x3F];
            result += table[v & 0x3F];
        }
        size_t rem = data.size() - i;
        if (rem == 1)
        {
            uint32_t v = static_cast<uint32_t>(static_cast<uint8_t>(data[i])) << 16;
            result += table[(v >> 18) & 0x3F];
            result += table[(v >> 12) & 0x3F];
        }
        else if (rem == 2)
        {
            uint32_t v = (static_cast<uint32_t>(static_cast<uint8_t>(data[i])) << 16)
                       | (static_cast<uint32_t>(static_cast<uint8_t>(data[i + 1])) << 8);
            result += table[(v >> 18) & 0x3F];
            result += table[(v >> 12) & 0x3F];
            result += table[(v >> 6) & 0x3F];
        }
        return result;
    }
}

#endif // BIUC_BASE64_HPP
