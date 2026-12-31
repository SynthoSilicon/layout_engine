#pragma once

// Helpers the session's translation units (api.cpp, input.cpp,
// selection.cpp, session.cpp, settings.cpp, view_options.cpp) share.
// Each is defined in the TU of its concern. An `_unlocked` helper expects
// the caller to hold the handle's lock already.

#include "le_handle.hpp"
#include "computed_properties.hpp"
#include "views.hpp"

#include "../database/database.hpp"
#include "../database/filter.hpp"
#include "../pipelines/pipeline_options.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace le
{
    struct PlacementMoveTarget; // placement_move.hpp
}

namespace le::api_detail
{
    // --- api.cpp ---

    /// @brief The Technology's dbu per micron; nullopt if none has been read
    /// yet or it has no usable scale.
    std::optional<double> database_units_microns(const le::Root &root);

    /// @brief Microns to dbu, rounded to the nearest dbu.
    int64_t to_dbu(double value_um, double dbu_per_um);

    /// @brief database_units_microns, or 1.0 without a usable Technology.
    double display_dbu_per_um(const le::Root &root);
    /// @brief The scales -filter compares in: microns and the handle's user units.
    le::FilterUnits filter_units(const LeHandle &handle);
    /// @brief `value` as shown: a physical quantity in the handle's user
    /// units, untagged; anything else unchanged.
    le::PropertyValue in_user_units(const LeHandle &handle, le::PropertyValue value);

    /// @brief An undo's or redo's result: whether it replayed anything, or
    /// (logged) how many of its steps couldn't be applied.
    std::expected<bool, std::string> replay_outcome(LeHandle *handle, const le::editing::ReplayResult &result, std::string_view verb);

    /// @brief Parses and validates a -filter expression for `root_class`;
    /// nullopt for an empty one.
    std::expected<std::optional<le::FilterExpr>, std::string> parse_search_filter(const std::string &root_class, const std::string &filter);

    /// @brief The computed-leaf index validate_filter_expr gives a netlist
    /// object's `.full_name`; no extension's list gets this long.
    inline constexpr int kFullNameLeaf = std::numeric_limits<int>::max();

    /// @brief A netlist object's (Instance, Net, Port, Pin, NetBus,
    /// PortBus) name in `occurrence`: its token without the kind. nullopt
    /// for another class or an object that doesn't exist.
    std::optional<PropertyValue> full_name(const LeHandle &handle, const ObjectId &id, const Occurrence &occurrence);

    /// @brief Whether `klass` (a class name) has a `.full_name`.
    bool has_full_name(std::string_view klass);

    /// @brief A Net's properties from its FlatConnectivity, after its
    /// stored ones: `.canonical_net` and `.segments`.
    inline constexpr std::array<std::string_view, 2> kConnectivityProperties{"canonical_net", "segments"};
    inline bool is_connectivity_property(std::string_view name) { return std::ranges::find(kConnectivityProperties, name) != kConnectivityProperties.end(); }
    /// @brief Their computed-leaf indices, as kFullNameLeaf.
    inline constexpr int kCanonicalNetLeaf = kFullNameLeaf - 1;
    inline constexpr int kSegmentsLeaf = kFullNameLeaf - 2;
    /// @brief A Net's `name` (one of kConnectivityProperties) in
    /// `occurrence`; nullopt for another class.
    std::optional<PropertyValue> connectivity_property(const LeHandle &handle, const ObjectId &id, const Occurrence &occurrence, std::string_view name);

    /// @brief evaluate_filter's computed-property values, under the
    /// caller's lock on `handle`.
    struct ComputedLeaves
    {
        const LeHandle &handle;
        /// The occurrence the candidates were reached in; null for none.
        const Occurrence *occurrence = nullptr;

        template <typename IdT>
        std::optional<PropertyValue> operator()(int index, IdT id) const
        {
            const ObjectId object = id;
            if (index == kFullNameLeaf)
                return full_name(handle, object, occurrence ? *occurrence : Occurrence{});
            if (index == kCanonicalNetLeaf || index == kSegmentsLeaf)
            {
                std::optional<PropertyValue> value = connectivity_property(handle, object, occurrence ? *occurrence : Occurrence{},
                                                                           kConnectivityProperties[index == kCanonicalNetLeaf ? 0 : 1]);
                return value && !value->has_value() ? std::nullopt : value;
            }
            const std::vector<ComputedProperty> &list = computed_properties(object.index());
            if (index < 0 || static_cast<size_t>(index) >= list.size())
                return std::nullopt;
            return computed_value(handle, list[static_cast<size_t>(index)], object, occurrence ? *occurrence : Occurrence{});
        }

