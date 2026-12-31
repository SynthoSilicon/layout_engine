#pragma once

// Plain types for a session's state beyond the database - its selection,
// rulers and view - and the file readers' results and writers' options. Shared by LeHandle, the
// le::edit ops and the extension SDK, so they carry no dependencies beyond
// the database's ids.

#include "../database/database.hpp"
#include "../database/occurrence.hpp"
#include "../database/piece_kind.hpp"
#include "../database/wire_helpers.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace le
{
    /// @brief One selected piece: the rect, polygon, path, via or via array
    /// at `piece_index` of `piece_kind` in a Shape, or in a Wire (exactly one
    /// of `shape_id`/`wire_id` is valid; a Wire's pieces are those of the
    /// Shape it converts to, wire_to_shape). Properties are per Shape, so
    /// only outlines and Move care which piece it is.
    struct ShapePiece
    {
        ShapeId shape_id;
        WireId wire_id;
        PieceKind piece_kind = PieceKind::RECT;
        size_t piece_index = 0;

        /// @brief The Shape or Wire this is a piece of.
        GeometryId owner() const { return wire_id.valid() ? GeometryId::of(wire_id) : GeometryId::of(shape_id); }

        friend auto operator<=>(const ShapePiece &, const ShapePiece &) = default;
    };

    /// @brief A whole object of a class drawn through a Render declaration
    /// in the schema (an extension's, say): its class and the parts of its
    /// id. Clicking one of its Shapes selects it. `le::object_id` and
    /// `le::rendered_object` (api/views.hpp) convert to and from ObjectId.
    struct RenderedObject
    {
        ChangeKlass klass{};
        uint32_t index = 0;
        uint32_t generation = 0;

        friend auto operator<=>(const RenderedObject &, const RenderedObject &) = default;
    };

    /// @brief A netlist object where a schematic view shows it: `occurrence`
    /// is from the current Schematic. It has no geometry, so nothing in a
    /// layout is outlined, moved or deleted for one.
    struct SchematicObject
    {
        std::variant<InstanceId, NetId, PinId, PortId> id;
        Occurrence occurrence;

        friend auto operator<=>(const SchematicObject &, const SchematicObject &) = default;
    };

    /// @brief Whether it, and each Instance on the way to it, is in the
    /// database. A selection keeps what an edit deletes, for its undo.
    inline bool exists(const Root &root, const SchematicObject &object)
    {
        struct
        {
            const Root &root;
            bool operator()(InstanceId id) const { return root.get_instance(id) != nullptr; }
            bool operator()(NetId id) const { return root.get_net(id) != nullptr; }
            bool operator()(PinId id) const { return root.get_pin(id) != nullptr; }
            bool operator()(PortId id) const { return root.get_port(id) != nullptr; }
        } const found{root};
        return std::visit(found, object.id) && std::ranges::all_of(object.occurrence.path, found);
    }

    /// @brief The Schematic its occurrence is from, where its name starts:
    /// that of the first Instance on the way to it, else its own.
    inline SchematicId top_schematic(const Root &root, const SchematicObject &object)
    {
        struct
        {
            const Root &root;
            SchematicId operator()(InstanceId id) const { return root.get_instance(id) ? root.get_instance(id)->schematic : SchematicId{}; }
            SchematicId operator()(NetId id) const { return root.get_net(id) ? root.get_net(id)->schematic : SchematicId{}; }
            SchematicId operator()(PinId id) const { return root.get_pin(id) ? (*this)(root.get_pin(id)->instance) : SchematicId{}; }
            SchematicId operator()(PortId id) const { return root.get_port(id) ? root.get_port(id)->schematic : SchematicId{}; }
        } const of{root};
        return object.occurrence.empty() ? std::visit(of, object.id) : of(object.occurrence.path.front());
    }

    /// @brief One selection entry: a piece of anything with Shape or Wire
    /// geometry (Terminal, Obstruction, Blockage, Route, PhysicalPort), a
    /// whole Row, Placement or Region, which have none of their own, a whole
    /// object of a rendered class, or a netlist object.
    using SelectedObject = std::variant<ShapePiece, RowId, PlacementId, RegionId, RenderedObject, SchematicObject>;

    /// @brief What selecting a whole object takes: a Shape, Wire, Route or
    /// PhysicalPort selects every piece of its geometry; a Row, Placement,
    /// Region, rendered or netlist object selects itself.
    using SelectableObject = std::variant<ShapeId, WireId, RouteId, PhysicalPortId, RowId, PlacementId, RegionId, RenderedObject, SchematicObject>;

    /// @brief The schematic view's rows in the Layers panel: what can be shown
    /// or hidden there and, up to PINS, selected or not.
    enum class SchematicLayer : std::uint8_t
    {
        CELLS,
        BLOCKS,
        PORTS,
        NETS,
        PINS, // shown: their names
        CELL_NAMES,
        CELL_TYPES,
        NET_NAMES,
    };
    struct SchematicLayerInfo
    {
        SchematicLayer layer;
        const char *name;
        bool selectable; // has objects to select
        bool visible_by_default;
    };
    /// @brief Every SchematicLayer, in its order.
    inline constexpr std::array<SchematicLayerInfo, 8> kSchematicLayers{{
        {SchematicLayer::CELLS, "cells", true, true},
        {SchematicLayer::BLOCKS, "blocks", true, true},
        {SchematicLayer::PORTS, "ports", true, true},
        {SchematicLayer::NETS, "nets", true, true},
        {SchematicLayer::PINS, "pins", true, true},
        {SchematicLayer::CELL_NAMES, "cell_names", false, true},
        {SchematicLayer::CELL_TYPES, "cell_types", false, true},
        {SchematicLayer::NET_NAMES, "net_names", false, false},
    }};

    /// @brief Where a Placement would land (ReadView::snap_placement):
    /// its location (placed-bbox lower-left, dbu) and orientation.
    struct PlacementSnap
    {
        Point location;
        Orientation orientation = Orientation::N;
    };

    /// @brief One ruler: a polyline of dbu points. At most one ruler is
    /// unfinished - the last - and Ruler-mode clicks append to it.
    struct Ruler
    {
        std::vector<Point> points;
        bool finished = false;
    };

    /// @brief How the view is mirrored on screen (WriteView::set_view_flip): about
    /// the frame's vertical centre line (HORIZONTAL, left and right swap)
    /// or its horizontal one (VERTICAL, top and bottom swap). The same dbu
    /// area shows either way.
    enum class ViewFlip : uint8_t
    {
        NONE,
        HORIZONTAL,
        VERTICAL,
    };

    /// @brief The design view: what it shows and where.
    struct ViewState
    {
        /// @brief The open Abstract, or invalid; at most one of `abstract`
        /// and `layout` is valid.
        AbstractId abstract;
        /// @brief The open Layout, or invalid.
        LayoutId layout;
        /// @brief The dbu area the viewport shows, before any flip.
        Rect visible_area;
        /// @brief Pixels per dbu.
        double scale = 1.0;
        int width_px = 0;
        int height_px = 0;
        ViewFlip flip = ViewFlip::NONE;
    };

    /// @brief What a LEF write includes besides MACROs (LEFWriter::LayerWriteMode).
    enum class LefLayerWriteMode
    {
        /// @brief MACROs only.
        NONE,
        /// @brief The Technology's layers, then the MACROs.
        INCLUDE_WITH_ABSTRACT,
        /// @brief The Technology's layers only; no MACRO.
        TECHNOLOGY_ONLY,
    };

    /// @brief How to read a SPEF file.
    struct SpefReadOptions
    {
        /// @brief The RcCorner to read into, made if there's none of that name.
        std::string corner = "default";
        /// @brief Factors for what is read: resistances, ground (and a
        /// pi model's) capacitances, coupling capacitances.
        double scale_res = 1.0;
        double scale_cap = 1.0;
        double scale_coupling = 1.0;
        /// @brief The Instance path (`u1/u2`, from the current Schematic)
        /// whose Design the file describes; empty: the current Schematic's.
        std::string instance;
    };

    /// @brief What a SPEF read did.
    struct SpefReport
    {
        RcCornerId corner;
        /// @brief Nets whose NetParasitics were made, and updated.
        size_t created = 0;
        size_t updated = 0;
        /// @brief Nets not in the design, skipped.
        size_t unknown_nets = 0;
        /// @brief Sections for a net an earlier section already gave
        /// (another name for it, say), skipped.
        size_t repeated_nets = 0;
        /// @brief `*CONN` entries that aren't a leaf pin or port on their
        /// net; they are nodes without one.
        size_t unknown_pins = 0;
        /// @brief Coupling capacitances to nets or nodes not in the file,
        /// made ground capacitances.
        size_t grounded_couplings = 0;
        /// @brief Nets that had RC only from an earlier read of the same
        /// scope and aren't in this file: they have none now.
        size_t cleared = 0;
        /// @brief Nets of the file that end at a block pin where the RC on
        /// the pin's other side, another file's, isn't read yet.
        size_t open_nets = 0;
        /// @brief `*INDUC` entries, and physical-net and `*DEFINE` sections.
        size_t ignored_inductors = 0;
        size_t ignored_sections = 0;
    };

    /// @brief What reading a DEF's placements into an existing Layout did.
    struct DefPlacementsReport
    {
        /// @brief Placements whose status, location or orientation changed.
        size_t updated = 0;
        /// @brief Components naming no Placement in the Layout; left out.
        std::vector<std::string> unmatched;
        /// @brief Components placing a different cell than their Placement; left unchanged.
        std::vector<std::string> cell_mismatches;
        /// @brief Components with an unrecognized orientation; left unchanged.
        std::vector<std::string> invalid;
    };
}
