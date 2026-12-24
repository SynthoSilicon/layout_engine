#pragma once

// How a net is to be routed: its NonDefaultRule and the nets shielding it.
// A Net holds both. A Route holds what a DEF says until `link` finds its
// Net, and keeps it when the Net can't hold it (a module instantiated twice
// has one Net but a Route per instance, and those may differ).

#include "database.hpp"

namespace le
{
    /// @brief The rule `route` is routed with: its Net's if it has one, else
    /// its own. Invalid when neither has one, or it was deleted.
    inline NonDefaultRuleId routing_rule(const Root &root, const RouteData &route)
    {
        if (const NetData *net = root.get_net(route.net); net && root.get_non_default_rule(net->non_default_rule))
            return net->non_default_rule;
        return root.get_non_default_rule(route.non_default_rule) ? route.non_default_rule : NonDefaultRuleId{};
    }

    /// @brief The names of the nets that shield `route`: its Net's if it has
    /// any, else its own.
    inline const CompactVector<std::string> &routing_shield_nets(const Root &root, const RouteData &route)
    {
        const NetData *net = root.get_net(route.net);
        return net && !net->shield_nets.empty() ? net->shield_nets : route.shielded_by;
    }
}
