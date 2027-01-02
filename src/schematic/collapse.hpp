#pragma once

// Makes what a Contents shows smaller: the bits of a bus as one wire, its
// registers as one symbol, and a chain or a tree of buffers as one.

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
        /// @brief Groups all buffers and inverters that one net leads to through
        /// others, such as a clock's, and the registers they clock by Design,
        /// out of the groups they are in. Of a branch with an odd number of
        /// inverters, the last stays out, with those of other branches, and so
        /// does what it leads to; or the first, when all branches are odd and
        /// fewer are first. With `registers`, those of a bus stay apart.
        bool trees = false;
        RegisterSplit split{};
    };

    /// @brief Collapses what is shown now, in every open block. Cells in a
    /// group already stay as they are, and so do those on the path, but for the
    /// buffers between its ends. Trees take the other groups apart. Without
    /// `logic` there are no registers or buffers.
    void collapse(const Root &root, const CellLogicLibrary &logic, Contents &contents, const CollapseOptions &options = {});

    /// @brief Undoes what showing more in `contents` did to its groups where it
    /// took cells out of a tree: following a wire of it is no reason to take it
    /// apart. `before` is what was shown.
    void keep_trees(const Root &root, const CellLogicLibrary &logic, const Contents &before, Contents &contents);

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

    /// @brief Buffers and inverters that lead from their `inputs` to their
    /// `outputs`, each level of them driving the next.
    struct BufferTree
    {
        /// @brief Of the first ones, whose nets none of them drives.
        std::vector<PinId> inputs;
        /// @brief One that drives it for each signal with other pins or a Port.
        std::vector<PinId> outputs;
        /// @brief How many of them are in a row, from an input to an output, or
        /// to the last ones of a tree without any.
        std::size_t fewest_levels = 0, most_levels = 0;
        /// @brief Every output is the inverse of the inputs.
        bool inverts = false;
        bool only_inverters = false;
    };
    /// @brief The tree that all of `cells` make; nothing when they don't, or
    /// when only some of the outputs are inverted. Whether its inputs are one
    /// signal is for the caller to see.
    std::optional<BufferTree> buffer_tree(const Root &root, const CellLogicLibrary &logic, const std::vector<InstanceId> &cells);
}
