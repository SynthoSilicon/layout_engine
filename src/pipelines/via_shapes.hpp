#pragma once
#include "../database/database.hpp"
#include "../database/wire_helpers.hpp"
#include "../geometry/geometry.hpp"
#include "view_style.hpp"
#include "render_shape.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace le
{
    /// @brief The default on_push for append_via_shapes: records nothing.
    struct NoViaPush
    {
        void operator()(ViewLayerId) const {}
    };

    namespace detail
    {
        /// @brief A via definition a placement resolves to: its LayoutVia
        /// (preferred) or Via. Explicit layers win over a ViaRuleReference
        /// (a real via has one or the other); with neither, `name` may be a
        /// VIARULE GENERATE rule.
        struct ResolvedVia
        {
            const std::vector<ViaLayerId> *layers = nullptr;
            const ViaRuleReferenceData *rule = nullptr;
        };

        inline ResolvedVia resolve_via(const Root &root, LayoutViaId layout_via_id, ViaId via_id)
        {
            auto rule_of = [&](ViaRuleReferenceId ref_id)
            { return ref_id.valid() ? root.get_via_rule_reference(ref_id) : nullptr; };
            if (root.get_layout_via(layout_via_id))
                return ResolvedVia{.layers = &root.get_layout_via_layers(layout_via_id), .rule = rule_of(root.get_layout_via_via_rule(layout_via_id))};
            if (root.get_via(via_id))
                return ResolvedVia{.layers = &root.get_via_layers(via_id), .rule = rule_of(root.get_via_via_rule(via_id))};
            return {};
        }

        inline ResolvedVia resolve_via_by_name(const Root &root, LayoutId layout_id, const std::string &via_name)
        {
            const LayoutViaId layout_via_id = layout_id.valid() ? root.get_layout_via_by_name(layout_id, via_name) : LayoutViaId{};
            return resolve_via(root, layout_via_id, layout_via_id.valid() ? ViaId{} : root.get_via_by_name(via_name));
        }

        /// @brief Expands one via placement at a time into
        /// `shapes_by_layer` - see append_via_shapes.
        template <typename OnPush>
        inline void append_one_via(const Root &root, ViewLayerPurpose purpose, const ViewLayerSet &view_layers,
                                   std::unordered_map<ViewLayerId, std::vector<RenderShape>> &shapes_by_layer, OnPush &on_push,
                                   ResolvedVia resolved, const std::string &via_name, Point placement, std::optional<Orientation> placement_orientation,
                                   std::optional<int64_t> placement_width)
        {
            // Shared core of tiers 2 and 3 - given an already-decided rows x
            // cols grid (however each tier arrived at it) plus cut/spacing/
            // enclosure/offset parameters, synthesizes the cut grid Shape plus
            // one bottom/top metal enclosure Shape each. `array_origin` is
            // tier 2's own ORIGIN (unset for tier 3 - GENERATE has no per-use
            // origin override concept); `bot_offset`/`top_offset` are tier 2's
            // own OFFSET (also unset for tier 3).
            auto synthesize_cut_array = [&](Point placement_origin, std::optional<Orientation> orientation,
                                             int rows, int cols, double cut_w, double cut_h, double space_x, double space_y,
                                             LayerId cut_layer_id,
                                             const std::string &bot_layer_name, std::optional<Point> bot_enclosure, std::optional<Point> bot_offset,
                                             const std::string &top_layer_name, std::optional<Point> top_enclosure, std::optional<Point> top_offset,
                                             std::optional<Point> array_origin)
            {
                const Geometry::InstanceTransform transform{
                    .linear = Geometry::orientation_linear(orientation.value_or(Orientation::N)),
                    .translation = placement_origin,
                };

                const double origin_x = array_origin ? static_cast<double>(array_origin->x) : 0.0;
                const double origin_y = array_origin ? static_cast<double>(array_origin->y) : 0.0;
                const double total_w = cols * cut_w + (cols - 1) * space_x;
                const double total_h = rows * cut_h + (rows - 1) * space_y;
                const double start_x = -total_w / 2.0 + origin_x;
                const double start_y = -total_h / 2.0 + origin_y;

                RenderShape cut_shape;
                cut_shape.rects.reserve(static_cast<size_t>(rows) * static_cast<size_t>(cols));
                for (int row = 0; row < rows; row++)
                {
                    for (int col = 0; col < cols; col++)
                    {
                        const double x0 = start_x + col * (cut_w + space_x);
                        const double y0 = start_y + row * (cut_h + space_y);
                        const Rect cut_rect{
                            .ll = Point{.x = static_cast<int64_t>(std::llround(x0)), .y = static_cast<int64_t>(std::llround(y0))},
                            .ur = Point{.x = static_cast<int64_t>(std::llround(x0 + cut_w)), .y = static_cast<int64_t>(std::llround(y0 + cut_h))},
                        };
                        cut_shape.rects.push_back(Geometry::transform_bbox(transform, cut_rect));
                    }
                }
                const ViewLayerId cut_view_layer = view_layers.find(cut_layer_id, purpose);
                shapes_by_layer[cut_view_layer].push_back(std::move(cut_shape));
                on_push(cut_view_layer);

                auto append_enclosure = [&](const std::string &layer_name, const std::optional<Point> &enclosure, const std::optional<Point> &layer_offset)
                {
                    if (!enclosure)
                        return;
                    const LayerId layer_id = root.get_layer_by_name(layer_name);
                    if (!layer_id.valid())
                        return;
                    const double offset_x = layer_offset ? static_cast<double>(layer_offset->x) : 0.0;
                    const double offset_y = layer_offset ? static_cast<double>(layer_offset->y) : 0.0;
                    const Rect enclosure_rect{
                        .ll = Point{
                            .x = static_cast<int64_t>(std::llround(start_x - static_cast<double>(enclosure->x) + offset_x)),
                            .y = static_cast<int64_t>(std::llround(start_y - static_cast<double>(enclosure->y) + offset_y))},
                        .ur = Point{
                            .x = static_cast<int64_t>(std::llround(start_x + total_w + static_cast<double>(enclosure->x) + offset_x)),
                            .y = static_cast<int64_t>(std::llround(start_y + total_h + static_cast<double>(enclosure->y) + offset_y))},
                    };
                    RenderShape metal_shape;
                    metal_shape.rects.push_back(Geometry::transform_bbox(transform, enclosure_rect));
                    const ViewLayerId metal_view_layer = view_layers.find(layer_id, purpose);
                    shapes_by_layer[metal_view_layer].push_back(std::move(metal_shape));
                    on_push(metal_view_layer);
                };
                append_enclosure(bot_layer_name, bot_enclosure, bot_offset);
                append_enclosure(top_layer_name, top_enclosure, top_offset);
            };

            // Tier 2 - see this file's own header comment. Takes the already-
            // resolved rule directly (append_one_via's own single
            // resolve_via_rule call, not a second lookup by name here).
            auto append_via_rule_array = [&](const ViaRuleReferenceData *rule, Point origin, std::optional<Orientation> orientation)
            {
                if (!rule || !rule->cut_size)
                    return;

                const int rows = rule->num_cut_rows.value_or(1);
                const int cols = rule->num_cut_cols.value_or(1);
                if (!Geometry::iterate_count_ok(rows, cols))
                    return;

                const LayerId cut_layer_id = root.get_layer_by_name(rule->cut_layer_name);
                if (!cut_layer_id.valid())
                    return;

                synthesize_cut_array(origin, orientation, rows, cols,
                                      static_cast<double>(rule->cut_size->x), static_cast<double>(rule->cut_size->y),
                                      rule->cut_spacing ? static_cast<double>(rule->cut_spacing->x) : 0.0,
                                      rule->cut_spacing ? static_cast<double>(rule->cut_spacing->y) : 0.0,
                                      cut_layer_id,
                                      rule->bot_layer_name, rule->bot_enclosure, rule->bot_offset,
                                      rule->top_layer_name, rule->top_enclosure, rule->top_offset,
                                      rule->origin);
            };

            // Tier 3 - see this file's own header comment for the fit
            // algorithm's known approximation (one scalar width, symmetric
            // both axes).
            auto append_generate_via_array = [&](const std::string &via_name, Point origin, std::optional<Orientation> orientation, std::optional<int64_t> width)
            {
                const ViaRuleId via_rule_id = root.get_via_rule_by_name(via_name);
                if (!via_rule_id.valid())
                    return;
                const ViaRuleData *rule = root.get_via_rule(via_rule_id);
                if (!rule || !rule->is_generate)
                    return;

                // Exactly 2 metal layers + 1 cut layer (the 3rd) for a
                // GENERATE rule - declaration order is bottom-then-top.
                const std::vector<ViaRuleLayerId> &layer_ids = root.get_via_rule_layers(via_rule_id);
                if (layer_ids.size() != 3)
                    return;
                const ViaRuleLayerData *bot_layer = root.get_via_rule_layer(layer_ids[0]);
                const ViaRuleLayerData *top_layer = root.get_via_rule_layer(layer_ids[1]);
                const ViaRuleLayerData *cut_layer = root.get_via_rule_layer(layer_ids[2]);
                if (!bot_layer || !top_layer || !cut_layer || !cut_layer->rect)
                    return;

                const LayerId cut_layer_id = root.get_layer_by_name(cut_layer->layer_name);
                if (!cut_layer_id.valid())
                    return;

                const double cut_w = static_cast<double>(cut_layer->rect->ur.x - cut_layer->rect->ll.x);
                const double cut_h = static_cast<double>(cut_layer->rect->ur.y - cut_layer->rect->ll.y);
                if (cut_w <= 0.0 || cut_h <= 0.0)
                    return;
                const double space_x = static_cast<double>(cut_layer->spacing_step_x.value_or(0));
                const double space_y = static_cast<double>(cut_layer->spacing_step_y.value_or(0));

                // Each metal layer's own margin requirement beyond the cut
                // array's own edge - ENCLOSURE overhang1/overhang2 if given
                // (direction-aware), else a single scalar OVERHANG applied to
                // both axes, else no margin at all.
                auto layer_margin = [](const ViaRuleLayerData *layer) -> std::pair<double, double>
                {
                    if (layer->enclosure_overhang1 && layer->enclosure_overhang2)
                        return {static_cast<double>(*layer->enclosure_overhang1), static_cast<double>(*layer->enclosure_overhang2)};
                    if (layer->overhang)
                        return {static_cast<double>(*layer->overhang), static_cast<double>(*layer->overhang)};
                    return {0.0, 0.0};
                };
                const auto [bot_margin_x, bot_margin_y] = layer_margin(bot_layer);
                const auto [top_margin_x, top_margin_y] = layer_margin(top_layer);
                // The cut array's own size determines BOTH layers' enclosing
                // rim at once, so it must satisfy whichever layer needs MORE
                // margin on a given axis, not either one alone.
                const double margin_x = std::max(bot_margin_x, top_margin_x);
                const double margin_y = std::max(bot_margin_y, top_margin_y);

                // No routing-width context available (a LEF PORT/OBS VIA, or a
                // DEF routed path segment with a genuinely zero/unset width) -
                // fall back to a single cut, the same "nothing to size an
                // array from" meaning tier 2 already uses for a
                // ViaRuleReference with no ROWCOL clause.
                const double available = width.value_or(0) > 0 ? static_cast<double>(*width) : 0.0;
                auto fit_count = [&](double cut_size, double spacing, double margin) -> int
                {
                    if (available <= 0.0)
                        return 1;
                    const double count = std::floor((available - 2.0 * margin + spacing) / (cut_size + spacing));
                    return static_cast<int>(std::clamp(count, 1.0, static_cast<double>(Geometry::kMaxIterateCount)));
                };
                const int cols = fit_count(cut_w, space_x, margin_x);
                // At most kMaxIterateCount cuts in all.
                const int rows = std::min<int>(fit_count(cut_h, space_y, margin_y), static_cast<int>(Geometry::kMaxIterateCount / cols));

                synthesize_cut_array(origin, orientation, rows, cols, cut_w, cut_h, space_x, space_y, cut_layer_id,
                                      bot_layer->layer_name, Point{.x = static_cast<int64_t>(std::llround(bot_margin_x)), .y = static_cast<int64_t>(std::llround(bot_margin_y))}, std::nullopt,
                                      top_layer->layer_name, Point{.x = static_cast<int64_t>(std::llround(top_margin_x)), .y = static_cast<int64_t>(std::llround(top_margin_y))}, std::nullopt,
                                      std::nullopt);
            };

            const Point origin = placement;
            const std::optional<Orientation> orientation = placement_orientation;
            static const std::vector<ViaLayerId> no_layers;
            const std::vector<ViaLayerId> &via_layer_ids = resolved.layers ? *resolved.layers : no_layers;
            if (via_layer_ids.empty())
            {
                if (resolved.rule)
                    append_via_rule_array(resolved.rule, origin, orientation);
                else
                    append_generate_via_array(via_name, origin, orientation, placement_width);
                return;
            }

            // ShapeVia.origin is already a direct placement point (unlike
            // Placement.location, which needs Geometry::instance_transform's
            // own bbox-corner derivation) - a via's own ViaLayer.rects/
            // .polygons are defined in the via's own local coordinate
            // space, so translation is just origin itself.
            const Geometry::InstanceTransform transform{
                .linear = Geometry::orientation_linear(orientation.value_or(Orientation::N)),
                .translation = origin,
            };

            for (ViaLayerId via_layer_id : via_layer_ids)
            {
                const ViaLayerData *via_layer = root.get_via_layer(via_layer_id);
                if (!via_layer)
                    continue;
                const LayerId layer_id = root.get_layer_by_name(via_layer->layer_name);
                if (!layer_id.valid())
                    continue;

                RenderShape layer_shape;
                layer_shape.rects.reserve(via_layer->rects.size());
                for (const Rect &rect : via_layer->rects)
                    layer_shape.rects.push_back(Geometry::transform_bbox(transform, rect));

                layer_shape.polygons.reserve(via_layer->polygons.size());
                for (const Polygon &polygon : via_layer->polygons)
                {
                    Polygon transformed;
                    transformed.points.reserve(polygon.points.size());
                    for (const Point &point : polygon.points)
                    {
                        const Point rotated = Geometry::apply_linear(transform.linear, point);
                        transformed.points.push_back(Point{.x = rotated.x + transform.translation.x, .y = rotated.y + transform.translation.y});
                    }
                    layer_shape.polygons.push_back(std::move(transformed));
                }

                const ViewLayerId resolved_view_layer = view_layers.find(layer_id, purpose);
                shapes_by_layer[resolved_view_layer].push_back(std::move(layer_shape));
                on_push(resolved_view_layer);
            }
        }
    }

    /// @brief Resolves `shape.vias`/`shape.via_iterates` (a LEF PIN/OBS
    /// VIA, or a DEF routed path's own VIA/VIA-array placement) into new
    /// sibling Shapes appended directly into `shapes_by_layer`, keyed by
    /// each resolved ViaLayer's own physical Layer (`purpose` - whatever
    /// the referencing Shape's own purpose was: TERMINAL/OBSTRUCTION/
    /// ROUTE/ROUTING_BLOCKAGE - resolved against that Layer). Three
    /// resolution tiers: explicit LAYER/RECT geometry; a
    /// ViaRuleReference-driven array; a bare VIARULE ... GENERATE name fit
    /// to the enclosing path's own current width. Approximations: PATTERN
    /// bitmaps are ignored, and tier 3 fits one scalar width
    /// symmetrically to both axes. Pushes a plain `RenderShape` straight
    /// into the caller's own ViewLayerShapes map
    /// (`shapes_by_layer[view_layer].push_back(...)`). A via's synthesized
    /// geometry has no independent selection identity - the Shape that
    /// referenced it (already pushed by the caller) is the selectable
    /// unit.
    ///
    /// via_name resolves against the Layout's own DEF VIAS (LayoutVia,
    /// tried first when layout_id is valid - a design-scoped definition
    /// can locally override a same-named library via) falling back to the
    /// Technology's own LEF VIA (Via) either way; pass LayoutId{} from the
    /// Abstract path (no Layout context there).
    ///
    /// Takes the raw `std::unordered_map<ViewLayerId, std::vector<RenderShape>>`
    /// rather than hierarchy_resolver_stage.hpp's own ViewLayerShapes
    /// alias for that exact type, to avoid this header depending on that
    /// one (which itself needs to call into this one) - a plain type
    /// alias costs nothing to bypass, unlike a real circular #include.
    /// `shape` (the referencing Shape - a full database Shape, not yet
    /// shrunk to RenderShape) is still read in full here (its own
    /// .vias/.via_iterates); every *synthesized* via/enclosure shape this
    /// function itself produces, though, only ever needs RenderShape's 4
    /// fields - see render_shape.hpp's own doc comment.
    ///
    /// `on_push(view_layer)` is called after each shape pushed - for a
    /// caller that records, per pushed shape, which Shape it came from
    /// (HierarchyResolverStage's chunk sources, used for click selection).
    template <typename OnPush = NoViaPush>
    inline void append_via_shapes(const Root &root, const ShapeData &shape, ViewLayerPurpose purpose, const ViewLayerSet &view_layers, LayoutId layout_id,
                                  std::unordered_map<ViewLayerId, std::vector<RenderShape>> &shapes_by_layer, OnPush &&on_push = {})
    {
        for (const ShapeVia &via : shape.vias)
            detail::append_one_via(root, purpose, view_layers, shapes_by_layer, on_push, detail::resolve_via_by_name(root, layout_id, via.via_name),
                                   via.via_name, via.origin, via.orientation, via.width);

        for (const ShapeViaIterate &via : shape.via_iterates)
        {
            if (!Geometry::iterate_count_ok(via.num_x, via.num_y))
                continue;
            const detail::ResolvedVia resolved = detail::resolve_via_by_name(root, layout_id, via.via_name);
            for (int ix = 0; ix < via.num_x; ix++)
                for (int iy = 0; iy < via.num_y; iy++)
                    detail::append_one_via(root, purpose, view_layers, shapes_by_layer, on_push, resolved, via.via_name,
                                           Point{.x = via.origin.x + ix * via.space_x, .y = via.origin.y + iy * via.space_y}, via.orientation, via.width);
        }
    }

    /// @brief append_via_shapes for a Wire's vias, which reference their
    /// definitions directly.
    template <typename OnPush = NoViaPush>
    inline void append_wire_via_shapes(const Root &root, const WireData &wire, ViewLayerPurpose purpose, const ViewLayerSet &view_layers,
                                       std::unordered_map<ViewLayerId, std::vector<RenderShape>> &shapes_by_layer, OnPush &&on_push = {})
    {
        const int64_t default_width = wire_default_width(root, wire);
        for (const WireVia &via : wire.vias)
        {
            const detail::ResolvedVia resolved = detail::resolve_via(root, via.layout_via, via.via);
            // Only a definition with neither layers nor rule needs its name (a GENERATE fit).
            const bool needs_name = !resolved.rule && (!resolved.layers || resolved.layers->empty());
            detail::append_one_via(root, purpose, view_layers, shapes_by_layer, on_push, resolved, needs_name ? wire_via_name(root, via) : std::string{},
                                   Point{.x = via.x, .y = via.y}, via.orientation, wire_width(wire, via.width_index, default_width));
        }
    }
}
