// Catch2（v3.14.0，/usr/local）StringMaker 特化：u8string 与 char8_t 字面量。
//
// C++20 下 std::ostream 对 char8_t* / std::u8string 的插入运算符是删除的，
// Catch2 无法流式打印它们，断言失败时（如比较 Token::data）会显示 "{?}"。
// 这里补充与 Catch2 内置 StringMaker<std::string> 行为一致的打印支持。
//
// 头文件实现（inline / 模板）→ 多个测试翻译单元包含不会产生多重定义；
// 需要 u8string 打印的测试文件 include 本头即可。
//
// 替换自 gtest 时代的 test/print_u8string_shim.cpp（testing::internal::
// PrintU8StringTo 符号 shim）。

#ifndef CATCH2_U8STRING_MAKER_HPP
#define CATCH2_U8STRING_MAKER_HPP

#include <cstddef>
#include <string>

#include <catch2/catch_tostring.hpp>

namespace Catch
{

template<>
struct StringMaker<std::u8string>
{
    static std::string convert(const std::u8string &s);
};

inline std::string StringMaker<std::u8string>::convert(const std::u8string &s)
{
    std::string out("\"");
    for (char8_t c : s)
    {
        out += static_cast<char>(c);
    }
    out += '"';
    return out;
}

template<>
struct StringMaker<char8_t const *>
{
    static std::string convert(char8_t const *s);
};

inline std::string StringMaker<char8_t const *>::convert(char8_t const *s)
{
    if (s == nullptr)
        return "{null}";
    std::u8string u(s);
    return StringMaker<std::u8string>::convert(u);
}

// 字符串字面量 u8"..." 经 stringify 的类型折叠（remove_cv/remove_reference）
// 后为 char8_t[N]，需数组形态的特化才能被命中。
template<std::size_t N>
struct StringMaker<char8_t[N]>
{
    static std::string convert(char8_t const (&s)[N])
    {
        std::u8string u(s, s[N - 1] == char8_t{0} ? N - 1 : N);
        return StringMaker<std::u8string>::convert(u);
    }
};

} // namespace Catch

#endif // CATCH2_U8STRING_MAKER_HPP
