#pragma once

// Fills a Contents with a route of a netlist: a path, a clock network, or what
// drives or is driven by an object.

#include "cell_logic.hpp"
#include "contents.hpp"

#include "flat_connectivity.hpp"

#include "../core/session_types.hpp"

#include <cstddef>
#include <expected>
#include <set>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace le::schematic
{
    /// @brief `net` and those that `assign`s join to it, in its Schematic.
    std::vector<NetId> joined_nets(const Root &root, NetId net);

    /// @brief Somewhere a path goes: a cell's Pin, or one of the top's Ports.
    using PathPoint = std::variant<OccurrenceOf<PinId>, PortId>;

    /// @brief Shows a path's cells and ports, the cells in one row
    /// (Contents::set_path) and out of any group. `points` are in order, each
    /// pin driving the next or in the same cell; the pins of the blocks the
    /// path crosses in between are found here.
    void show_path(const Root &root, Contents &contents, std::span<const PathPoint> points);

    /// @brief Shows the cells and ports on a net, with those that `assign`s
    /// join to it, the cells out of any group. On a net of more than
    /// `group_over` cells, those already shown stay as they are, and the
    /// others of one Design are one symbol.
    void show_net(const Root &root, Contents &contents, const OccurrenceOf<NetId> &net, std::size_t group_over = static_cast<std::size_t>(-1));

    struct FanOptions
    {
        /// @brief Towards the drivers, else towards the loads.
        bool fanin = false;
        /// @brief How many cells deep; 0 for all, up to registers and ports.
        std::size_t levels = 1;
        /// @brief Knows the registers, latches and clock gates, which a trace
        /// shows and doesn't go through. All levels need it.
        const CellLogicLibrary *logic = nullptr;
        /// @brief An error when it reaches more cells.
        std::size_t most = 5000;
    };

    /// @brief Shows cells, nets, pins and top Ports, and what drives them or
    /// is driven by them, across the hierarchy. A cell or a block is traced from its
    /// inputs or its outputs, also a register; supplies are left out. Cells
    /// shown already leave their groups, but for trees of buffers.
    /// `contents` is of `connectivity`'s top, and unchanged after an error.
    std::expected<void, std::string> show_fan(const Root &root, const FlatConnectivity &connectivity, Contents &contents,
                                              std::span<const SchematicObject> from, const FanOptions &options);

    struct ClockOptions
    {
        /// @brief Cells that pass the clock on besides those with one input,
        /// such as clock gates.
        std::set<DesignId> through;
        /// @brief Shows the cells of one Design at the ends of one net as one
        /// symbol.
        bool group = true;
    };

    /// @brief Shows what drives `nets` of `connectivity`, and all they reach
    /// through cells with a single input (buffers and inverters) and
    /// `options.through`, up to and including the first other cells.
    /// `contents` is of `connectivity`'s top.
    void show_clock(const Root &root, const FlatConnectivity &connectivity, Contents &contents, std::span<const FlatConnectivity::Index> nets,
                    const ClockOptions &options = {});
}