        /// An object a filter path's hops reached: only `full_name` is read
        /// there, in `reached` (an occurrence reference's on the way), else
        /// in the candidate's.
        template <typename IdT>
        std::optional<PropertyValue> operator()(int index, IdT id, const Occurrence *reached) const
        {
            if constexpr (std::is_constructible_v<ObjectId, IdT>)
            {
                if (index == kFullNameLeaf)
                    return full_name(handle, ObjectId(id), reached ? *reached : occurrence ? *occurrence : Occurrence{});
            }
            return std::nullopt;
        }
    };

    // --- view_options.cpp ---

    /// @brief Rebuilds handle->view_layers for `technology_id`.
    void rebuild_view_layers(LeHandle *handle, le::TechnologyId technology_id);

    /// @brief Rebuilds handle->view_layers if Root has changed since it was
    /// last built.
    void ensure_view_layers_current(LeHandle *handle);

    /// @brief Whether handle->view_layers is up to date, without rebuilding.
    bool view_layers_already_current(const LeHandle *handle);

    /// @brief The Technology's dbu per micron, 0.0 if unavailable.
    double technology_dbu_per_um(const le::Root &root);

    /// @brief A ViewRenderOptions snapshot of the handle's root and view
    /// state, for Renderer::render.
    le::ViewRenderOptions view_render_options_for(const LeHandle *handle);

    void zoom_unlocked(LeHandle *handle, double factor, int32_t x, int32_t y);
    void pan_unlocked(LeHandle *handle, double x_factor, double y_factor);
    /// @brief -1 on an axis the view mirrors, else 1.
    double screen_x_sign(const LeHandle *handle);
    double screen_y_sign(const LeHandle *handle);
    void fit_scene_unlocked(LeHandle *handle, int32_t padding_px);
    /// @brief Does the fit waiting for a viewport (LeHandle::pending_fit), if there is one with room for it.
    void apply_pending_fit_unlocked(LeHandle *handle);
    /// @brief Fits the view to the current selection; a no-op with nothing selected.
    void fit_selected_unlocked(LeHandle *handle, int32_t padding_px);
    /// @brief The dbu point shown to the user as (0, 0).
    std::array<double, 2> display_origin_unlocked(const LeHandle *handle);
    /// @brief Where dbu point `p` is shown to the user, in dbu.
    std::array<double, 2> display_point_unlocked(const LeHandle *handle, le::Point p);

    // --- selection.cpp ---

    /// @brief A selected piece's drawable geometry: its own one-piece Shape,
    /// or for a via or via array, its expanded geometry.
    le::ShapeData drawable_piece(const le::Root &root, const le::ShapeData &data, le::PieceKind kind, size_t index, le::LayoutId layout_id);

    /// @brief Whether a selected rendered object still exists.
    bool rendered_object_exists(const le::Root &root, const le::RenderedObject &object);
    /// @brief Every Shape of a rendered object, merged (vias expanded).
    le::ShapeData rendered_object_geometry(const le::Root &root, const le::RenderedObject &object, le::LayoutId layout_id);
    /// @brief A rendered object's Shapes; empty if it's gone.
    std::vector<le::ShapeId> rendered_object_shapes(const le::Root &root, const le::RenderedObject &object);

    /// @brief One selected object's outline geometry in dbu, for the
    /// selection overlay.
    std::optional<le::ShapeData> resolve_selected_outline(const LeHandle *handle, const LeHandle::SelectedObject &selected, int remaining_depth);

    /// @brief Every PlacementId in the current selection, in selection order.
    std::vector<le::PlacementId> selected_placements_unlocked(const LeHandle *handle);

    /// @brief Whether a selected object is under dbu `p`.
    bool selection_under_point_unlocked(const LeHandle *handle, le::Point p);
    /// @brief mouse_up's selecting click at dbu `p`.
    void click_select_unlocked(LeHandle *handle, le::Point p, const std::vector<LeHandle::SelectedObject> &previous, bool shift);
    /// @brief mouse_up's drag-select, released at pixel (x, y).
    void select_in_abstract_view_unlocked(LeHandle *handle, int32_t x, int32_t y);
    void select_in_layout_view_unlocked(LeHandle *handle, int32_t x, int32_t y);

    // --- input.cpp ---

