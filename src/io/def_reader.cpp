#include <fmt/format.h>
#include "def_reader.hpp"
#include "lefdef_lock.hpp"
#include "read_rollback.hpp"
#include "reader_messages.hpp"
#include "../database/library_helpers.hpp"
#include "../geometry/geometry.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <set>
#include <utility>

namespace
{
    using le::reader_messages::combine_via_mask;
    using le::reader_messages::log_error;
    using le::reader_messages::log_warning;

    // Rescales one raw DEF database-unit value from this file's own UNITS
    // scale onto the shared Technology's actual scale - see
    // DEFReader::unit_scale_'s own comment. A no-op multiply (unit_scale ==
    // 1.0) whenever they already agree, the overwhelmingly common case.
    int64_t scale_dbu(int64_t raw, double unit_scale)
    {
        return unit_scale == 1.0 ? raw : static_cast<int64_t>(std::llround(static_cast<double>(raw) * unit_scale));
    }

    // defiComponent has no single placementStatus-to-enum accessor of its
    // own - just the boolean is*() family (isUnplaced/isPlaced/isFixed/
    // isCover/isSoftfixed) - so this maps those the same way this project
    // prefers named/safe accessors over trusting a raw placementStatus()
    // int code directly (same reasoning as using orientStr() over a raw
    // orient() int elsewhere in this file).
    le::PlacementStatus placement_status_from_component(defiComponent *component)
    {
        if (component->isFixed())
            return le::PlacementStatus::FIXED;
        if (component->isCover())
            return le::PlacementStatus::COVER;
        if (component->isSoftfixed())
            return le::PlacementStatus::SOFTFIXED;
        if (component->isPlaced())
            return le::PlacementStatus::PLACED;
        return le::PlacementStatus::UNPLACED;
    }

    // A component's location and orientation, when it has a placement
    // (PLACED/FIXED/COVER/SOFTFIXED). isUnplaced() is true only for an
    // explicit UNPLACED keyword - a component with no placement statement
    // at all (bare `- name macro ;`, common before a placer has run) is
    // neither, and its empty placementOrientStr() would fail to parse.
    // Returns false (with an error logged) only for an unrecognized
    // orientation.
    bool component_placement(defiComponent *component, double unit_scale, std::optional<le::Point> &location,
                             std::optional<le::Orientation> &orientation)
    {
        if (!component->isPlaced() && !component->isFixed() && !component->isCover() && !component->isSoftfixed())
            return true;
        const std::optional<le::Orientation> parsed = le::orientation_from_string(component->placementOrientStr());
        if (!parsed)
        {
            log_error("COMPONENT {} has an unrecognized orientation '{}' - ignored.", component->id(), component->placementOrientStr());
            return false;
        }
        location = le::Point{.x = scale_dbu(component->placementX(), unit_scale), .y = scale_dbu(component->placementY(), unit_scale)};
        orientation = parsed;
        return true;
    }

    // The factor taking a DEF's UNITS DISTANCE MICRONS `def_units` onto
    // `technology_units` (see DEFReader::unit_scale_), warning when they
    // differ. 1.0 when either is unknown.
    double unit_scale_onto(double technology_units, double def_units)
    {
        if (technology_units == 0 || def_units == 0 || technology_units == def_units)
            return 1.0;
        // The Technology's scale (typically from an earlier LEF read) is
        // never overwritten by a later DEF's: every Shape already stored
        // assumes it. This DEF's values are rescaled onto it instead.
        const double scale = technology_units / def_units;
        if (def_units < technology_units)
        {
            // Values scale up exactly (or round to the nearest technology
            // grid position), but can't gain precision the file never had.
            log_warning("DEF UNITS DISTANCE MICRONS {} is coarser than the current technology units {} - scaling DEF geometry up by {:.4g}x, but it cannot carry more precision than its own original {} units/micron.", def_units, technology_units, scale, def_units);
        }
        else
        {
            log_warning("DEF UNITS DISTANCE MICRONS {} does not equal current technology units {} - scaling DEF geometry by {:.4g}x to match.", def_units, technology_units, scale);
        }
        return scale;
    }

    // Shared by defiPin and defiPinPort (5.7+ multi-port pins, each
    // independently placed via its own setPortPlacement - see
    // PhysicalPortSegment's own schema.py comment) - neither has
    // isSoftfixed() (DEF PIN/PORT placement doesn't support SOFTFIXED,
    // only COMPONENTS does), otherwise the same reasoning as
    // placement_status_from_component above.
    template <typename PinLike>
    le::PlacementStatus placement_status_from_pin_like(PinLike *pin)
    {
        if (pin->isFixed())
            return le::PlacementStatus::FIXED;
        if (pin->isCover())
            return le::PlacementStatus::COVER;
        if (pin->isPlaced())
            return le::PlacementStatus::PLACED;
        return le::PlacementStatus::UNPLACED;
    }

    // Fills location/orientation from a defiPin/defiPinPort's own
    // placement, if any (isPlaced()/isFixed()/isCover() - see
    // placement_status_from_pin_like's own comment on why not
    // isUnplaced()/hasPlacement(), which don't distinguish "no placement
    // statement at all" from "explicitly UNPLACED" the same safe way).
    // Returns false (with an error already logged) only if a real
    // placement was present but its orientation string didn't parse;
    // true otherwise, including "no placement at all" (location/
    // orientation simply left unset).
    template <typename PinLike>
    bool fill_pin_like_placement(PinLike *pin, const char *pin_name, double unit_scale, std::optional<le::Point> &location, std::optional<le::Orientation> &orientation)
    {
        if (!pin->isPlaced() && !pin->isFixed() && !pin->isCover())
            return true;
        location = le::Point{.x = scale_dbu(pin->placementX(), unit_scale), .y = scale_dbu(pin->placementY(), unit_scale)};
        const std::optional<le::Orientation> parsed = le::orientation_from_string(pin->orientStr());
        if (!parsed)
        {
            log_error("PIN {} has an unrecognized orientation '{}' - ignored.", pin_name, pin->orientStr());
            return false;
        }
        orientation = parsed;
        return true;
    }

    // The layer a PIN or SPECIALNETS "+ VIA" placement is stored on: the first
    // ROUTING layer of the via it names (a design via before a technology
    // one, or a VIARULE reference's bottom layer).
    std::optional<std::string> via_routing_layer(const le::Root &root, le::LayoutId layout_id, const std::string &via_name)
    {
        const le::WireViaTarget target = le::resolve_wire_via(root, layout_id, via_name);
        const std::vector<le::ViaLayerId> &layer_ids =
            target.layout_via.valid() ? root.get_layout_via_layers(target.layout_via) : root.get_via_layers(target.via);
        for (const le::ViaLayerId id : layer_ids)
            if (const le::ViaLayerData *via_layer = root.get_via_layer(id))
                if (const le::LayerData *layer = root.get_layer(root.get_layer_by_name(via_layer->layer_name)); layer && layer->type == "ROUTING")
                    return via_layer->layer_name;
        const le::ViaRuleReferenceId rule =
            target.layout_via.valid() ? root.get_layout_via_via_rule(target.layout_via) : root.get_via_via_rule(target.via);
        if (const le::ViaRuleReferenceData *reference = root.get_via_rule_reference(rule))
            return reference->bot_layer_name;
        return std::nullopt;
    }

