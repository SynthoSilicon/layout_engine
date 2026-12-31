#pragma once

// Makes what a Contents shows smaller: the bits of a bus as one wire, its
// registers as one symbol, and a chain of buffers as one.

#include "cell_logic.hpp"
#include "contents.hpp"

#include <optional>
#include <vector>

namespace le::schematic
{
    struct CollapseOptions
    {
        /// @brief Draws ports, pins and nets that are bits of one bus as one,
        /// where they lead to the same symbols.
        bool buses = true;
        /// @brief Groups the registers or latches that are the bits of one bus
        /// by their names, and have the same clock, set and reset.
        bool registers = true;
        /// @brief Groups buffers and inverters that each drive only the next.
        bool buffers = true;
    };

    /// @brief Collapses what is shown now, in every open block. Cells on the
    /// path, and those in a group already, stay as they are. Without `logic`
    /// there are no registers or buffers.
    void collapse(const Root &root, const CellLogicLibrary &logic, Contents &contents, const CollapseOptions &options = {});

    /// @brief A chain of buffers and inverters, in order, with the pins it is
    /// entered and left by.
    struct BufferChain
    {
        std::vector<InstanceId> cells;
        PinId input, output;
        bool inverts = false;
    };
    /// @brief The chain that all of `cells` make; nothing when they don't.
    std::optional<BufferChain> buffer_chain(const Root &root, const CellLogicLibrary &logic, const std::vector<InstanceId> &cells);
}
