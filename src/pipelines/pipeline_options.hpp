#pragma once

#include "../core/flightline_index.hpp"
#include "../core/object_filters.hpp"
#include "../core/session_types.hpp"
#include "../database/database.hpp"
#include "view_style.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

class BLContext;

namespace le
{
    /// @brief The widest or tallest image a node is rasterized to, and the
    /// largest viewport (set_viewport_size). A node bigger than this at
    /// the current zoom is drawn at the largest scale that fits.
    constexpr int kMaxImageDimensionPx = 8192;

    /// @brief What an overlay pass gets besides the canvas: the visible
    /// area (dbu), the zoom (pixels per dbu), the frame's pixel size and
    /// the view's mirror. Unmirrored, a dbu point (x, y) is at pixel
    /// ((x - viewport.ll.x) * scale, pixel_height - (y - viewport.ll.y) *
    /// scale); pixel() applies the mirror too.
    struct OverlayFrame
    {
        Rect viewport;
        double scale = 1.0;
        int pixel_width = 0;
        int pixel_height = 0;
        ViewFlip flip = ViewFlip::NONE;

        /// @brief Where dbu point `p` is drawn: {x, y} in pixels, top-left
        /// origin, y down.
        std::array<double, 2> pixel(Point p) const
        {
            double x = static_cast<double>(p.x - viewport.ll.x) * scale;
            double y = static_cast<double>(pixel_height) - static_cast<double>(p.y - viewport.ll.y) * scale;
            if (flip == ViewFlip::HORIZONTAL)
                x = static_cast<double>(pixel_width) - x;
            else if (flip == ViewFlip::VERTICAL)
                y = static_cast<double>(pixel_height) - y;
            return {x, y};
        }
    };

    /// @brief Options shared by every stage of ViewRenderPipeline - Cold, Warm, and
    /// Hot alike. Every stage wired into the same
    /// oneapi::tbb::flow::graph must share this exact type (tbb_core.hpp's
    /// MemoizingStage is templated on one PipelineOptions type per graph),
    /// even though a given stage - e.g. LayerGenerationStage - only reads
    /// the subfield(s) it actually depends on, via its own
    /// options_did_change() override. Named for the whole pipeline, not
    /// "Cold", precisely because fields like `viewport` below only matter
    /// to Warm/Hot stages - a Cold-only name would be misleading the
    /// moment those stages join the same graph.
    struct ViewRenderOptions
    {
        /// @brief Non-owning pointer to the Root every Cold-tier stage
        /// reads from - shared context, not part of any one stage's own
        /// InputData (ViewRenderPipeline, view_render_pipeline.hpp, wires
        /// LayerGenerationStage's own OutputHandle directly into
        /// HierarchyResolverStage's InputData via a real make_edge; the
        /// Root pointer has to travel some other way, since it isn't part
        /// of that upstream output). Never null-checked by a stage before
        /// use - each
        /// degrades to an empty/default output instead (same convention
        /// as a null LeHandle in api.cpp).
        const Root *root = nullptr;

        /// @brief Root::mutation_version() at the time this options
        /// snapshot was taken. Every Cold-tier stage's own
        /// options_did_change() compares this field (directly, or via a
        /// narrower per-stage generation derived from it) since any
        /// database mutation can in principle affect what that stage
        /// produces.
        std::uint64_t root_mutation_version = 0;

        /// @brief Which AbstractId or LayoutId the caller wants shapes
        /// for - HierarchyResolver's own top-level starting point.
        std::variant<AbstractId, LayoutId> top_level;

        /// @brief How many further Placement -> Design levels a Layout
        /// view recurses into - HierarchyResolverStage's own doc comment
        /// has the exact semantics (0 shows only top_level's own direct
        /// content; each further unit lets one more Placement -> Layout
        /// hop actually resolve and get visited, falling back to a
        /// placement's own Abstract once a Layout hop is no longer
        /// possible - not a blanket "always show at least the Abstract"
        /// rule at any depth).
        int hierarchy_depth = 0;

        /// @brief Warm tier's own viewport, in dbu, in top_level's own
        /// coordinate space (ViewportCullStage's own doc comment) - a
        /// Placement's own bbox at any deeper level is only in that same
        /// space once composed through every ancestor placement's own
        /// transform on the way down, which is exactly what culling does.
        Rect viewport;

