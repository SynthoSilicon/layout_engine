#include "bit_names.hpp"

#include <algorithm>
#include <charconv>
#include <set>

namespace le::schematic
{
    std::optional<BitName> bit_name(std::string_view name, bool of_cell)
    {
        if (const std::size_t kind = name.rfind("$_"); of_cell && kind != std::string_view::npos && name.ends_with('_'))
            name = name.substr(0, kind);
        if (name.size() < 3)
            return std::nullopt;
        const char open = name.back() == ']' ? '[' : name.back() == '_' && of_cell ? '_' : '\0';
        const std::size_t at = open ? name.rfind(open, name.size() - 2) : std::string_view::npos;
        if (at == std::string_view::npos || at == 0)
            return std::nullopt;
        BitName bit{.base = std::string(name.substr(0, at))};
        const char *const end = name.data() + name.size() - 1;
        const auto [stop, error] = std::from_chars(name.data() + at + 1, end, bit.index);
        if (error != std::errc{} || stop != end)
            return std::nullopt;
        return bit;
    }

    std::string range_name(const std::vector<std::string> &names)
    {
        if (names.empty())
            return {};
        std::set<unsigned> bits;
        std::string base;
        for (const std::string &name : names)
        {
            const std::optional<BitName> bit = bit_name(name, true);
            if (!bit || (!bits.empty() && bit->base != base))
                return names.size() == 1 ? name : names.front() + " ..";
            base = bit->base;
            bits.insert(bit->index);
        }
        if (bits.size() == 1)
            return names.front();
        const unsigned low = *bits.begin(), high = *bits.rbegin();
        return base + "[" + std::to_string(high) + (high - low + 1 == bits.size() ? ":" : "..") + std::to_string(low) + "]";
    }
}
