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

    /// @brief One name for several, in any order: `data[7:0]`, or `data[7,3:0]`
    /// with gaps, when they are bits of one bus; else the first with `..`.
    std::string range_name(const std::vector<std::string> &names);

    /// @brief What a wire with these bits is called, in their order, so that
    /// one that isn't straight never looks so: `data[7:0]`, `data[0:7]`,
    /// `data[3,1],valid`. Ends with `..` after a few runs.
    std::string bits_name(const std::vector<std::string> &names);
}