        /// @brief Warm tier's own pixels-per-dbu-unit scale, shared by
        /// every node's own rasterization (RasterizeBlend2DStage) so
        /// composing them (ComposeStage) is a plain translate+rotate per
        /// placement, never a resample - see RasterizeBlend2DStage's own
        /// doc comment.
        double scale = 1.0;

        /// @brief The view's mirror, applied by ComposeStage to the composed
        /// picture and its overlays; every earlier stage works unmirrored.
        ViewFlip view_flip = ViewFlip::NONE;

        /// @brief Per-layer-name and per-purpose visibility toggles - a
        /// ViewLayer draws only if BOTH its own layer-name entry (if any)
        /// and its own purpose entry (if any) say visible; an unset key
        /// in either map means visible (matches LeHandle::is_layer_name_visible/
        /// is_purpose_visible's own "unknown key -> visible" default, and
        /// draw_view_shapes_blend2d's own is_view_layer_visible mirrors
        /// that same logic exactly - see its own comment). Plain values,
        /// not a shared_ptr (RasterizeBlend2DStage's own ViewLayerSet
        /// content travels via HierarchyResolverOutput::view_layers
        /// instead, echoed
        /// forward through the make_edge chain - hierarchy_resolver_stage.hpp's
        /// own comment, not through this options struct): these two maps
        /// are small (at most one entry per real layer/purpose, never
        /// per-shape), so options_did_change() can just compare them by
        /// real content
        /// equality instead of needing the caller to track its own
        /// version counter and hand back a fresh shared_ptr on every
        /// actual change. Empty by default (nothing hidden) - a caller
        /// wanting LeHandle's own long-standing "ROW/TRACK_PREFERRED/
        /// TRACK_NON_PREFERRED/GCELLGRID hidden by default" convention
        /// copies LeHandle::layer_name_visibility()/purpose_visibility()
        /// in here directly (view_options.cpp's view_render_options_for).
        std::unordered_map<std::string, bool> layer_name_visible;
        std::unordered_map<ViewLayerPurpose, bool> purpose_visible;
        /// @brief Placement.type/Route.use values whose objects are hidden
        /// (the Layers panel's per-value filters). Applied by
        /// ViewportCullStage (hidden placements aren't descended into;
        /// per-chunk masks for RasterizeBlend2DStage) - the resolved tree
        /// doesn't depend on it, so a toggle never re-resolves.
        ObjectFilterSets hidden_objects;

        /// @brief The user's per-layer colors (LeHandle::layer_color_overrides,
        /// the Layers panel's color picker), applied by LayerGenerationStage
        /// on top of the default
        /// palette. Compared by content in its options_did_change, like the
        /// visibility maps above - small, one entry per recolored layer.
        std::map<std::string, Color> layer_color_overrides;

        /// @brief The user's own in-progress rubber-band drag rectangle
        /// (select or zoom), already resolved to a normalized dbu-space
        /// Rect by LeHandle::drag_rect_dbu() - nullopt when no drag is in
        /// progress. A plain snapshot value, like every other field here,
        /// not a live LeHandle* - this struct never carries live mutable
        /// UI state, only values already resolved at the point a caller
        /// (view_options.cpp's view_render_options_for) builds one. Drawn by
        /// ComposeStage directly (see that stage's own doc comment) - no
        /// separate overlay stage/node, so the ghost rectangle lives in
        /// this same graph rather than a second one.
        std::optional<Rect> drag_rect_dbu;

        /// @brief Which kind of drag `drag_rect_dbu` represents - only
        /// meaningful when `drag_rect_dbu` has a value. Selects which of
        /// ComposeStage's own two drag-rect color pairs (draw_helpers.hpp)
        /// to draw with: a plain rubber-band select drag vs. a
        /// drag-to-zoom gesture get different colors so a user can tell
        /// them apart while dragging (LeHandle::DragKind's own doc comment).
        bool drag_is_zoom = false;