    // Shared by defiPin and defiPinPort (5.7+ multi-port pins) - both
    // expose the identical numLayer()/layer()/bounds() and numPolygons()/
    // polygonName()/getPolygon() accessor shape (no common base class,
    // hence the template rather than a shared interface type), and DEF's
    // own PIN geometry model is simpler than LEF's: each layer-rect is
    // already its own indexed (layer, rect) pair, and each polygon already
    // carries its own layer name, rather than LEF's single interleaved
    // "LAYER, then geometry" stream - so this only needs to group by
    // matching layer_name into one Shape per distinct layer, not walk an
    // itemType() stream like LEFReader::shapes_from_parser does.
    template <typename PinLike>
    std::vector<le::ShapeData> shapes_from_pin_like(le::Root &root, le::LayoutId layout_id, PinLike *pin, double unit_scale)
    {
        std::vector<le::ShapeData> shapes;
        // Returns nullptr (logging once) for a layer name that doesn't
        // resolve to a Technology Layer - the geometry on it is dropped,
        // same "log and skip" convention every other unresolvable
        // reference in this reader follows.
        auto find_or_create = [&](const std::string &layer_name) -> le::ShapeData *
        {
            for (le::ShapeData &shape : shapes)
                if (root.get_layer(shape.layer) && root.get_layer(shape.layer)->name == layer_name)
                    return &shape;
            const le::LayerId layer_id = root.get_layer_by_name(layer_name);
            if (!layer_id.valid())
            {
                log_error("PIN geometry on unknown LAYER '{}' - ignored.", layer_name);
                return nullptr;
            }
            shapes.push_back(le::ShapeData{.layer = layer_id});
            return &shapes.back();
        };

        for (int i = 0; i < pin->numLayer(); i++)
        {
            int xl = 0, yl = 0, xh = 0, yh = 0;
            pin->bounds(i, &xl, &yl, &xh, &yh);
            if (le::ShapeData *shape = find_or_create(pin->layer(i)))
                shape->rects.push_back(le::Rect{.ll = {.x = scale_dbu(xl, unit_scale), .y = scale_dbu(yl, unit_scale)}, .ur = {.x = scale_dbu(xh, unit_scale), .y = scale_dbu(yh, unit_scale)}});
        }
        for (int i = 0; i < pin->numPolygons(); i++)
        {
            le::ShapeData *shape = find_or_create(pin->polygonName(i));
            if (!shape)
                continue;
            const defiPoints points = pin->getPolygon(i);
            le::Polygon polygon;
            polygon.points.reserve(static_cast<size_t>(points.numPoints));
            for (int j = 0; j < points.numPoints; j++)
                polygon.points.push_back(le::Point{.x = scale_dbu(points.x[j], unit_scale), .y = scale_dbu(points.y[j], unit_scale)});
            shape->polygons.push_back(std::move(polygon));
        }
        for (int i = 0; i < pin->numVias(); i++)
        {
            const std::string via_name = pin->viaName(i);
            const std::optional<std::string> layer_name = via_routing_layer(root, layout_id, via_name);
            if (!layer_name)
            {
                log_error("PIN VIA {} has no routing layer - ignored.", via_name);
                continue;
            }
            le::ShapeData *shape = find_or_create(*layer_name);
            if (!shape)
                continue;
            const int mask = combine_via_mask(pin->viaTopMask(i), pin->viaCutMask(i), pin->viaBottomMask(i));
            shape->vias.push_back(le::ShapeVia{.via_name = via_name,
                                               .origin = {.x = scale_dbu(pin->viaPtX(i), unit_scale), .y = scale_dbu(pin->viaPtY(i), unit_scale)},
                                               .mask = mask != 0 ? std::optional<int>(mask) : std::nullopt});
        }
        return shapes;
    }

    // What a net's wiring is beyond its geometry: its routing status,
    // SHAPE, shielded net (an index into the Route's shield_nets) and taper.
    struct RouteWiring
    {
        std::optional<le::RoutingStatus> routing_status;
        std::optional<le::RouteShape> route_shape;
        std::optional<unsigned char> shield_index;
        bool is_special = false;
        bool is_taper = false;
        le::NonDefaultRuleId taper_rule;

        bool operator==(const RouteWiring &) const = default;
    };

    // One routed layer of a net with one wiring: its Wire, and a Shape for
    // what a Wire can't hold (see WireBuilder).
    struct RoutedLayer
    {
        std::string name;
        RouteWiring wiring;
        int64_t default_width;
        le::WireBuilder wire;
        le::ShapeData fallback;
    };

    // The RoutedLayer for `layer_name` with `wiring`, created on first use.
    // Logs and returns nullptr for a layer name that isn't a Technology
    // Layer; geometry on it is then dropped.
    RoutedLayer *find_or_create_routed_layer(le::Root &root, le::RouteId route, std::deque<RoutedLayer> &layers, const std::string &layer_name,
                                             const RouteWiring &wiring)
    {
        for (RoutedLayer &layer : layers)
            if (layer.name == layer_name && layer.wiring == wiring)
                return &layer;
        const le::LayerId layer_id = root.get_layer_by_name(layer_name);
        if (!layer_id.valid())
        {
            log_error("Routed geometry on unknown LAYER '{}' - ignored.", layer_name);
            return nullptr;
        }
        le::ShapeData fallback{.layer = layer_id};
        fallback.routing_status = wiring.routing_status;
        fallback.route_shape = wiring.route_shape;
        fallback.shield_index = wiring.shield_index;
        fallback.is_special = wiring.is_special;
        fallback.is_taper = wiring.is_taper;
        fallback.taper_rule = wiring.taper_rule;
        const int64_t default_width = le::default_routing_width(root, route, layer_id, wiring);
        return &layers.emplace_back(RoutedLayer{.name = layer_name, .wiring = wiring, .default_width = default_width, .wire = le::WireBuilder(layer_id, default_width), .fallback = std::move(fallback)});
    }

    // A SHAPE keyword as a RouteShape; unset (logged) for an unknown one.
    std::optional<le::RouteShape> route_shape_from_def(const char *keyword)
    {
        if (!keyword || !*keyword)
            return std::nullopt;
        std::optional<le::RouteShape> shape = le::route_shape_from_string(keyword);
        if (!shape)
            log_error("Unknown SHAPE '{}' - ignored.", keyword);
        return shape;
    }

