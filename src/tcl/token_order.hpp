#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace le
{

inline bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

/// @brief How far two strings start the same, without a number that may go on after that.
inline size_t common_start(std::string_view a, std::string_view b)
{
    size_t length = static_cast<size_t>(std::ranges::mismatch(a, b).in1 - a.begin());
    while (length > 0 && is_digit(a[length - 1]))
    {
        --length;
    }
    return length;
}

/// @brief Whether `a` comes before `b`: by character, but a run of digits by its number, so that
/// `shape:2` comes before `shape:10`. Strings that only differ in leading zeros go by character,
/// so two different strings are never equal.
inline bool token_before(std::string_view a, std::string_view b)
{
    size_t i = common_start(a, b);
    size_t j = i;
    while (i < a.size() && j < b.size())
    {
        if (!is_digit(a[i]) || !is_digit(b[j]))
        {
            if (a[i] != b[j])
            {
                return static_cast<unsigned char>(a[i]) < static_cast<unsigned char>(b[j]);
            }
            ++i;
            ++j;
            continue;
        }
        const auto number = [](std::string_view text, size_t &at)
        {
            while (at < text.size() && text[at] == '0')
            {
                ++at;
            }
            const size_t first = at;
            while (at < text.size() && is_digit(text[at]))
            {
                ++at;
            }
            return text.substr(first, at - first);
        };
        const std::string_view left = number(a, i);
        const std::string_view right = number(b, j);
        if (left.size() != right.size())
        {
            return left.size() < right.size();
        }
        if (const int order = left.compare(right); order != 0)
        {
            return order < 0;
        }
    }
    if (i < a.size() || j < b.size())
    {
        return j < b.size();
    }
    return a < b;
}

/// @brief The start of a string as bytes that compare as token_before does: a number is '0', how
/// many digits it has and the digits. Equal keys leave the order open.
inline std::array<uint64_t, 2> token_key(std::string_view text)
{
    std::array<uint64_t, 2> key{};
    size_t used = 0;
    const auto add = [&key, &used](unsigned char byte)
    {
        if (used < 16)
        {
            key[used / 8] |= static_cast<uint64_t>(byte) << (56 - 8 * (used % 8));
        }
        ++used;
    };
    for (size_t at = 0; at < text.size() && used < 16;)
    {
        if (!is_digit(text[at]))
        {
            add(static_cast<unsigned char>(text[at++]));
            continue;
        }
        add('0');
        while (at < text.size() && text[at] == '0')
        {
            ++at;
        }
        const size_t first = at;
        while (at < text.size() && is_digit(text[at]))
        {
            ++at;
        }
        const size_t digits = at - first;
        add(static_cast<unsigned char>(std::min<size_t>(digits, 255)));
        if (digits >= 255)
        {
            break; // its length isn't known here, so neither do its digits decide
        }
        for (size_t digit = first; digit < at && used < 16; ++digit)
        {
            add(static_cast<unsigned char>(text[digit]));
        }
    }
    return key;
}

/// @brief A string to sort and what it belongs to.
template <typename T> struct Token
{
    std::string_view text;
    T object;
    std::array<uint64_t, 2> key{};
};

/// @brief Sorts by token_before and leaves out repeated strings. Most comparisons need only the
/// keys, not the strings, which lie all over the memory: that makes a million tokens several times faster.
template <typename T> void sort_tokens(std::vector<Token<T>> &tokens)
{
    if (tokens.empty())
    {
        return;
    }
    size_t shared = tokens.front().text.size();
    for (const Token<T> &token : tokens)
    {
        shared = std::min(shared, common_start(tokens.front().text.substr(0, shared), token.text));
    }
    for (Token<T> &token : tokens)
    {
        token.key = token_key(token.text.substr(shared));
    }
    std::ranges::sort(tokens, [](const Token<T> &a, const Token<T> &b) { return a.key != b.key ? a.key < b.key : token_before(a.text, b.text); });
    const auto repeated = std::ranges::unique(tokens, {}, &Token<T>::text);
    tokens.erase(repeated.begin(), repeated.end());
}

} // namespace le
