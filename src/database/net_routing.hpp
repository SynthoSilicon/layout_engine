#pragma once

// How a net is to be routed: its NonDefaultRule and the nets shielding it.
// A Net holds both. A Route holds what a DEF says until `link` finds its
// Net, and keeps it when the Net can't hold it (a module instantiated twice
// has one Net but a Route per instance, and those may differ).

#include "database.hpp"
#include <cstdint>
#include <optional>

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

    /// @brief The width `rule` gives `layer`, if it gives one.
    inline std::optional<int64_t> rule_width(const Root &root, NonDefaultRuleId rule, const LayerData &layer)
    {
        if (root.get_non_default_rule(rule))
            for (const NonDefaultRuleLayerId id : root.get_non_default_rule_layers(rule))
                if (const NonDefaultRuleLayerData *data = root.get_non_default_rule_layer(id); data && data->layer_name == layer.name)
                    return data->width;
        return std::nullopt;
    }

    /// @brief Whether `wiring` (a Wire or a route's Shape) is tapered, so its
    /// net's rule doesn't apply. Naming a taper rule is enough; is_taper alone
    /// means the layer's own rules, and still says so if the rule is deleted.
    template <typename Wiring>
    bool is_tapered(const Wiring &wiring)
    {
        return wiring.is_taper || wiring.taper_rule.valid();
    }

    /// @brief The width wiring of `route_id` on `layer_id` has unless it
    /// says otherwise. `wiring` is a Wire, or anything with its is_special,
    /// is_taper and taper_rule. Special wiring has the layer's width, tapered
    /// wiring its taper_rule's and other wiring its net's rule's, each the
    /// layer's where the rule gives none.
    template <typename Wiring>
    int64_t default_routing_width(const Root &root, RouteId route_id, LayerId layer_id, const Wiring &wiring)
    {
        const LayerData *layer = root.get_layer(layer_id);
        if (!layer)
            return 0;
        if (!wiring.is_special)
        {
            NonDefaultRuleId rule;
            if (is_tapered(wiring))
                rule = wiring.taper_rule;
            else if (const RouteData *route = root.get_route(route_id))
                rule = routing_rule(root, *route);
            if (const std::optional<int64_t> width = rule_width(root, rule, *layer))
                return *width;
        }
        return layer->width.value_or(0);
    }

    /// @brief The names of the nets that shield `route`: its Net's if it has
    /// any, else its own.
    inline const CompactVector<std::string> &routing_shield_nets(const Root &root, const RouteData &route)
    {
        const NetData *net = root.get_net(route.net);
        return net && !net->shield_nets.empty() ? net->shield_nets : route.shielded_by;
    }
}