    // Walks one defiPath's ordered element stream (LAYER/WIDTH/SHAPE/
    // POINT/FLUSHPOINT/VIA/VIAROTATION/VIAMASK/VIADATA, ...) into `layers`,
    // one entry per layer name and wiring, shared by all of a net's wires
    // and paths (ROUTED, NEW, ...). `wiring` is the wire's status and
    // shield; a SHAPE sets the path's shape. VIAROTATION/VIAMASK/VIADATA
    // are separate stream elements after their VIA (defiPath's getters
    // read only at that element), so a via is pending until a different
    // element type arrives. `taper_rule_named` looks a TAPERRULE up. Not handled:
    // DEFIPATH_RECT (rare) and STYLE (no schema field) - skipped, not erroring.
    void append_routing_from_path(le::Root &root, le::RouteId route, le::LayoutId layout_id, std::unordered_map<std::string, le::WireViaTarget> &via_targets,
                                  std::deque<RoutedLayer> &layers, defiPath *path, RouteWiring wiring, double unit_scale,
                                  const std::function<le::NonDefaultRuleId(const char *)> &taper_rule_named)
    {
        std::string current_layer;
        RoutedLayer *current = nullptr;
        int64_t current_width = 0;
        std::vector<le::Point> current_points;
        le::Point last_point{};

        struct PendingVia
        {
            std::string via_name;
            le::Point origin;
            std::optional<le::Orientation> orientation;
            std::optional<int> mask;
            bool is_array = false;
            int num_x = 0, num_y = 0;
            int64_t space_x = 0, space_y = 0;
            // The path's width at the via, which sizes a VIARULE GENERATE
            // via's cut array (via_shapes.hpp).
            int64_t width = 0;
        };
        std::optional<PendingVia> pending_via;

        auto finalize_via = [&]()
        {
            if (pending_via && current)
            {
                if (pending_via->is_array)
                {
                    current->fallback.via_iterates.push_back(le::ShapeViaIterate{
                        .via_name = pending_via->via_name,
                        .origin = pending_via->origin,
                        .orientation = pending_via->orientation,
                        .num_x = pending_via->num_x,
                        .num_y = pending_via->num_y,
                        .space_x = pending_via->space_x,
                        .space_y = pending_via->space_y,
                        .mask = pending_via->mask,
                        .width = pending_via->width,
                    });
                }
                else
                {
                    auto target = via_targets.find(pending_via->via_name);
                    if (target == via_targets.end())
                        target = via_targets.emplace(pending_via->via_name, le::resolve_wire_via(root, layout_id, pending_via->via_name)).first;
                    if (!current->wire.add_via(target->second, pending_via->origin, pending_via->orientation.value_or(le::Orientation::N),
                                               pending_via->mask.value_or(0), pending_via->width))
                        current->fallback.vias.push_back(le::ShapeVia{
                            .via_name = pending_via->via_name,
                            .origin = pending_via->origin,
                            .orientation = pending_via->orientation,
                            .mask = pending_via->mask,
                            .width = pending_via->width,
                        });
                }
            }
            pending_via.reset();
        };

        auto flush_path = [&]()
        {
            if (current && current_points.size() >= 2)
            {
                le::Path routed{.width = current_width, .polygon = le::Polygon{.points = current_points}};
                if (!current->wire.add_path(routed))
                    current->fallback.paths.push_back(std::move(routed));
            }
            current_points.clear();
        };

        path->initTraverse();
        int type;
        while ((type = path->next()) != DEFIPATH_DONE)
        {
            if (type != DEFIPATH_VIAROTATION && type != DEFIPATH_VIAMASK && type != DEFIPATH_VIADATA)
                finalize_via();

            switch (type)
            {
            case DEFIPATH_LAYER:
                flush_path();
                current_layer = path->getLayer();
                wiring.is_taper = false; // a taper lasts until the next LAYER
                wiring.taper_rule = {};
                current = find_or_create_routed_layer(root, route, layers, current_layer, wiring);
                // Without a WIDTH, which regular wiring never has, wiring
                // has its default width until the next LAYER.
                current_width = current ? current->default_width : 0;
                break;
            case DEFIPATH_TAPER:
            case DEFIPATH_TAPERRULE:
                // Follows the LAYER, before any point. Special wiring has its
                // own WIDTH.
                if (wiring.is_special)
                    break;
                wiring.is_taper = true;
                if (type == DEFIPATH_TAPERRULE)
                    wiring.taper_rule = taper_rule_named(path->getTaperRule());
                current = find_or_create_routed_layer(root, route, layers, current_layer, wiring);
                current_width = current ? current->default_width : 0;
                break;
            case DEFIPATH_WIDTH:
                current_width = scale_dbu(path->getWidth(), unit_scale);
                break;
            case DEFIPATH_SHAPE:
                // Precedes the path's points, so nothing is pending on the
                // previous wiring.
                flush_path();
                wiring.route_shape = route_shape_from_def(path->getShape());
                if (!current_layer.empty())
                    current = find_or_create_routed_layer(root, route, layers, current_layer, wiring);
                break;
            case DEFIPATH_POINT:
            {
                int x = 0, y = 0;
                path->getPoint(&x, &y);
                last_point = le::Point{.x = scale_dbu(x, unit_scale), .y = scale_dbu(y, unit_scale)};
                current_points.push_back(last_point);
                break;
            }
            case DEFIPATH_FLUSHPOINT:
            {
                int x = 0, y = 0, ext = 0;
                path->getFlushPoint(&x, &y, &ext);
                last_point = le::Point{.x = scale_dbu(x, unit_scale), .y = scale_dbu(y, unit_scale)};
                current_points.push_back(last_point);
                break;
            }
            case DEFIPATH_VIA:
                pending_via = PendingVia{.via_name = path->getVia(), .origin = last_point, .width = current_width};
                break;
            case DEFIPATH_VIAROTATION:
                if (pending_via)
                    pending_via->orientation = le::orientation_from_string(path->getViaRotationStr());
                break;
            case DEFIPATH_VIAMASK:
                if (pending_via)
                {
                    const int mask = combine_via_mask(path->getViaTopMask(), path->getViaCutMask(), path->getViaBottomMask());
                    if (mask != 0)
                        pending_via->mask = mask;
                }
                break;
            case DEFIPATH_VIADATA:
                if (pending_via)
                {
                    int num_x = 0, num_y = 0, space_x = 0, space_y = 0;
                    path->getViaData(&num_x, &num_y, &space_x, &space_y);
                    pending_via->is_array = true;
                    pending_via->num_x = num_x;
                    pending_via->num_y = num_y;
                    pending_via->space_x = scale_dbu(space_x, unit_scale);
                    pending_via->space_y = scale_dbu(space_y, unit_scale);
                }
                break;
            default:
                break;
            }
        }
        flush_path();
        finalize_via();
    }
}

namespace le
{
    void DEFReader::defrLogFn(const char *msg)
    {
        le::reader_messages::stage_parser_message(msg);
    }

    Polygon DEFReader::polygon_from_die_area(defiBox *box, double unit_scale)
    {
        const defiPoints points = box->getPoint();
        if (points.numPoints >= 3)
        {
            Polygon polygon;
            polygon.points.reserve(static_cast<size_t>(points.numPoints));
            for (int i = 0; i < points.numPoints; i++)
                polygon.points.push_back(Point{.x = scale_dbu(points.x[i], unit_scale), .y = scale_dbu(points.y[i], unit_scale)});
            return polygon;
        }
        // Plain 2-corner shorthand (no explicit point list) - same
        // rect-to-polygon fallback LEFReader::post_process uses for its
        // own SIZE/ORIGIN fallback boundary.
        const Rect bbox{.ll = {.x = scale_dbu(box->xl(), unit_scale), .y = scale_dbu(box->yl(), unit_scale)}, .ur = {.x = scale_dbu(box->xh(), unit_scale), .y = scale_dbu(box->yh(), unit_scale)}};
        return Geometry::rect_to_polygon(bbox);
    }

    int DEFReader::defrDesignCbkFn(defrCallbackType_e /*typ*/, const char *name, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);

        // The named library, created if needed; the design that gets this
        // Layout - see get_or_create_design.
        reader->library_id_ = get_or_create_library(*reader->root_, reader->library_name_);
        reader->design_id_ = get_or_create_design(*reader->root_, reader->library_id_, name, DesignView::Layout, "read_def");

