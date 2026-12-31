#pragma once

// Names of the bits of a bus, such as `data[3]`, or `data_reg_3_` as a
// flattened netlist has them.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace le::schematic
{
    struct BitName
    {
        std::string base; // `data`, `data_reg`
        unsigned index = 0;
    };

    /// @brief Nothing for a name without an index at its end. Of several
    /// indexes, such as `block[2][3]`, the last is the bit's.
    std::optional<BitName> bit_name(std::string_view name, bool with_underscores = false);

    /// @brief One name for several: `data[7:0]`, or `data[7..0]` with gaps,
    /// when they are bits of one bus; else the first with `..`.
    std::string range_name(const std::vector<std::string> &names);
}
