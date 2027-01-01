#pragma once

// Makes what a Contents shows smaller: the bits of a bus as one wire, its
// registers as one symbol, and a chain of buffers as one.

#include "cell_logic.hpp"
#include "contents.hpp"

#include <optional>
#include <vector>

namespace le::schematic
{
    /// @brief What keeps the bits of a register in symbols of their own: a
    /// clock (a latch's enable), set or reset on another net. Without any, the
    /// symbol has a pin for each net, named by the bits on it.
    struct RegisterSplit
    {
        bool clock = false;
        bool set = false;
        bool reset = false;

        friend bool operator==(const RegisterSplit &, const RegisterSplit &) = default;
    };

    struct CollapseOptions
    {
        /// @brief Draws ports and pins that are bits of one bus as one, and the
        /// nets on them, with branches named by their bits where some go
        /// elsewhere.
        bool buses = true;
        /// @brief Groups the registers or latches that are the bits of one bus
        /// by their names.
        bool registers = true;
        /// @brief Groups buffers and inverters that each drive only the next,
        /// with an even number of inverters: of a chain with an odd number, one
        /// stays on its own.
        bool buffers = true;
        RegisterSplit split{};
    };

    /// @brief Collapses what is shown now, in every open block. Cells in a
    /// group already stay as they are, and so do those on the path, but for the
    /// buffers between its ends. Without `logic` there are no registers or
    /// buffers.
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