        // Each view can only be read once per design - a real error that
        // aborts the read.
        if (reader->root_->get_design_layout(reader->design_id_).valid())
        {
            log_error("read_def: design {} already has a Layout view - each view can only be read once per design.", name);
            return 1;
        }
        reader->layout_id_ = reader->root_->create_layout(LayoutData{.design = reader->design_id_});
        return 0;
    }

    int DEFReader::defrVersionCbkFn(defrCallbackType_e /*typ*/, double /*version*/, void * /*user_data*/)
    {
        // No minimum DEF version is enforced: unlike LEF's >= 5.4, no DEF
        // version is known to make the vendored parser drop statements.
        return 0;
    }

    int DEFReader::defrUnitsCbkFn(defrCallbackType_e /*typ*/, double units, void *user_data)
    {
        // Every DEF length is in the file's own database units, so only a
        // difference from the Technology's units needs scaling.
        auto reader = static_cast<DEFReader *>(user_data);
        TechnologyData *technology = reader->root_->get_technology(reader->technology_id_);
        if (!technology)
            return 0;
        if (technology->database_units_microns == 0)
            technology->database_units_microns = units;
        reader->unit_scale_ = unit_scale_onto(technology->database_units_microns, units);
        return 0;
    }

    int DEFReader::defrDieAreaCbkFn(defrCallbackType_e /*typ*/, defiBox *box, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("DIEAREA statement seen before DESIGN - ignored.");
            return 0;
        }
        if (reader->root_->get_layout_diearea(reader->layout_id_).valid())
        {
            log_error("DIEAREA already exists - ignored.");
            return 0;
        }
        reader->root_->create_shape(ShapeData{
            .owner = le::ShapeOwner::layout(reader->layout_id_),
            .purpose = ShapePurpose::BOUNDARY,
            .polygons = {polygon_from_die_area(box, reader->unit_scale_)},
        });
        return 0;
    }

    int DEFReader::defrRowCbkFn(defrCallbackType_e /*typ*/, defiRow *row, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("ROW {} statement seen before DESIGN - ignored.", row->name());
            return 0;
        }
        if (reader->root_->get_row_by_name(reader->layout_id_, row->name()).valid())
        {
            log_error("ROW {} already exists - ignored.", row->name());
            return 0;
        }

        const std::optional<Orientation> orientation = orientation_from_string(row->orientStr());
        if (!orientation)
        {
            log_error("ROW {} has an unrecognized orientation '{}' - ignored.", row->name(), row->orientStr());
            return 0;
        }

        RowData data{
            .layout = reader->layout_id_,
            .name = row->name(),
            .site_name = row->macro(),
            .origin = Point{.x = scale_dbu(row->x(), reader->unit_scale_), .y = scale_dbu(row->y(), reader->unit_scale_)},
            .orientation = *orientation,
        };
        if (row->hasDo())
        {
            data.num_x = static_cast<int>(row->xNum());
            data.num_y = static_cast<int>(row->yNum());
        }
        if (row->hasDoStep())
        {
            data.step_x = scale_dbu(row->xStep(), reader->unit_scale_);
            data.step_y = scale_dbu(row->yStep(), reader->unit_scale_);
        }
        reader->root_->create_row(std::move(data));
        return 0;
    }

    int DEFReader::defrTrackCbkFn(defrCallbackType_e /*typ*/, defiTrack *track, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("TRACKS statement seen before DESIGN - ignored.");
            return 0;
        }

        TrackData data{
            .layout = reader->layout_id_,
            .is_x = std::strcmp(track->macro(), "X") == 0,
            .start = scale_dbu(track->x(), reader->unit_scale_),
            .count = static_cast<int>(track->xNum()),
            .step = scale_dbu(track->xStep(), reader->unit_scale_),
            .same_mask = static_cast<bool>(track->sameMask()),
        };
        data.layer_names.reserve(static_cast<size_t>(track->numLayers()));
        for (int i = 0; i < track->numLayers(); i++)
            data.layer_names.push_back(track->layer(i));
        if (const int mask = track->firstTrackMask(); mask != 0)
            data.mask = mask;
        reader->root_->create_track(std::move(data));
        return 0;
    }

    int DEFReader::defrGcellGridCbkFn(defrCallbackType_e /*typ*/, defiGcellGrid *grid, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("GCELLGRID statement seen before DESIGN - ignored.");
            return 0;
        }

        reader->root_->create_g_cell_grid(GCellGridData{
            .layout = reader->layout_id_,
            .is_x = std::strcmp(grid->macro(), "X") == 0,
            .start = scale_dbu(grid->x(), reader->unit_scale_),
            .count = grid->xNum(),
            .step = scale_dbu(grid->xStep(), reader->unit_scale_),
        });
        return 0;
    }

    int DEFReader::defrComponentCbkFn(defrCallbackType_e /*typ*/, defiComponent *component, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("COMPONENT {} statement seen before DESIGN - ignored.", component->id());
            return 0;
        }
        if (reader->root_->get_placement_by_name(reader->layout_id_, component->id()).valid())
        {
            log_error("COMPONENT {} already exists - ignored.", component->id());
            return 0;
        }

        // defiComponent's own naming is confusing: id() is the instance
        // name, name() is the referenced macro name (set together by
        // IdAndName() from the base "- compId macroName" grammar - def.y's
        // comp_id_and_name rule) - macroName() is a separate, unrelated
        // field only ever populated by a "+ GENERATE genName [pattern]"
        // attribute (setGenerate()), never by the base parse: in
        // complete.5.8.def macroName() is empty for every component,
        // GENERATE or not.
        //
        // reference_design must resolve to an already-read Design (e.g.
        // its LEF read earlier into this same Root) - there's no fallback "store
        // the name, resolve later" path, so the real Technology/Library
        // LEF(s) must be read before the DEF that references them (the
        // normal real-world flow anyway - a router/placer always has the
        // cell library loaded first).
        std::vector<DesignId> candidates;
        const DesignId reference_design = find_design_by_name(*reader->root_, component->name(), reader->library_id_, &candidates);
        if (!reference_design.valid())
        {
            if (candidates.empty())
                log_error("COMPONENT {} references unknown macro/design '{}' - ignored.", component->id(), component->name());
            else
                log_error("COMPONENT {} references macro/design '{}', which libraries {} all have - ignored.", component->id(),
                          component->name(), library_names_of(*reader->root_, candidates));
            return 0;
        }

        PlacementData data{
            .layout = reader->layout_id_,
            .name = component->id(),
            .reference_design = reference_design,
            .placement_status = placement_status_from_component(component),
        };
        if (!component_placement(component, reader->unit_scale_, data.location, data.orientation))
            return 0;
        if (component->hasWeight())
            data.weight = static_cast<double>(component->weight());
        if (component->hasSource())
            data.source = component->source();

        reader->root_->create_placement(std::move(data));
        return 0;
    }

    int DEFReader::defrPinCbkFn(defrCallbackType_e /*typ*/, defiPin *pin, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("PIN {} statement seen before DESIGN - ignored.", pin->pinName());
            return 0;
        }
        if (reader->root_->get_physical_port_by_name(reader->layout_id_, pin->pinName()).valid())
        {
            log_error("PIN {} already exists - ignored.", pin->pinName());
            return 0;
        }

        PhysicalPortData data{
            .layout = reader->layout_id_,
            .name = pin->pinName(),
        };
        if (pin->netName() && pin->netName()[0])
            data.net_name = pin->netName();
        if (pin->hasDirection())
        {
            const std::optional<SignalDirection> direction = signal_direction_from_string(pin->direction());
            if (!direction)
            {
                log_error("PIN {} has an unrecognized direction '{}' - ignored.", pin->pinName(), pin->direction());
                return 0;
            }
            data.direction = *direction;
        }
        if (pin->hasUse())
        {
            data.use = signal_use_from_string(pin->use());
            if (!data.use)
                log_warning("PIN {} has an unrecognized USE '{}' - ignored.", pin->pinName(), pin->use());
        }
        data.placement_status = placement_status_from_pin_like(pin);
        if (!fill_pin_like_placement(pin, pin->pinName(), reader->unit_scale_, data.location, data.orientation))
            return 0;

        const PhysicalPortId physical_port_id = reader->root_->create_physical_port(std::move(data));

        // 5.7+ multi-port pins (hasPort()) each get their own
        // PhysicalPortSegment, with its own independent placement (see
        // PhysicalPortSegment's own schema.py comment - each PORT's
        // LAYER/POLYGON coordinates are relative to that PORT's own
        // placement, not the parent PhysicalPort's); a pre-5.7 simple pin
        // has no PORT wrapper in the DEF syntax at all, so gets exactly
        // one synthetic segment (placement left unset - it lives on the
        // parent PhysicalPort instead) to hold its directly-attached
        // geometry - same reasoning as TerminalPort always existing under
        // a LEF Terminal, just without a syntactic counterpart to require
        // it here.
        if (pin->hasPort())
        {
            for (int i = 0; i < pin->numPorts(); i++)
            {
                defiPinPort *port = pin->pinPort(i);
                PhysicalPortSegmentData segment_data{.physical_port = physical_port_id};
                segment_data.placement_status = placement_status_from_pin_like(port);
                if (!fill_pin_like_placement(port, pin->pinName(), reader->unit_scale_, segment_data.location, segment_data.orientation))
                    return 0;
                // DEF gives a PORT's geometry relative to its own placement;
                // stored in design coordinates, so everything that draws,
                // hit-tests, selects or moves it
                // needs no pin transform - DEFWriter converts back.
                const Geometry::InstanceTransform to_design = Geometry::pin_transform(segment_data.location, segment_data.orientation);
                const PhysicalPortSegmentId segment_id = reader->root_->create_physical_port_segment(std::move(segment_data));
                for (ShapeData &shape : shapes_from_pin_like(*reader->root_, reader->layout_id_, port, reader->unit_scale_))
                {
                    shape = Geometry::transform_geometry_and_vias(shape, to_design);
                    shape.owner = le::ShapeOwner::physical_port_segment(segment_id);
                    reader->root_->create_shape(std::move(shape));
                }
            }
        }
        else
        {
            // Same design-coordinate storage as the PORT case above, through
            // the pin's own placement.
            const PhysicalPortData *port = reader->root_->get_physical_port(physical_port_id);
            const Geometry::InstanceTransform to_design = Geometry::pin_transform(port->location, port->orientation);
            const PhysicalPortSegmentId segment_id = reader->root_->create_physical_port_segment(PhysicalPortSegmentData{.physical_port = physical_port_id});
            for (ShapeData &shape : shapes_from_pin_like(*reader->root_, reader->layout_id_, pin, reader->unit_scale_))
            {
                shape = Geometry::transform_geometry_and_vias(shape, to_design);
                shape.owner = le::ShapeOwner::physical_port_segment(segment_id);
                reader->root_->create_shape(std::move(shape));
            }
        }
        return 0;
    }

    int DEFReader::defrBlockageCbkFn(defrCallbackType_e /*typ*/, defiBlockage *blockage, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("BLOCKAGES statement seen before DESIGN - ignored.");
            return 0;
        }

        BlockageData data{
            .layout = reader->layout_id_,
            .kind = blockage->hasLayer() ? BlockageKind::ROUTING : BlockageKind::PLACEMENT,
        };
        if (blockage->hasLayer())
            data.layer_name = blockage->layerName();
        if (blockage->hasComponent())
        {
            // layerComponentName()/placementComponentName() are the same
            // underlying field regardless of blockage kind (confirmed
            // against defiBlockage.cpp: both grammar rules - LAYER's own
            // "+ COMPONENT" and PLACEMENT's own - call the same
            // setComponent()). Placement.name is unique_per_parent, so
            // this is the per-Layout index lookup, not a scan.
            data.placement = reader->root_->get_placement_by_name(reader->layout_id_, blockage->layerComponentName());
        }
        if (blockage->hasSpacing())
            data.spacing = scale_dbu(blockage->minSpacing(), reader->unit_scale_);
        if (blockage->hasDesignRuleWidth())
            data.design_rule_width = scale_dbu(blockage->designRuleWidth(), reader->unit_scale_);
        data.is_soft = static_cast<bool>(blockage->hasSoft());
        if (blockage->hasPartial())
            data.placement_max_density = blockage->placementMaxDensity();

        const BlockageId blockage_id = reader->root_->create_blockage(std::move(data));

        if (blockage->numRectangles() > 0 || blockage->numPolygons() > 0)
        {
            // A Blockage is scoped to at most one layer (or none, for a
            // PLACEMENT blockage), unlike a PIN's own per-rect layer
            // array - so unlike shapes_from_pin_like, this needs only one
            // Shape, not one grouped per distinct layer name. A ROUTING
            // blockage's own Shape gets .layer, same as any other real
            // geometry (it really is scoped to a physical routing layer) -
            // an unresolvable layer name drops its geometry entirely
            // (log and skip, same convention as every other unresolvable
            // reference in this reader). A PLACEMENT blockage's own
            // region isn't tied to any routing layer at all (DEF's own
            // PLACEMENT blockage syntax has no LAYER clause), so it gets
            // .purpose = PLACEMENT_BLOCKAGE instead.
            ShapeData shape{.owner = le::ShapeOwner::blockage(blockage_id)};
            if (blockage->hasLayer())
            {
                shape.layer = reader->root_->get_layer_by_name(blockage->layerName());
                if (!shape.layer.valid())
                {
                    log_error("BLOCKAGES geometry on unknown LAYER '{}' - ignored.", blockage->layerName());
                    return 0;
                }
            }
            else
            {
                shape.purpose = ShapePurpose::PLACEMENT_BLOCKAGE;
            }
            for (int i = 0; i < blockage->numRectangles(); i++)
                shape.rects.push_back(Rect{.ll = {.x = scale_dbu(blockage->xl(i), reader->unit_scale_), .y = scale_dbu(blockage->yl(i), reader->unit_scale_)}, .ur = {.x = scale_dbu(blockage->xh(i), reader->unit_scale_), .y = scale_dbu(blockage->yh(i), reader->unit_scale_)}});
            for (int i = 0; i < blockage->numPolygons(); i++)
            {
                const defiPoints points = blockage->getPolygon(i);
                Polygon polygon;
                polygon.points.reserve(static_cast<size_t>(points.numPoints));
                for (int j = 0; j < points.numPoints; j++)
                    polygon.points.push_back(Point{.x = scale_dbu(points.x[j], reader->unit_scale_), .y = scale_dbu(points.y[j], reader->unit_scale_)});
                shape.polygons.push_back(std::move(polygon));
            }
            reader->root_->create_shape(std::move(shape));
        }
        return 0;
    }

    int DEFReader::defrViaCbkFn(defrCallbackType_e /*typ*/, defiVia *via, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("VIA {} statement seen before DESIGN - ignored.", via->name());
            return 0;
        }
        if (reader->root_->get_layout_via_by_name(reader->layout_id_, via->name()).valid())
        {
            log_error("VIA {} already exists - ignored.", via->name());
            return 0;
        }

        const LayoutViaId layout_via_id = reader->root_->create_layout_via(LayoutViaData{
            .layout = reader->layout_id_,
            .name = via->name(),
        });

        // Group rects/polygons by layer name, same idiom as
        // shapes_from_pin_like - a DEF-level VIA's own per-layer geometry
        // is otherwise structurally identical to a LEF VIA's (ViaLayer
        // already models both, see its own schema.py comment).
        std::vector<ViaLayerData> via_layers;
        auto find_or_create = [&](const std::string &layer_name) -> ViaLayerData &
        {
            for (ViaLayerData &via_layer : via_layers)
                if (via_layer.layer_name == layer_name)
                    return via_layer;
            via_layers.push_back(ViaLayerData{.layout_via = layout_via_id, .layer_name = layer_name});
            return via_layers.back();
        };

        for (int i = 0; i < via->numLayers(); i++)
        {
            char *layer_name = nullptr;
            int xl = 0, yl = 0, xh = 0, yh = 0;
            via->layer(i, &layer_name, &xl, &yl, &xh, &yh);
            find_or_create(layer_name).rects.push_back(Rect{.ll = {.x = scale_dbu(xl, reader->unit_scale_), .y = scale_dbu(yl, reader->unit_scale_)}, .ur = {.x = scale_dbu(xh, reader->unit_scale_), .y = scale_dbu(yh, reader->unit_scale_)}});
        }
        for (int i = 0; i < via->numPolygons(); i++)
        {
            const defiPoints points = via->getPolygon(i);
            Polygon polygon;
            polygon.points.reserve(static_cast<size_t>(points.numPoints));
            for (int j = 0; j < points.numPoints; j++)
                polygon.points.push_back(Point{.x = scale_dbu(points.x[j], reader->unit_scale_), .y = scale_dbu(points.y[j], reader->unit_scale_)});
            find_or_create(via->polygonName(i)).polygons.push_back(std::move(polygon));
        }
        for (ViaLayerData &via_layer : via_layers)
            reader->root_->create_via_layer(std::move(via_layer));

        if (via->hasViaRule())
        {
            char *via_rule_name = nullptr;
            char *bot_layer = nullptr;
            char *cut_layer = nullptr;
            char *top_layer = nullptr;
            int x_size = 0, y_size = 0, x_cut_spacing = 0, y_cut_spacing = 0;
            int x_bot_enc = 0, y_bot_enc = 0, x_top_enc = 0, y_top_enc = 0;
            via->viaRule(&via_rule_name, &x_size, &y_size, &bot_layer, &cut_layer, &top_layer,
                         &x_cut_spacing, &y_cut_spacing, &x_bot_enc, &y_bot_enc, &x_top_enc, &y_top_enc);
            ViaRuleReferenceData via_rule_data{
                .layout_via = layout_via_id,
                .via_rule_name = via_rule_name,
                .cut_size = Point{.x = scale_dbu(x_size, reader->unit_scale_), .y = scale_dbu(y_size, reader->unit_scale_)},
                .bot_layer_name = bot_layer,
                .cut_layer_name = cut_layer,
                .top_layer_name = top_layer,
                .cut_spacing = Point{.x = scale_dbu(x_cut_spacing, reader->unit_scale_), .y = scale_dbu(y_cut_spacing, reader->unit_scale_)},
                .bot_enclosure = Point{.x = scale_dbu(x_bot_enc, reader->unit_scale_), .y = scale_dbu(y_bot_enc, reader->unit_scale_)},
                .top_enclosure = Point{.x = scale_dbu(x_top_enc, reader->unit_scale_), .y = scale_dbu(y_top_enc, reader->unit_scale_)},
            };
            // ROWCOL - DEF VIAS VIARULE's
            // own mirror of LEF's ROWCOL clause, same "a real via array"
            // meaning - see lef_reader.cpp's own matching comment.
            if (via->hasRowCol())
            {
                int num_cut_rows = 0;
                int num_cut_cols = 0;
                via->rowCol(&num_cut_rows, &num_cut_cols);
                via_rule_data.num_cut_rows = num_cut_rows;
                via_rule_data.num_cut_cols = num_cut_cols;
            }
            // ORIGIN/OFFSET/PATTERN - DEF VIAS VIARULE's
            // own mirror of LEF's ORIGIN/OFFSET/PATTERN clauses, same
            // meaning - see lef_reader.cpp's own matching comment.
            if (via->hasOrigin())
            {
                int x_origin = 0, y_origin = 0;
                via->origin(&x_origin, &y_origin);
                via_rule_data.origin = Point{.x = scale_dbu(x_origin, reader->unit_scale_), .y = scale_dbu(y_origin, reader->unit_scale_)};
            }
            if (via->hasOffset())
            {
                int x_bot_offset = 0, y_bot_offset = 0, x_top_offset = 0, y_top_offset = 0;
                via->offset(&x_bot_offset, &y_bot_offset, &x_top_offset, &y_top_offset);
                via_rule_data.bot_offset = Point{.x = scale_dbu(x_bot_offset, reader->unit_scale_), .y = scale_dbu(y_bot_offset, reader->unit_scale_)};
                via_rule_data.top_offset = Point{.x = scale_dbu(x_top_offset, reader->unit_scale_), .y = scale_dbu(y_top_offset, reader->unit_scale_)};
            }
            if (via->hasCutPattern())
                log_warning("VIA {} has a PATTERN clause on its VIARULE (cut presence bitmap {}) - not supported, rendering every grid cell as a real cut instead of respecting the pattern's own gaps.", via->name(), via->cutPattern());
            reader->root_->create_via_rule_reference(std::move(via_rule_data));
        }
        return 0;
    }

    int DEFReader::defrRegionCbkFn(defrCallbackType_e /*typ*/, defiRegion *region, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("REGION {} statement seen before DESIGN - ignored.", region->name());
            return 0;
        }
        if (reader->root_->get_region_by_name(reader->layout_id_, region->name()).valid())
        {
            log_error("REGION {} already exists - ignored.", region->name());
            return 0;
        }

        RegionData data{
            .layout = reader->layout_id_,
            .name = region->name(),
        };
        if (region->hasType())
            data.region_type = region->type();
        data.rects.reserve(static_cast<size_t>(region->numRectangles()));
        for (int i = 0; i < region->numRectangles(); i++)
            data.rects.push_back(Rect{.ll = {.x = scale_dbu(region->xl(i), reader->unit_scale_), .y = scale_dbu(region->yl(i), reader->unit_scale_)}, .ur = {.x = scale_dbu(region->xh(i), reader->unit_scale_), .y = scale_dbu(region->yh(i), reader->unit_scale_)}});

        reader->root_->create_region(std::move(data));
        return 0;
    }

    int DEFReader::read_net(defiNet *net, void *user_data, bool is_special)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->layout_id_.valid())
        {
            log_error("NET {} statement seen before DESIGN - ignored.", net->name());
            return 0;
        }

        const char *section = is_special ? "SPECIALNET" : "NET";
        if (!reader->nets_read_[is_special].insert(net->name()).second)
        {
            log_error("{} {} already exists - ignored.", section, net->name());
            return 0;
        }

        // A net in both sections is one Route holding both sections' wiring.
        Root &root = *reader->root_;
        RouteId route_id = root.get_route_by_name(reader->layout_id_, net->name());
        if (!route_id.valid())
            route_id = root.create_route(RouteData{.layout = reader->layout_id_, .name = net->name()});
        RouteData *route = root.get_route(route_id);
        if (!route)
        {
            log_error("{} {} could not be created - ignored.", section, net->name());
            return 0;
        }
        if (net->hasUse())
        {
            const std::optional<SignalUse> use = signal_use_from_string(net->use());
            if (!use)
                log_warning("{} {} has an unrecognized USE '{}' - ignored.", section, net->name(), net->use());
            else if (!route->use)
                route->use = use;
            else if (*route->use != *use)
                log_warning("{} {}: USE {} differs from the other section's USE {} - kept {}.", section, net->name(), net->use(),
                            to_string(*route->use), to_string(*route->use));
        }
        // The rule named, counting this net once against one nothing defines.
        std::set<std::string> unknown;
        const auto rule_named = [&](const char *name) -> NonDefaultRuleId
        {
            const NonDefaultRuleId rule = root.get_non_default_rule_by_name(name);
            if (!rule.valid() && unknown.insert(name).second)
                ++reader->unknown_rules_.try_emplace(name, UnknownRule{.first_net = net->name()}).first->second.nets;
            return rule;
        };
        if (!is_special && net->hasNonDefaultRule())
            route->non_default_rule = rule_named(net->nonDefaultRule());
        if (!is_special)
            for (int i = 0; i < net->numShieldNets(); i++)
                if (std::ranges::find(route->shielded_by, net->shieldNet(i)) == route->shielded_by.end())
                    route->shielded_by.push_back(net->shieldNet(i));
        if (is_special && net->hasVoltage())
            route->voltage = net->voltage();

        // Every net its SHIELD wiring shields, so wiring can refer to one
        // by index.
        auto shield_index = [&](const char *shield_net) -> std::optional<unsigned char>
        {
            if (!shield_net || !*shield_net)
                return std::nullopt;
            const auto it = std::ranges::find(route->shield_nets, shield_net);
            if (it != route->shield_nets.end())
                return static_cast<unsigned char>(it - route->shield_nets.begin());
            if (route->shield_nets.size() > std::numeric_limits<unsigned char>::max())
            {
                log_error("NET {} shields more than 256 nets - SHIELD {} kept without its net.", net->name(), shield_net);
                return std::nullopt;
            }
            route->shield_nets.push_back(shield_net);
            return static_cast<unsigned char>(route->shield_nets.size() - 1);
        };
        // A wiring statement's status and shield (SHIELD's net).
        auto statement_wiring = [&](const char *status, int has_shield, const char *shield_net, const char *shape) -> RouteWiring
        {
            RouteWiring wiring{.is_special = is_special};
            if (status && *status)
            {
                wiring.routing_status = le::routing_status_from_string(status);
                if (!wiring.routing_status)
                    log_error("NET {}: unknown routing status '{}' - ignored.", net->name(), status);
            }
            if (has_shield)
                wiring.shield_index = shield_index(shield_net);
            wiring.route_shape = route_shape_from_def(shape);
            return wiring;
        };

        std::vector<RouteWiring> wire_wirings;
        for (int i = 0; i < net->numWires(); i++)
        {
            defiWire *wire = net->wire(i);
            const bool shield = wire->wireType() && std::string_view(wire->wireType()) == "SHIELD";
            wire_wirings.push_back(statement_wiring(wire->wireType(), shield, shield ? wire->wireShieldNetName() : nullptr, nullptr));
        }
        std::vector<RouteWiring> rect_wirings, polygon_wirings, via_wirings;
        if (is_special)
        {
            for (int i = 0; i < net->numRectangles(); i++)
                rect_wirings.push_back(statement_wiring(net->rectRouteStatus(i), net->hasRectRouteStatusShield(i),
                                                        net->rectRouteStatusShieldName(i), net->rectShapeType(i)));
            for (int i = 0; i < net->numPolygons(); i++)
                polygon_wirings.push_back(statement_wiring(net->polyRouteStatus(i), net->hasPolyRouteStatusShield(i),
                                                           net->polyRouteStatusShieldName(i), net->polyShapeType(i)));
            for (int i = 0; i < net->numViaSpecs(); i++)
                via_wirings.push_back(statement_wiring(net->viaRouteStatus(i), net->hasViaRouteStatusShield(i),
                                                       net->viaRouteStatusShieldName(i), net->viaShapeType(i)));
        }
        // Per-layer WIDTH overrides (DEF SPECIALNETS WIDTH layerName
        // dist, can appear more than once per net) aren't modeled -
        // Route.width would need to become a per-layer child klass (same
        // shape as NonDefaultRuleLayer) to represent correctly; deferred,
        // not a geometry-correctness concern the way PhysicalPortSegment's
        // own placement was - each routed path's actual width already
        // comes through per-Path via append_routing_from_path below.

        const double unit_scale = reader->unit_scale_;
        auto scaled = [&](int x, int y)
        { return Point{.x = scale_dbu(x, unit_scale), .y = scale_dbu(y, unit_scale)}; };
        std::deque<RoutedLayer> layers;
        for (int i = 0; i < net->numWires(); i++)
        {
            defiWire *wire = net->wire(i);
            for (int j = 0; j < wire->numPaths(); j++)
                append_routing_from_path(root, route_id, reader->layout_id_, reader->wire_vias_, layers, wire->path(j), wire_wirings[i], unit_scale, rule_named);
        }

        // SPECIALNETS RECT/POLYGON/VIA statements (DEF 5.6/5.8). A mask,
        // when any is set, is stored for every rect/polygon of the Shape.
        auto push_masked = [](auto &items, CompactVector<int> &masks, auto item, int mask)
        {
            if (mask != 0 && masks.size() < items.size())
                masks.resize(items.size(), 0);
            items.push_back(std::move(item));
            if (mask != 0 || !masks.empty())
                masks.push_back(mask);
        };
        for (int i = 0; i < static_cast<int>(rect_wirings.size()); i++)
            if (RoutedLayer *layer = find_or_create_routed_layer(root, route_id, layers, net->rectName(i), rect_wirings[i]))
                push_masked(layer->fallback.rects, layer->fallback.rect_masks,
                            Rect{.ll = scaled(net->xl(i), net->yl(i)), .ur = scaled(net->xh(i), net->yh(i))}, net->rectMask(i));
        for (int i = 0; i < static_cast<int>(polygon_wirings.size()); i++)
        {
            const defiPoints points = net->getPolygon(i);
            Polygon polygon;
            for (int k = 0; k < points.numPoints; k++)
                polygon.points.push_back(scaled(points.x[k], points.y[k]));
            if (RoutedLayer *layer = find_or_create_routed_layer(root, route_id, layers, net->polygonName(i), polygon_wirings[i]))
                push_masked(layer->fallback.polygons, layer->fallback.polygon_masks, std::move(polygon), net->polyMask(i));
        }
        for (int i = 0; i < static_cast<int>(via_wirings.size()); i++)
        {
            const std::string via_name = net->viaName(i);
            const std::optional<std::string> layer_name = via_routing_layer(root, reader->layout_id_, via_name);
            if (!layer_name)
            {
                log_error("NET {}: VIA {} has no routing layer - ignored.", net->name(), via_name);
                continue;
            }
            RoutedLayer *layer = find_or_create_routed_layer(root, route_id, layers, *layer_name, via_wirings[i]);
            if (!layer)
                continue;
            auto target = reader->wire_vias_.find(via_name);
            if (target == reader->wire_vias_.end())
                target = reader->wire_vias_.emplace(via_name, resolve_wire_via(root, reader->layout_id_, via_name)).first;
            const std::optional<Orientation> orientation = orientation_from_string(net->viaOrientStr(i));
            const int mask = combine_via_mask(net->topMaskNum(i), net->cutMaskNum(i), net->bottomMaskNum(i));
            const defiPoints points = net->getViaPts(i);
            for (int k = 0; k < points.numPoints; k++)
            {
                const Point origin = scaled(points.x[k], points.y[k]);
                if (!layer->wire.add_via(target->second, origin, orientation.value_or(Orientation::N), mask, 0))
                    layer->fallback.vias.push_back(ShapeVia{.via_name = via_name, .origin = origin, .orientation = orientation,
                                                            .mask = mask != 0 ? std::optional<int>(mask) : std::nullopt});
            }
        }

        for (RoutedLayer &layer : layers)
        {
            if (!layer.wire.empty())
            {
                WireData wire = std::move(layer.wire).build(route_id);
                wire.routing_status = layer.wiring.routing_status;
                wire.route_shape = layer.wiring.route_shape;
                wire.shield_index = layer.wiring.shield_index;
                wire.is_special = layer.wiring.is_special;
                wire.is_taper = layer.wiring.is_taper;
                wire.taper_rule = layer.wiring.taper_rule;
                root.create_wire(std::move(wire));
            }
            ShapeData &fallback = layer.fallback;
            if (fallback.paths.empty() && fallback.vias.empty() && fallback.via_iterates.empty() && fallback.rects.empty() &&
                fallback.polygons.empty())
                continue;
            fallback.owner = le::ShapeOwner::route(route_id);
            root.create_shape(std::move(fallback));
        }
        return 0;
    }

    int DEFReader::defrNetCbkFn(defrCallbackType_e /*typ*/, defiNet *net, void *user_data)
    {
        return read_net(net, user_data, false);
    }

    int DEFReader::defrSNetCbkFn(defrCallbackType_e /*typ*/, defiNet *net, void *user_data)
    {
        return read_net(net, user_data, true);
    }

    int DEFReader::defrNonDefaultCbkFn(defrCallbackType_e /*typ*/, defiNonDefault *rule, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);

        if (reader->root_->get_non_default_rule_by_name(rule->name()).valid())
        {
            log_error("NONDEFAULTRULE {} already exists (e.g. from an earlier LEF read) - ignored.", rule->name());
            return 0;
        }

        NonDefaultRuleData data{
            .technology = reader->technology_id_,
            .name = rule->name(),
            .hard_spacing = static_cast<bool>(rule->hasHardspacing()),
        };

        // Lengths are integer database units, like every other DEF length,
        // though the parser also accepts decimals.
        const auto length = [&](const char *keyword, int i, double value) -> int64_t
        {
            const int64_t rounded = std::llround(value);
            if (static_cast<double>(rounded) != value)
                log_warning("NONDEFAULTRULE {} LAYER {}: {} {} isn't a whole number of database units - read as {}.", rule->name(),
                            rule->layerName(i), keyword, value, rounded);
            return scale_dbu(rounded, reader->unit_scale_);
        };

        // Unlike LEF's own inline NONDEFAULTRULE VIA (a full embedded via
        // definition, NonDefaultRuleVia), DEF's own addVia()/addViaRule()
        // are plain name references - the same shape as
        // use_via_names/use_via_rule_names (LEF 5.6 USEVIA/USEVIARULE),
        // so no NonDefaultRuleVia pending-then-attach step is needed here
        // at all.
        data.use_via_names.reserve(static_cast<size_t>(rule->numVias()));
        for (int i = 0; i < rule->numVias(); i++)
            data.use_via_names.push_back(rule->viaName(i));
        data.use_via_rule_names.reserve(static_cast<size_t>(rule->numViaRules()));
        for (int i = 0; i < rule->numViaRules(); i++)
            data.use_via_rule_names.push_back(rule->viaRuleName(i));
        data.min_cuts.reserve(static_cast<size_t>(rule->numMinCuts()));
        for (int i = 0; i < rule->numMinCuts(); i++)
            data.min_cuts.push_back(MinCutOverride{.cut_layer_name = rule->cutLayerName(i), .num_cuts = rule->numCuts(i)});

        std::vector<NonDefaultRuleLayerData> pending_layers;
        pending_layers.reserve(static_cast<size_t>(rule->numLayers()));
        for (int i = 0; i < rule->numLayers(); i++)
        {
            // WIDTH has no has*() guard in defiNonDefault's own API -
            // DEF's NONDEFAULTRULES LAYER grammar requires it
            // unconditionally, unlike SPACING/WIREEXT/DIAGWIDTH.
            const double width = rule->layerWidth(i);
            if (width < 1.0 || scale_dbu(std::llround(width), reader->unit_scale_) < 1)
            {
                log_error("NONDEFAULTRULE {} LAYER {}: WIDTH {} is less than one database unit. DEF gives rule widths in database units, not microns.",
                          rule->name(), rule->layerName(i), width);
                reader->invalid_rule_ = true;
                continue;
            }
            NonDefaultRuleLayerData layer{.layer_name = rule->layerName(i), .width = length("WIDTH", i, width)};
            if (rule->hasLayerSpacing(i))
                layer.spacing = length("SPACING", i, rule->layerSpacing(i));
            if (rule->hasLayerWireExt(i))
                layer.wire_extension = length("WIREEXT", i, rule->layerWireExt(i));
            if (rule->hasLayerDiagWidth(i))
                layer.diag_width = length("DIAGWIDTH", i, rule->layerDiagWidth(i));
            pending_layers.push_back(std::move(layer));
        }

        const NonDefaultRuleId rule_id = reader->root_->create_non_default_rule(std::move(data));
        for (NonDefaultRuleLayerData &layer : pending_layers)
        {
            layer.non_default_rule = rule_id;
            reader->root_->create_non_default_rule_layer(std::move(layer));
        }
        return 0;
    }

    int DEFReader::read_def(std::string filename, Root &root, std::string library_name)
    {
        const std::lock_guard<std::mutex> lefdef_lock(lefdef_mutex());
        ReadRollback rollback(root);
        const int result = read_def_contents(std::move(filename), root, std::move(library_name));
        if (result == 0)
            rollback.commit();
        return result;
    }

    int DEFReader::read_def_contents(std::string filename, Root &root, std::string library_name)
    {
        const SaturateChangeLogOnExit bulk_load{root}; // writes through mutable pointers too
        spdlog::info("read_def: reading '{}'...", filename);

        defrInit();
        // defrInit keeps the callbacks an earlier read registered.
        defrUnsetCallbacks();
        messages_.clear();
        le::reader_messages::pending().clear();

        defrSetDesignCbk(defrDesignCbkFn);
        defrSetVersionCbk(defrVersionCbkFn);
        defrSetUnitsCbk(defrUnitsCbkFn);
        defrSetDieAreaCbk(defrDieAreaCbkFn);
        defrSetRowCbk(defrRowCbkFn);
        defrSetTrackCbk(defrTrackCbkFn);
        defrSetGcellGridCbk(defrGcellGridCbkFn);
        defrSetComponentCbk(defrComponentCbkFn);
        defrSetPinCbk(defrPinCbkFn);
        defrSetBlockageCbk(defrBlockageCbkFn);
        defrSetViaCbk(defrViaCbkFn);
        defrSetRegionCbk(defrRegionCbkFn);
        defrSetNetCbk(defrNetCbkFn);
        defrSetSNetCbk(defrSNetCbkFn);
        defrSetNonDefaultCbk(defrNonDefaultCbkFn);
        defrSetLogFunction(&DEFReader::defrLogFn);
        defrSetWarningLogFunction(&DEFReader::defrLogFn);

        root_ = &root;
        library_name_ = library_name;
        library_id_ = LibraryId{};
        design_id_ = DesignId{};
        layout_id_ = LayoutId{};
        technology_id_ = get_or_create_technology(root);
        // Reset per read_def() call, same as the ids above - re-derived by
        // defrUnitsCbkFn (which always fires before any geometry callback)
        // once this file's own UNITS statement is seen; 1.0 is the correct
        // default even before that if the technology is still fresh
        // (database_units_microns == 0), or if this DEF happens to omit
        // UNITS entirely (values then pass through unscaled, same as
        // before this fix - not making anything worse for that case).
        unit_scale_ = 1.0;
        wire_vias_.clear();
        for (auto &nets : nets_read_)
            nets.clear();
        unknown_rules_.clear();
        invalid_rule_ = false;

        std::unique_ptr<FILE, int (*)(FILE *)> file(fopen(filename.c_str(), "r"), &fclose);
        if (!file)
        {
            log_error("Could not open DEF file {}.", filename);
            messages_ = std::move(le::reader_messages::pending());
            return 1;
        }

        // A callback that throws would unwind through the vendored C
        // parser; it ends the read as a parse failure instead.
        int result = 0;
        try
        {
            result = defrRead(file.get(), filename.c_str(), (void *)this, 1);
        }
        catch (const std::exception &error)
        {
            log_error("Reading DEF file {} failed: {}", filename, error.what());
            result = -1;
        }
        if (invalid_rule_)
            result = -1;
        for (const auto &[rule, used] : unknown_rules_)
        {
            log_error("NONDEFAULTRULE {} of NET {}{} isn't defined in this DEF or an earlier LEF. Define it with create_non_default_rule first.",
                      rule, used.first_net, used.nets > 1 ? fmt::format(" and {} more", used.nets - 1) : "");
            result = -1;
        }
        messages_ = std::move(le::reader_messages::pending());
        if (result != 0)
        {
            if (messages_.empty())
                messages_.push_back(fmt::format("ERROR: Could not parse DEF file {}.", filename));
            spdlog::error("Could not parse DEF file {}.", filename);
            return 2;
        }

        spdlog::info(
            "read_def: completed '{}' - {} row(s), {} track(s), {} gcell grid(s), {} component(s), {} pin(s), {} blockage(s), {} route(s), {} region(s), {} via(s)",
            filename, root.get_layout_rows(layout_id_).size(), root.get_layout_tracks(layout_id_).size(),
            root.get_layout_gcell_grids(layout_id_).size(), root.get_layout_placements(layout_id_).size(),
            root.get_layout_physical_ports(layout_id_).size(), root.get_layout_blockages(layout_id_).size(),
            root.get_layout_routes(layout_id_).size(), root.get_layout_regions(layout_id_).size(),
            root.get_layout_vias(layout_id_).size());

        return 0;
    }

    int DEFReader::defrPlacementDesignCbkFn(defrCallbackType_e /*typ*/, const char *name, void *user_data)
    {
        static_cast<DEFReader *>(user_data)->component_placements_.design = name ? name : "";
        return 0;
    }

    int DEFReader::defrPlacementUnitsCbkFn(defrCallbackType_e /*typ*/, double units, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        reader->unit_scale_ = unit_scale_onto(reader->target_units_, units);
        return 0;
    }

    int DEFReader::defrPlacementComponentCbkFn(defrCallbackType_e /*typ*/, defiComponent *component, void *user_data)
    {
        auto reader = static_cast<DEFReader *>(user_data);
        if (!reader->components_seen_.insert(component->id()).second)
        {
            log_error("COMPONENT {} already exists - ignored.", component->id());
            return 0;
        }
        // id() is the instance name, name() its macro (see
        // defrComponentCbkFn).
        DefComponentPlacement placement{
            .name = component->id(),
            .cell = component->name(),
            .status = placement_status_from_component(component),
        };
        if (!component_placement(component, reader->unit_scale_, placement.location, placement.orientation))
            reader->component_placements_.invalid.push_back(std::move(placement.name));
        else
            reader->component_placements_.components.push_back(std::move(placement));
        return 0;
    }

    int DEFReader::defrPlacementComponentEndCbkFn(defrCallbackType_e /*typ*/, void * /*data*/, void *user_data)
    {
        // Nothing after COMPONENTS is read: stop before NETS, usually most
        // of the file.
        static_cast<DEFReader *>(user_data)->components_done_ = true;
        return STOP_PARSE;
    }

    int DEFReader::read_component_placements(const std::string &filename, double database_units, DefComponentPlacements &placements)
    {
        const std::lock_guard<std::mutex> lefdef_lock(lefdef_mutex());
        spdlog::info("read_def: reading the placements in '{}'...", filename);

        defrInit();
        defrUnsetCallbacks(); // as read_def_contents
        messages_.clear();
        le::reader_messages::pending().clear();
        defrSetDesignCbk(defrPlacementDesignCbkFn);
        defrSetUnitsCbk(defrPlacementUnitsCbkFn);
        defrSetComponentCbk(defrPlacementComponentCbkFn);
        defrSetComponentEndCbk(defrPlacementComponentEndCbkFn);
        defrSetLogFunction(&DEFReader::defrLogFn);
        defrSetWarningLogFunction(&DEFReader::defrLogFn);

        target_units_ = database_units;
        unit_scale_ = 1.0;
        components_done_ = false;
        components_seen_.clear();
        component_placements_ = {};

        std::unique_ptr<FILE, int (*)(FILE *)> file(fopen(filename.c_str(), "r"), &fclose);
        if (!file)
        {
            log_error("Could not open DEF file {}.", filename);
            messages_ = std::move(le::reader_messages::pending());
            return 1;
        }

        int result = 0;
        try
        {
            result = defrRead(file.get(), filename.c_str(), (void *)this, 1);
        }
        catch (const std::exception &error)
        {
            log_error("Reading DEF file {} failed: {}", filename, error.what());
            result = -1;
        }
        // Without COMPONENTS there is nothing to read: most likely the
        // wrong file.
        const bool no_components = result == 0 && !components_done_;
        if (no_components)
            log_error("DEF file {} has no COMPONENTS section.", filename);
        messages_ = std::move(le::reader_messages::pending());
        if (no_components)
        {
            component_placements_ = {};
            return 3;
        }
        if (result != 0 && !components_done_)
        {
            if (messages_.empty())
                messages_.push_back(fmt::format("ERROR: Could not parse DEF file {}.", filename));
            spdlog::error("Could not parse DEF file {}.", filename);
            component_placements_ = {};
            return 2;
        }
        placements = std::move(component_placements_);
        component_placements_ = {};
        return 0;
    }
}
