// 规范化 `.biu` 源代码格式化器（docs/formatting.md）。
#ifndef BIUC_FORMAT_HPP
#define BIUC_FORMAT_HPP

#include <string>

namespace biuc
{
    // 对一段 `.biu` 源码做语法校验并返回规范格式文本；filename 仅用于解析错误信息。
    // 解析失败时抛 std::runtime_error（包含原始 file:row:col 错误）。
    std::string formatSource(const std::string &filename, const std::string &source);
}

#endif // BIUC_FORMAT_HPP
