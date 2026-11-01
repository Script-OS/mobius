#ifndef BIUC_UTILS_REGEXP_HPP
#define BIUC_UTILS_REGEXP_HPP

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <bits/stdc++.h>

namespace biuc::regexp
{

    using MatchResult = std::vector<std::pair<size_t, size_t>>;

    struct RegExp
    {
        RegExp(const std::u8string &regexp)
        {
            int error;
            size_t offset = 0;
            impl = pcre2_compile((PCRE2_SPTR8)regexp.c_str(), regexp.length(), PCRE2_UTF, &error, &offset, nullptr);
            if (impl == nullptr)
            {
                // this is system text, do not need force utf8
                char x[1025] = {0};
                pcre2_get_error_message(error, (PCRE2_UCHAR8 *)x, 1024);
                throw std::invalid_argument(std::string(x));
            }
        }
        ~RegExp()
        {
            if (impl)
                pcre2_code_free(impl);
        }
        RegExp(const RegExp &value) { impl = pcre2_code_copy(value.impl); }
        RegExp &operator=(const RegExp &value)
        {
            impl = pcre2_code_copy(value.impl);
            return *this;
        }
        RegExp(RegExp &&value)
        {
            impl = value.impl;
            value.impl = nullptr;
        }
        RegExp &operator=(RegExp &&value)
        {
            impl = value.impl;
            value.impl = nullptr;
            return *this;
        }

        bool valid() const { return impl != nullptr; }

        friend bool regexp_match(const std::u8string_view &value, MatchResult &result, const RegExp &regexp);

    private:
        pcre2_code *impl;
    };

    inline bool regexp_match(const std::u8string_view &value, MatchResult &result, const RegExp &regexp)
    {
        if (!regexp.valid())
            return false;
        pcre2_match_data *match_data = pcre2_match_data_create_from_pattern(regexp.impl, nullptr);
        int status = pcre2_match(regexp.impl, (PCRE2_SPTR8)value.begin(), value.length(), 0, 0, match_data, nullptr);
        if (status < 0)
        {
            pcre2_match_data_free(match_data);
            return false;
        }
        size_t N = pcre2_get_ovector_count(match_data);
        auto ptrs = pcre2_get_ovector_pointer(match_data);
        for (size_t i = 0; i < N; i++)
        {
            result.push_back({ptrs[2 * i], ptrs[2 * i + 1]});
        }
        pcre2_match_data_free(match_data);
        return true;
    }

    inline size_t runeCount(const std::u8string &str)
    {
        size_t ret = 0;
        for (const auto &c : str)
        {
            if ((c & 0x80) == 0)
                ret += 1;
        }
        return ret;
    }
}

#endif // BIUC_UTILS_REGEXP_HPP
