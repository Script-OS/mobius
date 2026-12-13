#ifndef BIU_RT_UTF8_H
#define BIU_RT_UTF8_H

// 严格 UTF-8 编解码辅助（docs/runtime/string.md §UTF-8）。
//
// runtime（C）与前端字面量解码（C++，mlir_exp.hpp）共用同一份规则，避免两边对
// 过长编码 / 代理区 / 越界 / 截断的判定不一致。本头零依赖（仅 C 标准头），不分配、
// 不置错、不接触 GCState。
//
// 约定：
//   * 只接受 Unicode scalar value（0..0x10FFFF，排除 D800..DFFF）；
//   * 拒绝过长编码（C0/C1、E0 80..9F、F0 80..8F）、孤立 continuation、截断；
//   * decode_one 失败时不推进 *pos。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline bool biu_utf8_is_scalar(uint32_t cp)
{
    return cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu);
}

// Unicode scalar → 1..4 字节；非法 scalar 返回 0（out 不被写入）。
static inline size_t biu_utf8_encode(uint32_t cp, uint8_t out[4])
{
    if (!biu_utf8_is_scalar(cp))
        return 0;
    if (cp < 0x80u)
    {
        out[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800u)
    {
        out[0] = (uint8_t)(0xC0u | (cp >> 6));
        out[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u)
    {
        out[0] = (uint8_t)(0xE0u | (cp >> 12));
        out[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (uint8_t)(0xF0u | (cp >> 18));
    out[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 4;
}

// 从 data[*pos] 解码一个码点。成功推进 *pos 并写 *cp；失败返回 false。
static inline bool biu_utf8_decode_one(const uint8_t *data, size_t len, size_t *pos,
                                       uint32_t *cp)
{
    if (data == NULL || pos == NULL || cp == NULL || *pos >= len)
        return false;
    const size_t i = *pos;
    const uint8_t b0 = data[i];
    if (b0 < 0x80u)
    {
        *cp = b0;
        *pos = i + 1;
        return true;
    }
    if (b0 >= 0xC2u && b0 <= 0xDFu)
    {
        if (i + 1 >= len || (data[i + 1] & 0xC0u) != 0x80u)
            return false;
        *cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(data[i + 1] & 0x3Fu);
        *pos = i + 2;
        return true;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu)
    {
        if (i + 2 >= len)
            return false;
        const uint8_t b1 = data[i + 1];
        const uint8_t b2 = data[i + 2];
        if ((b2 & 0xC0u) != 0x80u)
            return false;
        if (b0 == 0xE0u)
        {
            if (b1 < 0xA0u || b1 > 0xBFu)
                return false;
        }
        else if (b0 == 0xEDu)
        {
            if (b1 < 0x80u || b1 > 0x9Fu)
                return false;
        }
        else if (b1 < 0x80u || b1 > 0xBFu)
            return false;
        *cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) |
              (uint32_t)(b2 & 0x3Fu);
        *pos = i + 3;
        return true;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u)
    {
        if (i + 3 >= len)
            return false;
        const uint8_t b1 = data[i + 1];
        const uint8_t b2 = data[i + 2];
        const uint8_t b3 = data[i + 3];
        if ((b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u)
            return false;
        if (b0 == 0xF0u)
        {
            if (b1 < 0x90u || b1 > 0xBFu)
                return false;
        }
        else if (b0 == 0xF4u)
        {
            if (b1 < 0x80u || b1 > 0x8Fu)
                return false;
        }
        else if (b1 < 0x80u || b1 > 0xBFu)
            return false;
        const uint32_t value = ((uint32_t)(b0 & 0x07u) << 18) |
                               ((uint32_t)(b1 & 0x3Fu) << 12) |
                               ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
        if (!biu_utf8_is_scalar(value))
            return false;
        *cp = value;
        *pos = i + 4;
        return true;
    }
    return false;
}

static inline bool biu_utf8_validate(const uint8_t *data, size_t len)
{
    if (data == NULL && len != 0)
        return false;
    size_t pos = 0;
    uint32_t cp = 0;
    while (pos < len)
    {
        if (!biu_utf8_decode_one(data, len, &pos, &cp))
            return false;
    }
    return true;
}

#endif // BIU_RT_UTF8_H
