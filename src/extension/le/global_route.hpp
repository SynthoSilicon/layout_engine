#pragma once
// Building a net's global route for the core GlobalRoute class
// (docs/GLOBAL_ROUTES.md): wires on routing layers and the vias that join
// them, in dbu.
//
//     le::ext::GlobalRouteBuilder route;
//     route.add_wire(m2, {1000, 1000}, {4000, 1000});
//     route.add_via(m2, m3, {4000, 1000});
//     route.add_wire(m3, {4000, 1000}, {4000, 9000});
//     const auto id = route.create(view, layout, net, "my_router");
//
// data(view.root(), ...) gives the GlobalRouteData instead, for
// create_global_route_batch.

#include "le/extension.hpp"
#include "edit_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace le::ext
{
    class GlobalRouteBuilder
    {
    public:
        /// @brief A straight wire's centre line. Without a width it has its
        /// layer's width in the net's non-default rule, else the layer's own;
        /// give every wire one, or none.
        void add_wire(LayerId layer, Point from, Point to, std::optional<int64_t> width = std::nullopt)
        {
            wires_.push_back({layer, from, to, width});
        }

        /// @brief A via, or a stack of them, from routing layer `lower` up to
        /// `upper`, with so many cuts on each cut layer.
        void add_via(LayerId lower, LayerId upper, Point at, unsigned int cuts = 1) { vias_.push_back({lower, upper, at, cuts}); }

        bool empty() const { return wires_.empty() && vias_.empty(); }

        /// @brief The route as a GlobalRouteData of `net` (in its occurrence)
        /// in `layout`, made by `source`; an error if it breaks
        /// docs/GLOBAL_ROUTES.md (le::edit::check_global_route). `root` is a
        /// view's (`view.root()`).
        std::expected<GlobalRouteData, std::string> data(const Root &root, LayoutId layout, OccurrenceOf<NetId> net, std::string source) const
        {
            GlobalRouteData data;
            data.layout = layout;
            data.net = std::move(net);
            data.source = std::move(source);
            const std::optional<std::string> unknown = list_layers(root, data.layers);
            if (unknown)
                return std::unexpected(*unknown);
            const auto index = [&](LayerId layer) { return static_cast<unsigned int>(std::ranges::find(data.layers, layer) - data.layers.begin()); };

            std::vector<unsigned int> layer, from, to, cuts;
            std::vector<int64_t> x1, y1, x2, y2, width, x, y;
            for (const Wire &wire : wires_)
            {
                layer.push_back(index(wire.layer));
                x1.push_back(wire.from.x);
                y1.push_back(wire.from.y);
                x2.push_back(wire.to.x);
                y2.push_back(wire.to.y);
                if (wire.width)
                    width.push_back(*wire.width);
            }
            if (!width.empty() && width.size() != wires_.size())
                return std::unexpected("give every wire a width, or none");
            bool several = false;
            for (const Via &via : vias_)
            {
                x.push_back(via.at.x);
                y.push_back(via.at.y);
                from.push_back(index(via.lower));
                to.push_back(index(via.upper));
                cuts.push_back(via.cuts);
                several |= via.cuts != 1;
            }
            data.wire_layer = SharedArray<unsigned int>(layer);
            data.wire_x1 = SharedArray<int64_t>(x1);
            data.wire_y1 = SharedArray<int64_t>(y1);
            data.wire_x2 = SharedArray<int64_t>(x2);
            data.wire_y2 = SharedArray<int64_t>(y2);
            data.wire_width = SharedArray<int64_t>(width);
            data.via_x = SharedArray<int64_t>(x);
            data.via_y = SharedArray<int64_t>(y);
            data.via_from = SharedArray<unsigned int>(from);
            data.via_to = SharedArray<unsigned int>(to);
            if (several)
                data.via_cuts = SharedArray<unsigned int>(cuts);
            if (std::optional<std::string> error = edit::check_global_route(root, data))
                return std::unexpected(*error);
            return data;
        }

        /// @brief data(), created as one undoable edit.
        std::expected<GlobalRouteId, std::string> create(WriteView &view, LayoutId layout, OccurrenceOf<NetId> net, std::string source) const
        {
            std::expected<GlobalRouteData, std::string> built = data(view.root(), layout, std::move(net), std::move(source));
            if (!built)
                return std::unexpected(built.error());
            return view.create_global_route(std::move(*built));
        }

    private:
        struct Wire
        {
            LayerId layer;
            Point from, to;
            std::optional<int64_t> width;
        };
        struct Via
        {
            LayerId lower, upper;
            Point at;
            unsigned int cuts;
        };

        // The layers used, from the lowest up; an error if one doesn't exist.
        std::optional<std::string> list_layers(const Root &root, std::vector<LayerId> &layers) const
        {
            std::vector<LayerId> used;
            const auto add = [&](LayerId layer) {
                if (std::ranges::find(used, layer) == used.end())
                    used.push_back(layer);
            };
            for (const Wire &wire : wires_)
                add(wire.layer);
            for (const Via &via : vias_)
            {
                add(via.lower);
                add(via.upper);
            }
            for (const LayerId layer : used)
                if (!root.get_layer(layer))
                    return "a wire or via is on a layer that doesn't exist";
            if (!used.empty())
                for (const LayerId layer : root.get_technology_layers(root.get_layer(used.front())->technology))
                    if (std::ranges::find(used, layer) != used.end())
                        layers.push_back(layer);
            if (layers.size() != used.size())
                return "its layers aren't all of one technology";
            return std::nullopt;
        }

        std::vector<Wire> wires_;
        std::vector<Via> vias_;
    };
}