    /// @brief Where each of `placements` would land for a Placement Move by
    /// `raw_delta` right now.
    std::vector<le::PlacementMoveTarget> plan_moving_placements_unlocked(const LeHandle *handle, const std::vector<le::PlacementId> &placements, le::Point raw_delta);

    /// @brief Whether Move snaps a `kind` piece on its own rather than by the
    /// shared user-grid delta.
    bool snaps_individually_when_moved(le::PieceKind kind);

    /// @brief The delta each moving piece moves by right now; nullopt until
    /// anchored.
    std::optional<std::vector<le::Point>> moving_piece_deltas_unlocked(const LeHandle *handle);

    // One Shape or Wire a resize changes - the grabbed piece's own, plus
    // (for a path segment) any sibling whose runs follow its endpoints -
    // and the changed pieces' geometry, for the ghost.
    struct ResizeEdit
    {
        le::GeometryId owner;
        le::ShapeData before;
        le::ShapeData after;
        std::vector<le::ShapeData> ghost_pieces;
    };

    /// @brief Every Shape the current Resize grab would change if committed
    /// at dbu `current`.
    std::vector<ResizeEdit> plan_resize_unlocked(const LeHandle *handle, le::Point current);

    /// @brief Re-snapshots an armed Move's ghost geometry after undo/redo.
    void refresh_armed_move_geometry_unlocked(LeHandle *handle);

    // --- session.cpp ---

    /// @brief The session saved beside the database (a .led file's SESS
    /// chunk), as JSON.
    std::string session_to_json(const LeHandle *handle);

    /// @brief Applies a saved session; `path` is for messages.
    void apply_session_json(LeHandle *handle, const std::string &text, const std::string &path);

    // --- settings.cpp ---

    /// @brief Applies grid spacing (um) a settings file set before a
    /// Technology existed to convert it.
    void apply_pending_grid_um_unlocked(LeHandle *handle);

    // Unsaved-changes checks - see LeHandle::saved_mutation_version.
    std::string settings_snapshot(const LeHandle *handle);
    bool has_unsaved_database_unlocked(const LeHandle *handle);
    bool has_unsaved_settings_unlocked(const LeHandle *handle);

    // A read (LEF/DEF/Verilog) or link can fill in settings (grid spacing in
    // um) without the user changing any: settings clean before it stay
    // clean after it. Construct before; after a successful read commit(),
    // which leaves the design it read unsaved until write_db writes it;
    // after a failed one commit_failed(), which also keeps a clean design
    // clean - a failed read rolls back everything it added (ReadRollback).
    class CleanAcrossRead
    {
    public:
        explicit CleanAcrossRead(const LeHandle *handle)
            : database_clean_(!has_unsaved_database_unlocked(handle)), settings_clean_(!has_unsaved_settings_unlocked(handle)) {}

        void commit(LeHandle *handle) const
        {
            if (settings_clean_)
                handle->saved_settings_json = settings_snapshot(handle);
        }

        void commit_failed(LeHandle *handle) const
        {
            commit(handle);
            if (database_clean_)
                handle->saved_mutation_version = handle->root.mutation_version();
        }

    private:
        bool database_clean_;
        bool settings_clean_;
    };

    /// @brief Opens a scope on handle's undo step
    /// (CommandHistory::open_scope), holding renders if it opens the step.
    /// The caller holds the exclusive lock.
    editing::StepScope open_step_scope(LeHandle &handle, const std::string &label, bool recalled);
    /// @brief Closes `scope` (CommandHistory::close_scope), releasing
    /// renders if it opened the step, and logs as `verb`'s any step that
    /// couldn't be rolled back. The caller holds the exclusive lock.
    void close_step_scope(LeHandle &handle, const editing::StepScope &scope, bool succeeded, std::string_view verb);

    // An edit's own undo step - unless one is already open (a typed Tcl
    // command, a Transaction), which it then joins with a savepoint. If
    // fail() is called, its edits are rolled back when it ends. The caller
    // holds the exclusive lock.
    class OwnStep
    {
    public:
        OwnStep(LeHandle &handle, const char *label) : handle_(handle), label_(label), scope_(handle.command_history.open_scope(label)) {}
        ~OwnStep() { close(); }
        OwnStep(const OwnStep &) = delete;
        OwnStep &operator=(const OwnStep &) = delete;

        void fail() { succeeded_ = false; }

    private:
        void close();

        LeHandle &handle_;
        const char *label_;
        editing::StepScope scope_;
        bool succeeded_ = true;
    };
}