        /// @brief Every currently-selected piece's own dbu-space geometry
        /// (`LeHandle::selection()`, already resolved to plain `Shape`s by
        /// the caller - view_options.cpp's view_render_options_for - per
        /// `SelectedObject` kind:
        /// `ShapePiece` via `Geometry::extract_piece`, `RowId` via
        /// `row_footprint_bbox`, `RegionId` via its own `RegionData::rects`
        /// directly, `PlacementId` via `placement_world_bbox`, a
        /// `RenderedObject` as all of its Shapes). One
        /// `Shape` per selected piece, not indexed by which kind it came
        /// from - `ComposeStage` only needs to stroke an outline around
        /// each one, not know which selection-variant alternative
        /// produced it. Empty when nothing is selected.
        std::vector<ShapeData> selected_piece_outlines;

        /// @brief The selected placements' flightlines
        /// (core/flightlines.hpp) - empty unless the FLIGHTLINE
        /// purpose is visible. Drawn in `flightline_color`.
        std::vector<Flightline> flightlines_dbu;

        /// @brief The Resize tool's hover indicator - the selected
        /// piece's edge/segment under the mouse that a
        /// click would grab. Changes only alongside `mouse_version`.
        std::optional<std::array<Point, 2>> resize_hover_segment_dbu;
        Color flightline_color;

        /// @brief Bumped whenever `flightlines_dbu` changes (view_options.cpp's own
        /// flightline cache) - `ComposeStage::options_did_change` compares
        /// this, since toggling FLIGHTLINE visibility, or `link` changing
        /// connectivity, changes nothing any upstream stage rasterizes.
        std::uint64_t flightline_version = 0;

        /// @brief `LeHandle::selection_version()` at the time this
        /// snapshot was taken - `ComposeStage::options_did_change` compares
        /// this (cheap) rather than deep-comparing
        /// `selected_piece_outlines` by value (`Shape`/`Rect`/`Polygon`
        /// have no `operator==` in this codebase - same reason
        /// `drag_rect_dbu` above is compared field-by-field instead of
        /// wholesale).
        std::uint64_t selection_version = 0;

        /// @brief The grid-snapped dbu point the mouse cursor currently
        /// sits over (`LeHandle::snapped_mouse_position()`) - nullopt when
        /// no mouse position has been set. Shown regardless of mode/
        /// selectability (the cursor marker is meant to be visible at all
        /// times a position is known, not just in Select mode).
        std::optional<Point> cursor_snapped_position_dbu;

        /// @brief `LeHandle::mouse_version()` at the time this snapshot
        /// was taken - covers `cursor_snapped_position_dbu` and the
        /// other mouse-driven overlays (the same mouse-move/mode events, `LeHandle::mouse_version()`'s own doc comment) for
        /// `ComposeStage::options_did_change`, the same cheap-version-
        /// instead-of-deep-compare reasoning `selection_version` above
        /// uses.
        std::uint64_t mouse_version = 0;

        /// @brief The live Move gesture's own ghost-preview geometry -
        /// each moving piece's own *original*
        /// (pre-offset) dbu-space geometry, copied directly from
        /// `LeHandle::move().moving_geometry` (already one-piece `Shape`s,
        /// snapshotted at arm/re-arm time - no further resolution needed,
        /// unlike `selected_piece_outlines` above). Empty whenever Move
        /// isn't armed, has no anchor yet, or no mouse position is set
        /// (mirrors `LeHandle::move_delta()`'s own nullopt conditions) -
        /// `ComposeStage` draws nothing when this is empty, regardless of
        /// `move_ghost_offset_dbu`'s own value.
        std::vector<ShapeData> move_ghost_pieces_dbu;

        /// @brief The offset (`LeHandle::move_delta()`) every entry of
        /// `move_ghost_pieces_dbu` should be translated by before drawing -
        /// applied in dbu space, before mapping to pixels, so the preview
        /// traces the exact geometry Move would actually commit (not a
        /// pixel-space translation of the already-projected outline).
        /// Value-initialized: the Resize and Placement Move ghosts are
        /// pre-placed and never set this - left uninitialized it was stack
        /// garbage, drawing their ghosts somewhere off-screen.
        Point move_ghost_offset_dbu{};

        /// @brief Every ruler's own committed dbu-space points
        /// (`LeHandle::rulers()`, one entry per `Ruler` - `Ruler::finished`
        /// itself isn't carried across, since a finished and still-active
        /// ruler draw identically). A polyline with fewer than 2 points draws
        /// nothing (no segment yet) - `ComposeStage` doesn't special-case
        /// this, the drawing loop just naturally has nothing to iterate.
        std::vector<std::vector<Point>> ruler_polylines_dbu;

