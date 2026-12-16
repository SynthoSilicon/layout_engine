#pragma once

// An occurrence: one place a Schematic's object appears in the elaborated
// hierarchy. A Design has one Schematic however often it is instantiated,
// so its Nets, Instances and Ports are shared definitions; an occurrence
// names one of their placements by the Instances walked to reach it.

#include "generated/database/ids.hpp"

#include <compare>
#include <vector>

namespace le
{
    /// @brief The Instances walked from a starting Schematic (the current
    /// one, for tokens) to reach an object's Schematic, outermost first.
    /// Empty: the object is in the starting Schematic itself.
    struct Occurrence
    {
        std::vector<InstanceId> path;

        bool empty() const { return path.empty(); }
        friend auto operator<=>(const Occurrence &, const Occurrence &) = default;
    };

    /// @brief An object and the occurrence it was reached in.
    template <typename IdT>
    struct OccurrenceOf
    {
        IdT id;
        Occurrence occurrence;

        friend auto operator<=>(const OccurrenceOf &, const OccurrenceOf &) = default;
    };
}
