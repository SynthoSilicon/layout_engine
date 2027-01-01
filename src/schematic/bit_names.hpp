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
    /// indexes, such as `block[2][3]`, the last is the bit's. `of_cell` is for
    /// an Instance's name: also `data_reg_3_`, and `data[3]$_DFF_P_`, which ends
    /// with the kind of register that synthesis made it from.
    std::optional<BitName> bit_name(std::string_view name, bool of_cell = false);

    /// @brief One name for several: `data[7:0]`, or `data[7..0]` with gaps,
    /// when they are bits of one bus; else the first with `..`.
    std::string range_name(const std::vector<std::string> &names);
}
