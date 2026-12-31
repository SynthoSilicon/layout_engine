#pragma once

// Fills a Contents with a route of a netlist: a path, or a clock network.

#include "contents.hpp"

#include "flat_connectivity.hpp"

#include <set>
#include <span>
#include <variant>
#include <vector>

namespace le::schematic
{
    /// @brief Somewhere a path goes: a cell's Pin, or one of the top's Ports.
    using PathPoint = std::variant<OccurrenceOf<PinId>, PortId>;

    /// @brief Shows a path's cells and ports, the cells in one row
    /// (Contents::set_path) and out of any group. `points` are in order, each
    /// pin driving the next or in the same cell; the pins of the blocks the
    /// path crosses in between are found here.
    void show_path(const Root &root, Contents &contents, std::span<const PathPoint> points);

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