        /// @brief The live, not-yet-committed ruler segment's own end
        /// point (`LeHandle::ruler_next_point()`) - nullopt unless
        /// `LeHandle::mode() == Mode::RULER` *and* there's an active
        /// (unfinished, non-empty) ruler to extend. The
        /// segment's own start point is always the last entry's own last
        /// point in `ruler_polylines_dbu` - no separate field needed,
        /// since a ghost only ever exists when that polyline is real and
        /// non-empty.
        std::optional<Point> ruler_ghost_point_dbu;

        /// @brief Database units per micron (`TechnologyData::
        /// database_units_microns`) - every ruler distance/tick-spacing
        /// computation works in real microns, not raw dbu, so this is
        /// needed to convert. 0 (rather than `std::optional`) means
        /// "unavailable" (no Technology yet, or a non-positive value) -
        /// `ComposeStage` treats <= 0 as "skip ruler drawing entirely".
        double ruler_dbu_per_um = 0.0;

        /// @brief On-screen text size (px) for every ruler label -
        /// `LeHandle::ruler_label_size_px()`, runtime-configurable
        /// (`ruler_label_size`/`set_ruler_label_size`).
        double ruler_label_size_px = 11.0;

        /// @brief Smallest / largest on-screen size (px) a shape or placement
        /// label is drawn at - `LeHandle::label_min_size_px()`/
        /// `label_max_size_px()`, the Settings panel's min/max label font
        /// sizes; draw_helpers.hpp's
        /// kMinLabelPixelSize/kMaxLabelPixelSize are the defaults. Compared
        /// in RasterizeBlend2DStage::options_did_change.
        double label_min_size_px = 12.0;
        double label_max_size_px = 24.0;

        /// @brief `LeHandle::ruler_version()` at the time this snapshot
        /// was taken - covers `ruler_polylines_dbu` (bumped only on a
        /// real ruler change: a point added, a ruler finished, rulers
        /// cleared - never on mouse move alone). The live ghost segment
        /// doesn't need its own version here - it's driven by mouse
        /// position/mode, already covered by `mouse_version` above.
        std::uint64_t ruler_version = 0;

        /// @brief Background dbu grid spacing (`LeHandle::
        /// minor_grid_spacing()`/`major_grid_spacing()`) - drawn only for
        /// `top_level` itself (the currently-displayed content, never any
        /// nested placement's own composited image) by
        /// `RasterizeBlend2DStage`, not `ComposeStage` - this is Cold/
        /// Warm-tier design-adjacent content (drawn through the same
        /// per-node dbu-to-pixel transform real geometry uses), not
        /// Hot-tier interactive chrome.
        std::int64_t minor_grid_spacing_dbu = 5;
        std::int64_t major_grid_spacing_dbu = 50;

        /// @brief Where the axis lines cross, in dbu: the point the user
        /// sees as (0, 0) - the database origin, or in a mirrored view the
        /// centre of the view's boundary (snapped_mouse_position's
        /// coordinates). A boundary's centre can fall on a half dbu.
        std::array<double, 2> axis_origin_dbu{0.0, 0.0};

        /// @brief Where the current Abstract's placement point is in its
        /// own coordinates: -`AbstractData::origin` (LEF MACRO ORIGIN, 0 if
        /// unset; `view_options.cpp`'s `view_render_options_for` resolves it).
        /// nullopt when `top_level` isn't an `AbstractId` (a Layout view
        /// has no origin marker). Drawn by
        /// `RasterizeBlend2DStage` alongside the grid
        /// above, for the same "only for top_level itself" reason.
        std::optional<Point> abstract_origin_dbu;

        /// @brief Extensions' overlays (le::ext::OverlayContext), drawn by
        /// `ComposeStage` after the core ones, on the composed view, in
        /// registration order. Each gets the frame's viewport, scale and
        /// size; it maps dbu to pixels as the core overlays do.
        std::vector<std::function<void(BLContext &ctx, const OverlayFrame &frame)>> extension_overlays;
        /// @brief Bumped when an extension asks for its overlays to be
        /// redrawn (its state changed, not the database).
        std::uint64_t extension_overlay_version = 0;
    };
}
