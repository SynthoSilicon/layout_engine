#include "edit_ops.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <numeric>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace le::edit
{
    namespace
    {
        std::optional<std::string> check_same_length(std::string_view what, std::initializer_list<std::pair<std::string_view, size_t>> lists)
        {
            const auto &[first, size] = *lists.begin();
            for (const auto &[name, other] : lists)
                if (other != size)
                    return fmt::format("{}: {} has {} entries, {} has {}", what, first, size, name, other);
            return std::nullopt;
        }

        // A wire, or a via on one of its layers as a wire of no length.
        struct Piece
        {
            int64_t x1, y1, x2, y2; // x1 <= x2, y1 <= y2
            uint32_t owner;         // the wire, or the wire count plus the via
            bool horizontal() const { return y1 == y2; }
        };

        // Which wires and vias are joined, as a union-find.
        class Joined
        {
        public:
            explicit Joined(size_t count) : parent_(count) { std::iota(parent_.begin(), parent_.end(), 0u); }

            uint32_t root(uint32_t i)
            {
                while (parent_[i] != i)
                    i = parent_[i] = parent_[parent_[i]];
                return i;
            }
            void join(uint32_t a, uint32_t b) { parent_[root(a)] = root(b); }

        private:
            std::vector<uint32_t> parent_;
        };

        // Joins the pieces of one layer that touch.
        void join_touching(std::vector<Piece> pieces, Joined &joined)
        {
            const auto crossing = std::ranges::partition(pieces, &Piece::horizontal);
            const std::span<Piece> vertical(crossing.begin(), crossing.end());
            const std::span<Piece> horizontal(pieces.begin(), crossing.begin());

            // On one line: each touches the furthest reaching one before it, or none.
            std::ranges::sort(horizontal, {}, [](const Piece &p) { return std::tuple(p.y1, p.x1); });
            for (size_t i = 1, reach = 0; i < horizontal.size(); ++i)
            {
                if (horizontal[i].y1 == horizontal[reach].y1 && horizontal[i].x1 <= horizontal[reach].x2)
                    joined.join(horizontal[i].owner, horizontal[reach].owner);
                if (horizontal[i].y1 != horizontal[reach].y1 || horizontal[i].x2 > horizontal[reach].x2)
                    reach = i;
            }
            std::ranges::sort(vertical, {}, [](const Piece &p) { return std::tuple(p.x1, p.y1); });
            for (size_t i = 1, reach = 0; i < vertical.size(); ++i)
            {
                if (vertical[i].x1 == vertical[reach].x1 && vertical[i].y1 <= vertical[reach].y2)
                    joined.join(vertical[i].owner, vertical[reach].owner);
                if (vertical[i].x1 != vertical[reach].x1 || vertical[i].y2 > vertical[reach].y2)
                    reach = i;
            }
            // `horizontal` is in order of y, so only those a wire passes are looked at.
            for (const Piece &v : vertical)
                for (auto h = std::ranges::lower_bound(horizontal, v.y1, {}, &Piece::y1); h != horizontal.end() && h->y1 <= v.y2; ++h)
                    if (h->x1 <= v.x1 && v.x1 <= h->x2)
                        joined.join(v.owner, h->owner);
        }

        std::optional<std::string> check_layers(const Root &root, const GlobalRouteData &data)
        {
            if (data.layers.empty())
                return "it has no layers";
            const LayerData *first = root.get_layer(data.layers.front());
            if (!first)
                return "layers[0] isn't a layer";
            // A technology lists its layers from the lowest up.
            const auto &stack = root.get_technology_layers(first->technology);
            auto at = stack.begin();
            for (size_t i = 0; i < data.layers.size(); ++i)
            {
                const LayerData *layer = root.get_layer(data.layers[i]);
                if (!layer)
                    return fmt::format("layers[{}] isn't a layer", i);
                if (layer->type != "ROUTING")
                    return fmt::format("layer {} is a {} layer, not a routing layer", layer->name, layer->type);
                const auto found = std::find(at, stack.end(), data.layers[i]);
                if (found == stack.end())
                    return fmt::format("layer {} is out of order: layers go from the lowest up, each once", layer->name);
                at = std::next(found);
            }
            return std::nullopt;
        }
    }

    std::optional<std::string> check_global_route(const Root &root, const GlobalRouteData &data)
    {
        const size_t wires = data.wire_layer.size(), vias = data.via_x.size(), layers = data.layers.size();
        std::optional<std::string> error;
        if ((error = check_same_length("wires", {{"wire_layer", wires},
                                                 {"wire_x1", data.wire_x1.size()},
                                                 {"wire_y1", data.wire_y1.size()},
                                                 {"wire_x2", data.wire_x2.size()},
                                                 {"wire_y2", data.wire_y2.size()}})) ||
            (error = check_same_length("vias", {{"via_x", vias},
                                                {"via_y", data.via_y.size()},
                                                {"via_from", data.via_from.size()},
                                                {"via_to", data.via_to.size()}})))
            return error;
        if (!data.wire_width.empty() && data.wire_width.size() != wires)
            return fmt::format("wire_width needs one entry per wire ({}), or none; got {}", wires, data.wire_width.size());
        if (!data.via_cuts.empty() && data.via_cuts.size() != vias)
            return fmt::format("via_cuts needs one entry per via ({}), or none; got {}", vias, data.via_cuts.size());
        if (wires + vias == 0)
            return "it has no wires or vias";
        if ((error = check_layers(root, data)))
            return error;

        std::vector<std::vector<Piece>> pieces(layers);
        for (size_t i = 0; i < wires; ++i)
        {
            const int64_t x1 = data.wire_x1[i], y1 = data.wire_y1[i], x2 = data.wire_x2[i], y2 = data.wire_y2[i];
            if (data.wire_layer[i] >= layers)
                return fmt::format("wire_layer[{}] is {}, but there are {} layers", i, data.wire_layer[i], layers);
            if ((x1 == x2) == (y1 == y2))
                return fmt::format("wire {} from ({}, {}) to ({}, {}) {}", i, x1, y1, x2, y2, x1 == x2 ? "has no length" : "is neither horizontal nor vertical");
            if (!data.wire_width.empty() && data.wire_width[i] <= 0)
                return fmt::format("wire_width[{}] must be positive, got {}", i, data.wire_width[i]);
            pieces[data.wire_layer[i]].push_back({std::min(x1, x2), std::min(y1, y2), std::max(x1, x2), std::max(y1, y2), static_cast<uint32_t>(i)});
        }
        for (size_t i = 0; i < vias; ++i)
        {
            if (data.via_to[i] >= layers)
                return fmt::format("via_to[{}] is {}, but there are {} layers", i, data.via_to[i], layers);
            if (data.via_from[i] >= data.via_to[i])
                return fmt::format("via {} goes from layer {} to {}: via_from must be the lower one", i, data.via_from[i], data.via_to[i]);
            if (!data.via_cuts.empty() && data.via_cuts[i] == 0)
                return fmt::format("via_cuts[{}] is 0", i);
            for (size_t layer = data.via_from[i]; layer <= data.via_to[i]; ++layer)
                pieces[layer].push_back({data.via_x[i], data.via_y[i], data.via_x[i], data.via_y[i], static_cast<uint32_t>(wires + i)});
        }

        Joined joined(wires + vias);
        for (std::vector<Piece> &layer : pieces)
            join_touching(std::move(layer), joined);
        for (uint32_t i = 1; i < wires + vias; ++i)
            if (joined.root(i) != joined.root(0))
                return fmt::format("{} {} isn't connected to {} 0", i < wires ? "wire" : "via", i < wires ? i : i - wires, wires > 0 ? "wire" : "via");
        return std::nullopt;
    }
}
