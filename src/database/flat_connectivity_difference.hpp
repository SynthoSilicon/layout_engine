#pragma once

// Whether two FlatConnectivitys describe the same netlist, for tests and
// the saved-value checks (core/saved_value_check.hpp): a patched one numbers
// its objects differently from a fresh build and keeps removed ones as dead
// slots, so they compare by occurrence.

#include "flat_connectivity.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

namespace le
{
    /// @brief How `patched` differs from `fresh`, a build() of the same top
    /// and leaf Designs on the same Root, or from itself (a net's pins that
    /// don't name it); "" when it doesn't.
    inline std::string difference(const FlatConnectivity &patched, const FlatConnectivity &fresh)
    {
        using Index = FlatConnectivity::Index;
        constexpr Index none = FlatConnectivity::none;
        const auto live = [](const auto &items) { return std::ranges::count_if(items, [](const auto &item) { return !item.removed; }); };
        if (patched.top() != fresh.top())
            return "another top Design";
        if (patched.hiers().size() != fresh.hiers().size())
            return std::format("{} hierarchical occurrences, not {}", patched.hiers().size(), fresh.hiers().size());
        if (live(patched.leaves()) != live(fresh.leaves()))
            return std::format("{} leaves, not {}", live(patched.leaves()), live(fresh.leaves()));
        if (live(patched.pins()) != live(fresh.pins()))
            return std::format("{} leaf pins, not {}", live(patched.pins()), live(fresh.pins()));
        if (live(patched.nets()) != live(fresh.nets()))
            return std::format("{} nets, not {}", live(patched.nets()), live(fresh.nets()));
        if (patched.ports().size() != fresh.ports().size())
            return std::format("{} top ports, not {}", patched.ports().size(), fresh.ports().size());

        const auto occurrence = [](const FlatConnectivity &flat, Index net)
        { return net == none ? OccurrenceOf<NetId>{} : flat.net_occurrence(net); };
        for (Index at = 0; at < fresh.leaves().size(); ++at)
        {
            const Index mine = patched.leaf(fresh.leaf_occurrence(at));
            if (mine == none || patched.leaves()[mine].removed)
                return std::format("leaf {} is missing", at);
            if (patched.leaves()[mine].design != fresh.leaves()[at].design)
                return std::format("leaf {} is of another Design", at);
        }
        for (Index at = 0; at < fresh.pins().size(); ++at)
        {
            const Index mine = patched.pin(fresh.pin_occurrence(at));
            if (mine == none || patched.pins()[mine].removed)
                return std::format("leaf pin {} is missing", at);
            const FlatConnectivity::Pin &a = patched.pins()[mine], &b = fresh.pins()[at];
            if (a.direction != b.direction || a.use != b.use)
                return std::format("leaf pin {} has another direction or use", at);
            if (occurrence(patched, a.net) != occurrence(fresh, b.net))
                return std::format("leaf pin {} is on another net", at);
        }
        for (Index at = 0; at < fresh.ports().size(); ++at)
        {
            const Index mine = patched.port(fresh.ports()[at].port);
            if (mine == none)
                return std::format("top port {} is missing", at);
            const FlatConnectivity::Port &a = patched.ports()[mine], &b = fresh.ports()[at];
            if (a.direction != b.direction || a.use != b.use)
                return std::format("top port {} has another direction or use", at);
            if (occurrence(patched, a.net) != occurrence(fresh, b.net))
                return std::format("top port {} is on another net", at);
        }
        for (Index at = 0; at < fresh.nets().size(); ++at)
        {
            const Index mine = patched.net(fresh.net_occurrence(at));
            if (mine == none || patched.nets()[mine].removed)
                return std::format("net {} is missing", at);
            if (patched.net_occurrence(mine) != fresh.net_occurrence(at))
                return std::format("net {} has another canonical segment", at);
            if (patched.nets()[mine].supply != fresh.nets()[at].supply)
                return std::format("net {} is {}a supply", at, fresh.nets()[at].supply ? "not " : "");
            const auto segments = [](const FlatConnectivity &flat, Index net)
            {
                std::vector<OccurrenceOf<NetId>> found;
                for (const FlatConnectivity::Segment &segment : flat.segments(net))
                    found.push_back(flat.segment_occurrence(segment));
                std::ranges::sort(found);
                return found;
            };
            if (segments(patched, mine) != segments(fresh, at))
                return std::format("net {} has other segments", at);
            if (patched.net_pins(mine).size() != fresh.net_pins(at).size())
                return std::format("net {} has {} leaf pins, not {}", at, patched.net_pins(mine).size(), fresh.net_pins(at).size());
            for (const Index pin : patched.net_pins(mine))
                if (patched.pins()[pin].net != mine || patched.pins()[pin].removed)
                    return std::format("net {} lists a pin that isn't on it", at);
        }
        return {};
    }
}
