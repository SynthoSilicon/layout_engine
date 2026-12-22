#pragma once

#include "../database/database.hpp"
#include "../database/flat_connectivity.hpp"

#include <cstddef>
#include <optional>
#include <ostream>

namespace le
{
    struct SpefWriteCounts
    {
        size_t nets = 0;
        /// @brief Objects whose net isn't in the connectivity's design.
        size_t skipped = 0;
        /// @brief Couplings written as ground capacitances, since the other
        /// net isn't written.
        size_t grounded_couplings = 0;
    };

    /// @brief Writes `corner`'s NetParasitics as SPEF, in the order of
    /// `flat`'s nets: 1 NS, 1 FF, 1 OHM, `/`, `:` and `[ ]`. Coordinates
    /// need `dbu_per_um`. Every object must pass
    /// le::edit::check_net_parasitics.
    SpefWriteCounts write_spef(std::ostream &out, const Root &root, const FlatConnectivity &flat, RcCornerId corner,
                               std::optional<double> dbu_per_um);
}
