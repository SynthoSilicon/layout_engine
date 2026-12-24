#pragma once

// Cross-view physical<->logical linking - the physical half of the `link`
// step, run after
// SVReader::link_unresolved_instances has already resolved every
// Instance.reference_design it can. Header-only, like
// hierarchical_resolver.hpp (which this builds on) - avoids a whole new
// CMake compiled target for one relatively small feature, matching this
// project's own minimal-abstraction bias.

#include "database.hpp"
#include "hierarchical_resolver.hpp"

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace le
{
    struct PhysicalLinkResult
    {
        size_t placements_linked = 0;
        size_t placements_marked_physical_only = 0;
        size_t default_placements_created = 0;
        size_t routes_linked = 0;
        size_t physical_ports_linked = 0;
        size_t uses_filled = 0; ///< Net and Port uses set from the layout

        /// @brief WARNING:/ERROR: prefixed messages, same convention as
        /// LEFReader/DEFReader/SVReader's own messages(): a Placement
        /// with no matching Instance is a WARNING (still a legitimate
        /// physical-only cell); a Route with no resolvable Net is an
        /// ERROR; a PhysicalPort with no resolvable Net is a WARNING
        /// (boundary power/ground pins legitimately lack one far more
        /// often).
        std::vector<std::string> messages;
    };

    namespace physical_link_detail
    {
        inline void report_update_failure(PhysicalLinkResult &result, const char *kind, const std::string &name)
        {
            const std::string msg = fmt::format("link: {} '{}' could not be updated.", kind, name);
            spdlog::error("{}", msg);
            result.messages.push_back("ERROR: " + msg);
        }

        /// @brief Matches every un-linked Placement in `layout_id`
        /// against `top_schematic` by name.
        ///
        /// A Placement already successfully linked (`.instance.valid()`)
        /// is skipped - that resolution is permanent, matching
        /// link_unresolved_instances' own "already resolved, skip"
        /// convention. A Placement still marked `physical_only`, though,
        /// is always re-attempted, since `link` being re-runnable is how a
        /// fix made between calls (the missing Instance added) is picked
        /// up; an unresolved one is re-reported every run.
        inline void link_placements(Root &root, LayoutId layout_id, SchematicId top_schematic, PhysicalLinkResult &result)
        {
            for (const PlacementId placement_id : root.get_layout_placements(layout_id))
            {
                const PlacementData *placement = root.get_placement(placement_id);
                if (!placement)
                    continue;
                if (placement->instance.valid())
                    continue; // already linked - permanent, re-running `link` doesn't redo this

                const std::vector<std::string> segments = hierarchy::split_path(placement->name);
                const std::vector<InstanceId> matches = hierarchy::resolve_instances(root, top_schematic, segments);
                if (matches.size() == 1)
                {
                    // physical_only explicitly cleared (not left nullopt/
                    // unchanged) - a Placement resolving successfully on
                    // this call may have been marked physical_only=true
                    // by an earlier call that missed, and that stale
                    // marker must not survive a real resolution.
                    const std::string name = placement->name;
                    if (!root.update_placement(placement_id, layout_id, std::nullopt, std::optional<InstanceId>(matches[0]),
                                               std::nullopt, std::optional<bool>(false), std::nullopt, std::nullopt,
                                               std::nullopt, std::nullopt, std::nullopt))
                    {
                        report_update_failure(result, "Placement", name);
                        continue;
                    }
                    ++result.placements_linked;
                }
                else
                {
                    const std::string name = placement->name;
                    if (!root.update_placement(placement_id, layout_id, std::nullopt, std::nullopt, std::nullopt,
                                               std::optional<bool>(true), std::nullopt, std::nullopt, std::nullopt,
                                               std::nullopt, std::nullopt))
                    {
                        report_update_failure(result, "Placement", name);
                        continue;
                    }
                    ++result.placements_marked_physical_only;
                    const std::string msg = fmt::format(
                        "link: Placement '{}' has no matching Instance in the Schematic - marked physical_only.",
                        placement->name);
                    spdlog::warn("{}", msg);
                    result.messages.push_back("WARNING: " + msg);
                }
            }
        }

        /// @brief Recursively walks every Instance reachable from
        /// `schematic`, creating a default Placement for each path in
        /// `layout_id` that has none. `path_prefix` accumulates the
        /// escaped "/"-joined path a DEF Placement.name uses, so a later
        /// `link` re-run, or a DEF placing the same instance, lines up by
        /// name. Keyed by path, not Instance: a module instantiated twice
        /// has one Instance per child but a path (and Placement) per
        /// instantiation. `placed` holds the canonical_path of every
        /// Placement in the layout, so a DEF name spelled with escapes
        /// (`blk\[0\]`) counts as the instance's (`blk[0]`). `ancestors`
        /// holds the Schematics on the path down to `schematic`: an
        /// Instance reaching one of them again (a recursive hierarchy,
        /// from a crafted file or a raw edit) is reported and not
        /// descended into.
        inline void create_default_placements(Root &root, LayoutId layout_id, SchematicId schematic,
                                                const std::string &path_prefix, PhysicalLinkResult &result,
                                                std::unordered_set<std::string> &placed,
                                                std::unordered_set<SchematicId> &ancestors)
        {
            ancestors.insert(schematic);
            for (const InstanceId inst_id : root.get_schematic_instances(schematic))
            {
                const InstanceData *inst = root.get_instance(inst_id);
                if (!inst || !inst->reference_design.valid())
                    continue; // reference_design still unresolved - link_unresolved_instances hasn't placed it yet

                const std::string segment = hierarchy::escape_segment(inst->name);
                const std::string full_path = path_prefix.empty() ? segment : path_prefix + "/" + segment;

                if (placed.insert(full_path).second)
                {
                    root.create_placement(PlacementData{
                        .layout = layout_id,
                        .name = full_path,
                        .reference_design = inst->reference_design,
                        .instance = inst_id,
                        .placement_status = PlacementStatus::UNPLACED,
                        .location = Point{.x = 0, .y = 0},
                        .orientation = Orientation::N,
                    });
                    ++result.default_placements_created;
                }

                const SchematicId child = root.get_design_schematic(inst->reference_design);
                if (!child.valid())
                    continue;
                if (ancestors.contains(child))
                {
                    const std::string msg = fmt::format("link: Instance '{}' instantiates a design above it - the hierarchy is recursive, so "
                                                        "nothing below it is placed.", full_path);
                    spdlog::error("{}", msg);
                    result.messages.push_back("ERROR: " + msg);
                    continue;
                }
                create_default_placements(root, layout_id, child, full_path, result, placed, ancestors);
            }
            ancestors.erase(schematic);
        }

        /// @brief Matches every un-linked Route/PhysicalPort in
        /// `layout_id` against `top_schematic` by name.
        inline void link_routes_and_physical_ports(Root &root, LayoutId layout_id, SchematicId top_schematic,
                                                     PhysicalLinkResult &result)
        {
            for (const RouteId route_id : root.get_layout_routes(layout_id))
            {
                const RouteData *route = root.get_route(route_id);
                if (!route || route->net.valid())
                    continue;

                const std::vector<std::string> segments = hierarchy::split_path(route->name);
                const std::vector<NetId> matches = hierarchy::resolve_nets(root, top_schematic, segments);
                if (matches.size() == 1)
                {
                    if (!root.update_route(route_id, layout_id, std::optional<NetId>(matches[0]), std::nullopt,
                                           std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt))
                    {
                        report_update_failure(result, "Route", route->name);
                        continue;
                    }
                    ++result.routes_linked;
                }
                else
                {
                    const std::string msg = fmt::format("link: Route '{}' has no matching Net in the Schematic.", route->name);
                    spdlog::error("{}", msg);
                    result.messages.push_back("ERROR: " + msg);
                }
            }

            for (const PhysicalPortId port_id : root.get_layout_physical_ports(layout_id))
            {
                const PhysicalPortData *port = root.get_physical_port(port_id);
                if (!port || port->net.valid() || !port->net_name.has_value())
                    continue;

                const std::vector<std::string> segments = hierarchy::split_path(*port->net_name);
                const std::vector<NetId> matches = hierarchy::resolve_nets(root, top_schematic, segments);
                if (matches.size() == 1)
                {
                    if (!root.update_physical_port(port_id, layout_id, std::optional<NetId>(matches[0]), std::nullopt,
                                                   std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                                   std::nullopt))
                    {
                        report_update_failure(result, "PhysicalPort", port->name);
                        continue;
                    }
                    ++result.physical_ports_linked;
                }
                else
                {
                    const std::string msg = fmt::format(
                        "link: PhysicalPort '{}' net '{}' has no matching Net in the Schematic.", port->name,
                        *port->net_name);
                    spdlog::warn("{}", msg);
                    result.messages.push_back("WARNING: " + msg);
                }
            }
        }
    }

    namespace physical_link_detail
    {
        inline void fill_net_use(Root &root, NetId net_id, SignalUse use, PhysicalLinkResult &result)
        {
            NetData *net = root.get_net(net_id);
            if (!net || net->use)
                return;
            net->use = use;
            root.note_net_changed(net_id);
            ++result.uses_filled;
        }

        /// @brief Every Port of `schematic` with no use takes its Net's.
        inline void ports_take_net_use(Root &root, SchematicId schematic, PhysicalLinkResult &result)
        {
            for (const PortId port_id : root.get_schematic_ports(schematic))
            {
                PortData *port = root.get_port(port_id);
                const NetData *net = port ? root.get_net(port->net) : nullptr;
                if (!port || port->use || !net || !net->use)
                    continue;
                port->use = net->use;
                root.note_port_changed(port_id);
                ++result.uses_filled;
            }
        }

        /// @brief Gives each linked Net with no use its PhysicalPort's
        /// (DEF PINS USE), else its Route's (DEF NETS USE), and then each
        /// Port with none its Net's. A use already set is kept.
        inline void fill_uses(Root &root, LayoutId layout_id, PhysicalLinkResult &result)
        {
            std::unordered_set<SchematicId> schematics;
            for (const PhysicalPortId port_id : root.get_layout_physical_ports(layout_id))
                if (const PhysicalPortData *port = root.get_physical_port(port_id); port && port->use && port->net.valid())
                {
                    fill_net_use(root, port->net, *port->use, result);
                    if (const NetData *net = root.get_net(port->net))
                        schematics.insert(net->schematic);
                }
            for (const RouteId route_id : root.get_layout_routes(layout_id))
                if (const RouteData *route = root.get_route(route_id); route && route->use && route->net.valid())
                {
                    fill_net_use(root, route->net, *route->use, result);
                    if (const NetData *net = root.get_net(route->net))
                        schematics.insert(net->schematic);
                }
            for (const SchematicId schematic : schematics)
                ports_take_net_use(root, schematic, result);
        }
    }

    /// @brief The physical-side half of the `link` step: for every Layout,
    /// matches its Placements/Routes/PhysicalPorts against the sibling
    /// Schematic reached via `Layout.design -> Design.schematic`, using
    /// the shared hierarchical resolver (hierarchical_resolver.hpp) in
    /// exact-match mode (a real DEF-derived name never contains glob
    /// metacharacters, so this always takes the resolver's O(1)-per-
    /// segment fast path). MUST run after
    /// SVReader::link_unresolved_instances has already resolved
    /// Instance.reference_design to a fixed point - an Instance whose own
    /// reference_design is still unresolved can't be reached by the
    /// resolver's own descent. Re-runnable, same convention as
    /// link_unresolved_instances: a row that's genuinely, permanently
    /// resolved (Placement.instance/Route.net/PhysicalPort.net already
    /// valid) is never re-processed or re-mutated, and
    /// create_default_placements() never creates a second Placement at
    /// a path that already has one. A row still
    /// unresolved, though, is deliberately re-attempted (and, if still
    /// unresolved, re-reported) on every call - re-running `link` is how
    /// a user re-checks current state after fixing something, and an
    /// unresolved row is a real, still-current condition to keep
    /// surfacing until it's actually fixed, not a one-time notice to
    /// suppress after the first sighting.
    inline PhysicalLinkResult link_physical(Root &root)
    {
        PhysicalLinkResult result;
        root.for_each_layout_id(
            [&](LayoutId layout_id)
            {
                const LayoutData *layout = root.get_layout(layout_id);
                if (!layout)
                    return;
                const SchematicId top_schematic = root.get_design_schematic(layout->design);
                if (!top_schematic.valid())
                    return; // no Schematic for this Layout's own Design at all - nothing to link against

                physical_link_detail::link_placements(root, layout_id, top_schematic, result);
                std::unordered_set<std::string> placed;
                for (const PlacementId placement_id : root.get_layout_placements(layout_id))
                    if (const PlacementData *placement = root.get_placement(placement_id))
                        placed.insert(hierarchy::canonical_path(placement->name));
                std::unordered_set<SchematicId> ancestors;
                physical_link_detail::create_default_placements(root, layout_id, top_schematic, "", result, placed, ancestors);
                physical_link_detail::link_routes_and_physical_ports(root, layout_id, top_schematic, result);
                physical_link_detail::fill_uses(root, layout_id, result);
            });
        return result;
    }

    /// @brief What moving each linked Route's `Value` (its rule, or the
    /// nets shielding it) to its Net changes.
    template <typename Value>
    struct RoutingMovePlan
    {
        std::vector<std::pair<NetId, Value>> nets; ///< Nets that take a value
        std::vector<RouteId> routes;               ///< Routes whose Net now holds their value
        /// @brief WARNING:/ERROR: prefixed messages.
        std::vector<std::string> messages;
    };

    namespace physical_link_detail
    {
        /// @brief Plans moving linked Routes' values to their Nets. A Net
        /// takes a value only when every Route linked to it has that value;
        /// otherwise the Routes keep theirs, with a warning. A Net's own
        /// value is never replaced: a Route with a different one is an
        /// error. `of_net`/`of_route` give a value, Value{} for none, and
        /// `text` prints one; `what` and `flag` name it in messages.
        template <typename Value, typename OfNet, typename OfRoute, typename Text>
        RoutingMovePlan<Value> plan_routing_moves(const Root &root, const char *what, const char *flag, OfNet &&of_net, OfRoute &&of_route,
                                                  Text &&text)
        {
            struct Linked
            {
                std::vector<RouteId> with_value;
                size_t routes = 0;
            };
            const auto for_each_route = [&](auto &&visit)
            {
                root.for_each_layout_id([&](LayoutId layout)
                                        {
                    for (const RouteId id : root.get_layout_routes(layout))
                        if (const RouteData *route = root.get_route(id))
                            visit(id, *route); });
            };
            std::vector<NetId> order;
            std::unordered_map<NetId, Linked> by_net;
            for_each_route([&](RouteId id, const RouteData &route)
                           {
                if (of_route(route) == Value{} || !root.get_net(route.net))
                    return;
                const auto [it, added] = by_net.try_emplace(route.net);
                if (added)
                    order.push_back(route.net);
                it->second.with_value.push_back(id); });
            RoutingMovePlan<Value> plan;
            if (by_net.empty())
                return plan;
            for_each_route([&](RouteId, const RouteData &route)
                           {
                if (const auto it = by_net.find(route.net); it != by_net.end())
                    ++it->second.routes; });

            for (const NetId net_id : order)
            {
                const Linked &linked = by_net.at(net_id);
                const NetData &net = *root.get_net(net_id);
                if (const Value own = of_net(net); own != Value{})
                {
                    for (const RouteId id : linked.with_value)
                    {
                        const RouteData &route = *root.get_route(id);
                        if (const Value value = of_route(route); value == own)
                            plan.routes.push_back(id);
                        else
                            plan.messages.push_back(fmt::format("ERROR: link: Route '{}' has {} {} but its net '{}' has {}, which is used. "
                                                                "Change the net's with update_net, or clear the route's with update_route {} {{}}.",
                                                                route.name, what, text(value), net.name, text(own), flag));
                    }
                    continue;
                }
                const Value value = of_route(*root.get_route(linked.with_value.front()));
                bool agree = linked.with_value.size() == linked.routes;
                for (const RouteId id : linked.with_value)
                    agree = agree && of_route(*root.get_route(id)) == value;
                if (!agree)
                {
                    plan.messages.push_back(fmt::format("WARNING: link: the {} routes of net '{}' don't all have the same {}, so each keeps its "
                                                        "own and the net has none.",
                                                        linked.routes, net.name, what));
                    continue;
                }
                plan.nets.emplace_back(net_id, value);
                plan.routes.insert(plan.routes.end(), linked.with_value.begin(), linked.with_value.end());
            }
            return plan;
        }
    }

    /// @brief Plans moving DEF NETS NONDEFAULTRULE to the Nets.
    inline RoutingMovePlan<NonDefaultRuleId> plan_rule_moves(const Root &root)
    {
        // A deleted rule is no rule.
        const auto live = [&](NonDefaultRuleId id) { return root.get_non_default_rule(id) ? id : NonDefaultRuleId{}; };
        return physical_link_detail::plan_routing_moves<NonDefaultRuleId>(
            root, "non-default rule", "-non_default_rule", [&](const NetData &net) { return live(net.non_default_rule); },
            [&](const RouteData &route) { return live(route.non_default_rule); },
            [&](NonDefaultRuleId id) { return root.get_non_default_rule(id)->name; });
    }

    /// @brief Plans moving DEF NETS SHIELDNET to the Nets, in name order:
    /// the order the nets are listed in means nothing.
    inline RoutingMovePlan<std::vector<std::string>> plan_shield_moves(const Root &root)
    {
        const auto sorted = [](const CompactVector<std::string> &names)
        {
            std::vector<std::string> out(names.begin(), names.end());
            std::ranges::sort(out);
            return out;
        };
        return physical_link_detail::plan_routing_moves<std::vector<std::string>>(
            root, "shield nets", "-shielded_by", [&](const NetData &net) { return sorted(net.shield_nets); },
            [&](const RouteData &route) { return sorted(route.shielded_by); },
            [](const std::vector<std::string> &names) { return fmt::format("{}", fmt::join(names, " ")); });
    }
}
