#include "bit_names.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <functional>
#include <utility>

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
        std::vector<std::pair<unsigned, std::string>> bits;
        std::string base;
        for (const std::string &name : names)
        {
            const std::optional<BitName> bit = bit_name(name, true);
            if (!bit || (!bits.empty() && bit->base != base))
                return names.size() == 1 ? name : names.front() + " ..";
            base = bit->base;
            bits.emplace_back(bit->index, name);
        }
        std::ranges::stable_sort(bits, std::ranges::greater{}, &std::pair<unsigned, std::string>::first);
        std::vector<std::string> sorted;
        for (auto &[index, name] : bits)
            sorted.push_back(std::move(name));
        return bits_name(sorted);
    }

    std::string bits_name(const std::vector<std::string> &names)
    {
        // Names of one bus after each other, their indexes in runs that go up
        // or down by one.
        struct Run
        {
            unsigned first = 0;
            unsigned last = 0;
        };
        constexpr std::size_t kMostRuns = 4;
        std::string text;
        std::size_t runs = 0;
        for (std::size_t i = 0; i < names.size();)
        {
            if (runs == kMostRuns)
                return text + " ..";
            if (i > 0)
                text += ",";
            const std::optional<BitName> first = bit_name(names[i], true);
            if (!first)
            {
                text += names[i++];
                ++runs;
                continue;
            }
            std::vector<Run> of_bus;
            bool all = true;
            std::size_t next = i;
            while (next < names.size())
            {
                const std::optional<BitName> bit = bit_name(names[next], true);
                if (!bit || bit->base != first->base)
                    break;
                if (runs + of_bus.size() == kMostRuns)
                {
                    all = false;
                    break;
                }
                Run run{bit->index, bit->index};
                long step = 0;
                for (++next; next < names.size(); ++next)
                {
                    const std::optional<BitName> after = bit_name(names[next], true);
                    const long by = after && after->base == first->base ? static_cast<long>(after->index) - static_cast<long>(run.last) : 0;
                    if ((by != 1 && by != -1) || (step != 0 && by != step))
                        break;
                    step = by;
                    run.last = after->index;
                }
                of_bus.push_back(run);
            }
            // A name on its own stays as it is written.
            if (next == i + 1 && all)
                text += names[i];
            else
            {
                text += first->base + "[";
                for (std::size_t r = 0; r < of_bus.size(); ++r)
                    text += (r > 0 ? "," : "") + std::to_string(of_bus[r].first) + (of_bus[r].last != of_bus[r].first ? ":" + std::to_string(of_bus[r].last) : "");
                text += all ? "]" : " ..]";
            }
            if (!all)
                return text;
            runs += of_bus.size();
            i = next;
        }
        return text;
    }
}
