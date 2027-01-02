#pragma once


#include "../core/flightline_index.hpp"
#include "../core/object_filters.hpp"
#include "../core/session_types.hpp"
#include "interaction_types.hpp"
#include "shape_resize.hpp"
#include "../database/database.hpp"
#include "../database/flat_connectivity.hpp"
#include "../database/wire_helpers.hpp"
#include "../editing/editing.hpp"
#include "../pipelines/pipeline_options.hpp"
#include "../pipelines/view_style.hpp"
#include "../liberty/compiled.hpp"
#include "../schematic/cell_logic.hpp"
#include "../schematic/collapse.hpp"
#include "../schematic/contents.hpp"

#include <oneapi/tbb/global_control.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace le
{
    class ViewRenderPipeline;
}

// The definition behind the opaque LeHandle that le::Session owns. Owns
// everything needed to load a design and render it: the pipelines
// module's ViewRenderPipeline (one per handle, not one per render, so its
// MemoizingStage caching works across renders) plus every piece of
// per-handle mutable view/interaction state (current Abstract/Layout, pan/
// zoom, layer visibility, selection, rulers, Move-drag state, interaction
// mode). `le::Root`/`le::ViewLayerSet` are separate members (the
// persistent database and its rendering-layer view respectively) - this
// struct owns the mutable *view* of them, not their own content. That
// state is grouped by concern in private structs (view_, interaction_,
// selection_, settings_) behind the methods below. It has its own header
// so `api/tests/le_handle_test.cpp` can construct and exercise it directly.
//
// `mutex_` exists because the handle is used from more than one thread:
// the GUI's background render thread renders (Renderer::render, which
// can run for seconds on a large design), while the GUI's main thread and
// the Tcl console thread both reach the same Root and view state through
// views.
//
// A std::shared_mutex, not a plain std::mutex - a render and every
// ReadView take it shared. A render mutates only view_render_pipeline,
// which it guards with render_mutex_, taken first: the GUI render thread
// and the Tcl thread (dump_png) can both render. So the GUI's per-frame
// panel reads run concurrently with an in-progress render instead of
// blocking behind it for however long it takes. Everything that mutates
// handle or Root state - a WriteView, Transaction or typed command - takes
// it exclusive, so a real edit waits for an in-progress
// render to finish rather than racing it.
//
// ensure_view_layers_current() looks read-only but rebuilds view_layers
// when it is stale: it checks under a shared lock first and escalates to
// a brief unique_lock only right after a real edit.
struct LeHandle
{
    // Defined in renderer.cpp, where ViewRenderPipeline is complete.
    LeHandle();
    ~LeHandle();

    le::Root root;
    le::ViewLayerSet view_layers;

    // Flightlines - view_options.cpp's
    // flightlines_for fills this from Renderer::render's
    // shared-lock read path, hence `mutable` plus its own mutex. Two
    // levels: the whole-Layout net endpoint index is rebuilt only when
    // Root mutates (or the Layout changes); the lines themselves also on
    // a selection change. `version` is ViewRenderOptions::flightline_version.
    struct FlightlineCache
    {
        std::mutex mutex;
        bool index_valid = false;
        uint64_t index_mutation_version = 0;
        le::LayoutId index_layout;
        le::NetEndpointIndex index;
        bool lines_valid = false;
        uint64_t lines_mutation_version = 0;
        uint64_t lines_selection_version = 0;
        int lines_max_fanout = 0;
        le::LayoutId lines_layout;
        std::vector<le::Flightline> lines;
        uint64_t version = 0;
    };
    mutable FlightlineCache flightline_cache;
    // How many Layout-view selections were answered from the render tree
    // (selection.cpp's layout_candidates) rather than a whole-Layout scan - for
    // tests. Only touched under the handle's write lock.
    mutable std::uint64_t render_tree_selections = 0;
    // root.mutation_version() as of the most recent view_layers rebuild -
    // see view_options.cpp's ensure_view_layers_current() (view_layers must be
    // rebuilt after any technology change, e.g. a plain create_layer
    // call, not only after read_lef).
    // UINT64_MAX (never a real mutation_version(), which starts at 0 and
    // only increases) rather than 0, so "never built yet" can't
    // accidentally alias a real, already-current version.
    uint64_t view_layers_built_at_version = UINT64_MAX;

    // Blend2D-backed. Text (Shape.texts - both terminal/route labels and
    // truncated, bottom-
    // left-anchored placement-name labels) is drawn via a monospace font
    // (rasterize_blend2d_stage.hpp).
    // Behind a pointer because view_render_pipeline.hpp brings in the oneTBB
    // flow graph, Blend2D and Boost.Geometry, which nearly every api file
    // would then compile. Never null.
    std::unique_ptr<le::ViewRenderPipeline> view_render_pipeline;
    // Held for a whole Renderer::render call, before mutex_: the
    // pipeline's stages and flow graph can't run on two threads at once.
    // Nothing that holds mutex_ renders, so the order can't invert.
    std::mutex render_mutex_;

    // Undo/redo stack + command-recall log - every generated
    // le::edit create/update/delete records itself into whatever
    // transaction is currently recording (see
    // command_history.is_recording()); a labelled WriteView, a
    // Transaction, Move (mouse_up's Edit-mode branch) and le_repl_eval
    // (the Tcl-side wrapper every typed console command goes through)
    // bracket one with begin()/end().
    le::editing::CommandHistory command_history{root};
    std::shared_mutex mutex_;
    // Extensions' per-handle state (le::ext::ExtensionContext::data<T>()),
    // keyed by extension name and type. State lives here, not in globals,
    // because le_shell and the le_tcl module each link their own copy of
    // every extension. extension_data_mutex guards the map, so a lookup
    // never waits on a render; each slot's own mutex is with_data<T>()'s.
    // Node-based, so a slot (and its mutex) never moves.
    struct ExtensionDataSlot
    {
        std::shared_ptr<void> value;
        std::mutex mutex;
    };
    std::mutex extension_data_mutex;
    std::unordered_map<std::string, ExtensionDataSlot> extension_data;

    // Extensions' mutation listeners (le::ext::Registry::
    // add_mutation_listener), called by dispatch_mutation_listeners after a
    // write lock is released. One thread dispatches at a time (`mutex`, on
    // `thread`); another thread's change meanwhile sets `pending`, which
    // the dispatching thread loops on. `delivered` is the change-log
    // sequence listeners have been told up to (under `mutex`);
    // `own_changes` the [begin, end) sequences listeners made themselves,
    // left out of the next event, and `replays` those an undo, a redo
    // or a rollback made, delivered with MutationEvent::replay set (both
    // under mutex_). `edited` is the sequence after the last edit that
    // wasn't a listener's, `told` the one listeners have finished being told
    // up to, so edits are waiting while edited > told: read without a lock
    // by le::ext::deliver_waiting_edits.
    // A dispatch reopens the step that made the changes it delivers
    // (CommandHistory::resume_last), so listeners' edits join it.
    struct MutationDispatch
    {
        std::mutex mutex;
        std::atomic<bool> pending{false};
        std::atomic<std::thread::id> thread{};
        uint64_t delivered = 0;
        std::atomic<uint64_t> edited{0};
        std::atomic<uint64_t> told{0};
        std::vector<std::pair<uint64_t, uint64_t>> own_changes;
        std::vector<std::pair<uint64_t, uint64_t>> replays;
    } mutation_dispatch;

    // Called under mutex_ as a write lock ends: the change-log sequences
    // from `begin` on were made on this thread, so if a listener is being
    // called on it they are that listener's own.
    void note_write_finished(uint64_t begin)
    {
        const uint64_t end = root.change_log().end_sequence();
        if (end == begin)
            return;
        if (mutation_dispatch.thread.load(std::memory_order_relaxed) == std::this_thread::get_id())
            mutation_dispatch.own_changes.emplace_back(begin, end);
        else
            mutation_dispatch.edited.store(end);
        patch_connectivity();
    }

    // Brings each cached connectivity nobody else holds up to date with
    // the change log, under mutex_ held exclusively, so the log can't
    // move past it between reads.
    void patch_connectivity();

    // Whether Renderer::render is currently doing real work on this
    // handle, for a caller (the GUI's "rendering..." indicator) that
    // wants to know without blocking behind the render itself. Deliberately a plain
    // std::atomic<bool>, read/written with no lock - Renderer::is_rendering()
    // must NOT take mutex_ (that's the exact mutex the render itself
    // holds for its own entire duration - see mutex_'s own doc comment -
    // so a lock-taking getter would just block until the render it's
    // reporting on already finished, defeating the whole point). Safe
    // without one: only Renderer::render writes it, under
    // render_mutex_, so there is one writer at a time; a plain atomic is
    // exactly the right tool for "one writer under a different lock,
    // arbitrary lock-free readers".
    std::atomic<bool> is_rendering_{false};

    // Event-driven render wake-up: a render thread calls
    // Renderer::wait_until_needed (views.hpp) rather than polling on
    // a fixed sleep interval (which burns CPU at idle and needs
    // machine-specific tuning). It blocks with zero CPU cost until
    // render_needed_ is true, then clears it and returns.
    // render_needed_ is a level, not an edge - notify_render_needed() only
    // ever sets it (never toggles/clears it itself), and a waiter only
    // ever clears it right before acting on it, under the same
    // render_needed_mutex_ - so a notify that arrives before anyone is
    // waiting yet (e.g. the very first set_viewport_size call, before
    // le_gui.cpp has even spawned the render thread) is never lost, and
    // several notifies arriving while the render thread is still busy on
    // a previous render coalesce into exactly one more render afterward
    // (view_render_options_for reads live handle state at call time, not
    // a queued snapshot, so that one extra render already reflects every
    // intervening change - nothing further to replay). A plain
    // std::mutex/std::condition_variable pair, not lock-free like
    // is_rendering_/gui_show_requested_ above - a real block/wake (not
    // just a flag a poller happens to notice) needs a condvar to wait on,
    // not another atomic.
    std::mutex render_needed_mutex_;
    std::condition_variable render_needed_cv_;
    bool render_needed_ = false;
    // Set between begin_command and end_command: a Tcl command
    // (e.g. a loop of deletes) renders once when it ends, not after each
    // mutation it makes. Written under render_needed_mutex_; read
    // lock-free by renders_held().
    std::atomic<bool> renders_held_{false};
    // The thread running that command, or none: the one whose reads
    // deliver waiting edits to mutation listeners before it ends.
    std::atomic<std::thread::id> renders_held_by_{};
    // Set by cancel_render_wait; wakes a waiter even while renders are
    // held, so window teardown never waits on a command that won't end
    // (a typed `exit` never reaches end_command). Under
    // render_needed_mutex_.
    bool render_wait_cancelled_ = false;

    // Called as every exclusive lock is released (WriteView's and
    // Transaction's, views.cpp) - every
    // std::unique_lock<std::shared_mutex> acquisition on mutex_ is, by
    // that mutex's own doc comment above, always a real mutation, so
    // notifying unconditionally on release, from one single mechanical
    // wrapper type, is what guarantees no future mutating call site can
    // forget to trigger a re-render the way a hand-picked list of
    // version-counter bump sites could (root_mutation_version_,
    // viewport_version_, selection_version_, mouse_version_,
    // ruler_version_, visibility_version_ are bumped from well over a
    // dozen separate call sites across this file alone). Over-notifying
    // for a unique_lock that didn't actually change anything rendering
    // cares about is harmless - Renderer::wait_until_needed's own caller
    // (render_thread_loop, le_gui.cpp) just calls Renderer::render
    // once, which cheaply no-ops via ViewRenderPipeline::would_recompute()
    // when nothing relevant changed (view_render_pipeline.hpp's own
    // run() doc comment).
    void notify_render_needed()
    {
        {
            std::lock_guard<std::mutex> lock(render_needed_mutex_);
            render_needed_ = true;
        }
        render_needed_cv_.notify_one();
    }

    // Blocks the calling thread (le_gui.cpp's own render thread) until
    // notify_render_needed() has been called at least once since the
    // last time this returned. No timeout, no polling - see
    // render_needed_'s own doc comment above for why a lost-wakeup can't
    // happen here.
    void wait_for_render_needed()
    {
        std::unique_lock<std::mutex> lock(render_needed_mutex_);
        render_needed_cv_.wait(lock, [this]
                               { return render_wait_cancelled_ || (render_needed_ && !renders_held_); });
        if (render_wait_cancelled_)
            render_wait_cancelled_ = false;
        else
            render_needed_ = false;
    }

    // Wakes wait_for_render_needed() even while renders are held. A level,
    // like render_needed_: a cancel before anyone waits isn't lost.
    void cancel_render_wait()
    {
        {
            std::lock_guard<std::mutex> lock(render_needed_mutex_);
            render_wait_cancelled_ = true;
        }
        render_needed_cv_.notify_all();
    }

    // Defers wait_for_render_needed() until release_renders(); mutations
    // in between still mark a render as needed.
    void hold_renders()
    {
        std::lock_guard<std::mutex> lock(render_needed_mutex_);
        renders_held_ = true;
        renders_held_by_ = std::this_thread::get_id();
    }

    void release_renders()
    {
        {
            std::lock_guard<std::mutex> lock(render_needed_mutex_);
            renders_held_ = false;
            renders_held_by_ = std::thread::id{};
        }
        render_needed_cv_.notify_one();
    }

    bool renders_held() const { return renders_held_.load(std::memory_order_relaxed); }
    bool renders_held_by_this_thread() const { return renders_held_by_.load(std::memory_order_relaxed) == std::this_thread::get_id(); }

    // Process-wide cap on how many threads
    // oneTBB's default arena may use for this handle's pipeline flow
    // graph (ViewRenderPipeline, plus any stage-internal parallelism) -
    // all of it runs on the SAME implicit default TBB arena unless told
    // otherwise, so one process-wide
    // oneapi::tbb::global_control is enough to cap every one of them
    // without threading a reference through each pipeline). global_control
    // has no setter of its own - only construction/destruction sets its
    // limit for as long as it's alive - so set_max_concurrency
    // destroys and reconstructs this in place under a new limit rather
    // than mutating it; std::optional makes that destroy-then-reconstruct
    // possible. max_concurrency_ mirrors the limit currently in effect so
    // max_concurrency() doesn't need to ask oneapi::tbb::global_control
    // (which has no public getter) what it's currently set to. Defaults
    // to 8.
    int32_t max_concurrency_ = 8;
    std::optional<oneapi::tbb::global_control> concurrency_control_{
        std::in_place, oneapi::tbb::global_control::max_allowed_parallelism, 8};
    // Sets both of the above and Blend2D's render threads (renderer.cpp).
    void apply_max_concurrency(int32_t threads);

    // A Tcl console's own `show_gui` command sets this to signal the process's dedicated
    // GUI-owning thread (see src/gui/le_gui.hpp) that it should open its
    // window now, then returns immediately so the console prompt keeps
    // working - the console thread and the GUI thread are two different
    // OS threads sharing this same LeHandle, like the split is_rendering_
    // above documents. Same reasoning for staying a
    // lock-free std::atomic<bool>, test-and-cleared by
    // take_show_gui_request rather than read via a separate getter -
    // a request is a one-shot edge, not a level, so whichever thread
    // observes it first (there's only ever one GUI-thread reader) should
    // consume it, not leave it for a second poll to see stale.
    std::atomic<bool> gui_show_requested_{false};
    // `close_gui`'s request - same
    // one-shot, test-and-cleared shape as gui_show_requested_ above.
    std::atomic<bool> gui_close_requested_{false};

    // GUI components (src/gui/components/) mutate state two different
    // ways: a direct le_* call (mouse pan/zoom/select/move - the right
    // choice for anything needing per-frame responsiveness), or - for
    // actions that should appear in the command history (layer/purpose
    // visibility+selectability, hierarchy depth) - a *queued* Tcl command
    // string, so the action leaves the same command-history trail a typed
    // command would. The GUI thread has no Tcl interpreter of
    // its own to evaluate one directly (src/gui/ deliberately has no
    // Tcl/SWIG dependency - see le_gui.hpp's own doc comment), so it can
    // only leave the command here for whichever thread *does* own one -
    // le_shell.cpp's own console thread, which polls for it while
    // waiting for input (run_queued_requests) - to pick up and evaluate through
    // le_repl_eval shortly after, same as it would a typed line. A real
    // mutex (not lock-free, unlike is_rendering_/gui_show_requested_
    // above) since this is a genuine multi-item FIFO, not a single flag/
    // bit; contention is a non-issue (pushed only on a user click,
    // popped only a few times a second at most).
    std::mutex pending_tcl_commands_mutex_;
    std::deque<std::string> pending_tcl_commands_;

    // === Per-handle view/interaction state ===
    //
    // Selection entries (le::ShapePiece, le::SelectedObject): one per
    // clicked or dragged piece, or per whole Row/Placement/Region/rendered
    // object.
    using ShapePiece = le::ShapePiece;
    using SelectedObject = le::SelectedObject;

        // --- Currently displayed Abstract ---
        // Switching Abstracts clears selection and rulers - selection
        // holds ShapeId values scoped to whichever Abstract they were
        // selected in (they're plain
        // {index,generation} pool handles, not namespaced by Abstract),
        // so leaving them set after switching risks a stale reference
        // that, at best, matches nothing in the new Abstract (id from the
        // old one simply isn't present) and at worst - since Terminals/
        // Obstructions across all Abstracts share the same underlying
        // Pool - happens to collide with an unrelated object's reused
        // pool slot in the new one, highlighting/selecting the wrong
        // shape entirely. Rulers are plain dbu
        // Points with no Abstract scoping at all - left uncleared they'd
        // just go on being drawn, at the same raw coordinates, over
        // whatever design happens to occupy that part of the new
        // Abstract's own unrelated coordinate space. A no-op (no clear,
        // no version bumps) if `id` is the same Abstract already
        // displayed.
        void set_current_abstract(le::AbstractId id)
        {
            if (id == view_.current_abstract)
                return;

            view_.current_abstract = id;
            clear_selection();
            clear_rulers();
            end_move(); // its pieces are the view's that just closed
            end_resize();
        }
        le::AbstractId current_abstract() const { return view_.current_abstract; }

        // --- Currently displayed Layout ---
        // A second, independent "current view" tracker mirroring
        // view_.current_abstract's own shape exactly (same selection/
        // ruler-clearing reasoning applies). Deliberately NOT the same
        // field as this handle's own
        // current_layout_id (below) - that one is the generated TCL
        // surface's own default-scope tracker (what get_rows/get_placements/
        // etc. read), a genuinely separate concept from this GUI-rendering
        // one - two trackers, moved together by whichever api.cpp caller
        // changes the view, see that field's own comment for the full
        // reasoning, which applies here unchanged.
        void set_current_layout(le::LayoutId id)
        {
            if (id == view_.current_layout)
                return;

            view_.current_layout = id;
            clear_selection();
            clear_rulers();
            end_move(); // its pieces are the view's that just closed
            end_resize();
        }
        le::LayoutId current_layout() const { return view_.current_layout; }

        // --- Flightline fanout limit ---
        // A net with more than this many endpoints besides the selected
        // pin (a high-fanout clock/reset net) draws no flightlines; 0 means
        // no limit. Negative values are ignored, like set_hierarchy_depth.
        // Part of view_options.cpp's flightline cache key, so a change redraws.
        void set_flightline_max_fanout(int max_fanout)
        {
            if (max_fanout >= 0)
                settings_.flightline_max_fanout = max_fanout;
        }
        int flightline_max_fanout() const { return settings_.flightline_max_fanout; }

        // --- Hierarchy depth ---
        // How many further levels of Placement -> Design a Layout view
        // recurses into before falling back to a placed instance's own
        // Abstract - see HierarchyResolverStage's own doc comment for the
        // exact recursion rule. 0 (the default) means
        // every placement falls back straight to its Abstract - the
        // cheapest, always-safe starting point for a freshly opened
        // Layout view. Negative values are rejected (same "ignore invalid
        // values" convention as set_scale below) rather than silently
        // clamped, so a caller passing a bad value finds out via its own
        // return value staying unchanged, not a silently-different one.
        void set_hierarchy_depth(int depth)
        {
            if (depth < 0 || depth == view_.hierarchy_depth)
                return;

            view_.hierarchy_depth = depth;
            ++view_.hierarchy_version;
        }
        int hierarchy_depth() const { return view_.hierarchy_depth; }
        uint64_t hierarchy_version() const { return view_.hierarchy_version; }

        // --- Viewport transform: pixel = (dbu - pan) * scale ---
        // pan/scale/viewport_size each bump viewport_version() - a cheap
        // change signal for callers (e.g. PipelineCache) that would
        // otherwise need to snapshot and compare these fields by value.
        void set_pan(le::Point pan)
        {
            view_.pan = pan;
            ++view_.viewport_version;
        }
        le::Point pan() const { return view_.pan; }

        // Ignores non-positive values (keeps the last valid scale) rather
        // than let a bad zoom value from a caller divide-by-zero downstream
        // (e.g. the pipeline's `1px / scale` sub-pixel threshold).
        void set_scale(double pixels_per_dbu)
        {
            if (pixels_per_dbu > 0.0)
            {
                view_.scale = pixels_per_dbu;
                ++view_.viewport_version;
            }
        }
        double scale() const { return view_.scale; }

        void set_viewport_size(int width_px, int height_px)
        {
            view_.viewport_width_px = std::clamp(width_px, 0, le::kMaxImageDimensionPx);
            view_.viewport_height_px = std::clamp(height_px, 0, le::kMaxImageDimensionPx);
            ++view_.viewport_version;
        }
        int viewport_width_px() const { return view_.viewport_width_px; }
        int viewport_height_px() const { return view_.viewport_height_px; }

        // How the view is mirrored on screen (set_view_flip). Pan and
        // scale describe the unmirrored view; only the screen mapping
        // changes.
        le::ViewFlip view_flip() const { return view_.view_flip; }
        void set_view_flip(le::ViewFlip flip) { view_.view_flip = flip; }

        // Undoes the view's mirror on a screen pixel coordinate (top-left
        // origin, y down): where that pixel would be in the unmirrored view.
        std::array<double, 2> unmirrored_pixel(double x_px, double y_px) const
        {
            if (view_.view_flip == le::ViewFlip::HORIZONTAL)
                x_px = static_cast<double>(view_.viewport_width_px) - x_px;
            else if (view_.view_flip == le::ViewFlip::VERTICAL)
                y_px = static_cast<double>(view_.viewport_height_px) - y_px;
            return {x_px, y_px};
        }

        // Monotonic counter bumped by any of the three setters above -
        // cheap for a caller to compare instead of snapshotting pan/scale/
        // viewport size by value.
        uint64_t viewport_version() const { return view_.viewport_version; }

        // A fit asked for while the viewport had no room for it, as when a
        // design is opened before there is a window: le::edit's
        // set_viewport_size does it once there is. Another fit or a restored
        // session replaces it; zoom and pan, which mean nothing without a
        // viewport, don't.
        struct PendingFit
        {
            std::optional<le::Rect> area; // nullopt: the open view's boundary, as it is by then
            int64_t padding_px = 0;
        };
        const std::optional<PendingFit> &pending_fit() const { return view_.pending_fit; }
        void set_pending_fit(std::optional<PendingFit> fit) { view_.pending_fit = fit; }
        bool viewport_has_room(int64_t padding_px) const
        {
            const int64_t padding = std::max<int64_t>(0, 2 * padding_px);
            return view_.viewport_width_px > padding && view_.viewport_height_px > padding;
        }

        // Fits `bbox` into the current viewport (already set via
        // set_viewport_size) with `padding_px` of margin on every side:
        // uniform scale (no stretch, bounded by whichever axis is tighter)
        // and pan centering the content. Falls back to scale 1.0 / pan
        // (0, 0) if bbox is nullopt (nothing to fit, e.g. an empty
        // Abstract) or the viewport has no room inside the padding, rather
        // than dividing by zero. With no room the fit also stays pending
        // (pending_fit), for when the viewport gets a size.
        void fit_to_content(std::optional<le::Rect> bbox, int64_t padding_px)
        {
            const bool has_room = viewport_has_room(padding_px);
            view_.pending_fit.reset();
            if (!has_room && bbox)
                view_.pending_fit = PendingFit{.area = bbox, .padding_px = padding_px};
            if (!bbox || !has_room)
            {
                set_scale(1.0);
                set_pan(le::Point{0, 0});
                return;
            }

            const double content_width = static_cast<double>(bbox->ur.x - bbox->ll.x);
            const double content_height = static_cast<double>(bbox->ur.y - bbox->ll.y);
            const double usable_width_px = view_.viewport_width_px - 2 * padding_px;
            const double usable_height_px = view_.viewport_height_px - 2 * padding_px;

            // Each axis's own limit on scale, skipped (treated as
            // unbounded) when that axis's content span is zero - a
            // degenerate single-line/point bbox shouldn't force scale to
            // infinity via a divide-by-zero.
            const double scale_x = content_width > 0 ? usable_width_px / content_width : std::numeric_limits<double>::infinity();
            const double scale_y = content_height > 0 ? usable_height_px / content_height : std::numeric_limits<double>::infinity();
            double scale = std::min(scale_x, scale_y);
            if (!std::isfinite(scale) || scale <= 0.0)
                scale = 1.0;

            // The rasterizer's pixel transform maps (dbu - pan) * scale to pixel
            // space, i.e. pan is the dbu point that lands at pixel (0, 0) -
            // not the viewport center. To center the content, pan is offset
            // from the bbox's own lower-left corner by half of the leftover
            // (non-content) space on each axis - using the full viewport
            // size here (not the padding-reduced usable size), since
            // padding is symmetric and cancels out of the centering offset.
            const int64_t pan_x = bbox->ll.x - static_cast<int64_t>((view_.viewport_width_px / scale - content_width) / 2.0);
            const int64_t pan_y = bbox->ll.y - static_cast<int64_t>((view_.viewport_height_px / scale - content_height) / 2.0);

            set_scale(scale);
            set_pan(le::Point{pan_x, pan_y});
        }

        // --- Grid spacing (dbu) ---
        // Defaults assume the common "1 dbu = 1nm" convention (i.e. a
        // Technology declared with DATABASE MICRONS 1000, which most real
        // PDKs use) - 5 and 50 dbu then read as the requested 5nm minor /
        // 50nm major defaults. Not otherwise unit-aware (this handle has
        // no Technology reference to convert against) - a caller on a
        // Technology with different units should set explicit dbu values.
        // Non-positive values are rejected (keeps the last valid spacing),
        // same guard as set_scale, and setters bump visibility_version()
        // since the grid is part of the rendered picture
        // (RasterizeBlend2DStage's draw_grid_blend2d) - unlike layer
        // selectability below, this
        // does need to invalidate the render cache.
        void set_minor_grid_spacing(int64_t dbu)
        {
            if (dbu > 0)
            {
                settings_.minor_grid_spacing = dbu;
                ++view_.visibility_version;
            }
        }
        int64_t minor_grid_spacing() const { return settings_.minor_grid_spacing; }

        void set_major_grid_spacing(int64_t dbu)
        {
            if (dbu > 0)
            {
                settings_.major_grid_spacing = dbu;
                ++view_.visibility_version;
            }
        }
        int64_t major_grid_spacing() const { return settings_.major_grid_spacing; }

        // --- Mouse position (screen pixels) + grid-snapped dbu position ---
        // Set by the frontend on every pointer move (see set_mouse_position)
        // - screen/image pixel space (top-left origin, y down, matching
        // Renderer::render()'s output and zoom's x/y), not the
        // rasterizer's pre-Y-flip pixel space. Deliberately its own
        // version counter, not visibility_version - a mouse move must not
        // invalidate the expensive, design-sized rasterized images; only
        // ComposeStage's cheap overlay pass redraws.
        // Dedups (only bumps interaction_.mouse_version on an actual change) the same
        // way set_ruler_free_form's own comment describes - le_gui.cpp's
        // own forward_mouse_input calls this unconditionally every single
        // GUI frame the mouse merely sits over the layout view, not only
        // on an actual move (ImGui reports the same MousePos every frame
        // between real OS pointer events). Without this dedup, a
        // perfectly still mouse would wake the event-driven render thread
        // (le_gui.cpp) and recompute every frame forever.
        void set_mouse_position(int32_t x_px, int32_t y_px)
        {
            if (interaction_.has_mouse_position && interaction_.mouse_x_px == x_px && interaction_.mouse_y_px == y_px)
                return;
            interaction_.mouse_x_px = x_px;
            interaction_.mouse_y_px = y_px;
            interaction_.has_mouse_position = true;
            ++interaction_.mouse_version;
        }

        // Call when the pointer leaves the viewport (or before the first
        // pointer event) so the cursor overlay stops showing a stale
        // position rather than sticking at the last-known one.
        void clear_mouse_position()
        {
            if (interaction_.has_mouse_position)
            {
                interaction_.has_mouse_position = false;
                ++interaction_.mouse_version;
            }
        }

        bool has_mouse_position() const { return interaction_.has_mouse_position; }
        uint64_t mouse_version() const { return interaction_.mouse_version; }

        // The raw stored pixel position (screen/image space - see
        // set_mouse_position) - 0/0 if has_mouse_position() is false.
        // Exposed for callers that need the pixel coordinate itself, not
        // just its dbu equivalent (mouse_dbu_position) - e.g. a
        // keyboard-triggered zoom (key_down's Key::ZOOM) anchored at
        // "wherever the mouse currently is", the same anchor semantics
        // zoom's own x/y parameter already has.
        int32_t mouse_x_px() const { return interaction_.mouse_x_px; }
        int32_t mouse_y_px() const { return interaction_.mouse_y_px; }

        // Converts a screen/image pixel coordinate (top-left origin, y
        // down - same convention as set_mouse_position) to dbu space,
        // undoing the rasterizer's Y-flip the same way zoom's own
        // pixel->dbu conversion does - pan/scale describe the pre-flip
        // transform while a screen pixel coordinate is post-flip. view_.scale
        // is always positive by construction
        // (set_scale rejects non-positive values), so no divide-by-zero
        // guard is needed here. Shared by mouse_dbu_position() (the
        // currently stored mouse position) and click/drag-select
        // handling (an arbitrary x/y from a mouse-down/up event, not
        // necessarily the currently stored position - see
        // mouse_down/mouse_up).
        le::Point pixel_to_dbu(int32_t x_px, int32_t y_px) const
        {
            const auto [x, y] = unmirrored_pixel(x_px, y_px);
            const double dbu_x = static_cast<double>(view_.pan.x) + x / view_.scale;
            const double dbu_y = static_cast<double>(view_.pan.y) + (static_cast<double>(view_.viewport_height_px) - y) / view_.scale;
            return le::Point{static_cast<int64_t>(dbu_x), static_cast<int64_t>(dbu_y)};
        }

        // The dbu point currently under the mouse - nullopt if no position
        // has been set yet (see has_mouse_position).
        std::optional<le::Point> mouse_dbu_position() const
        {
            if (!interaction_.has_mouse_position)
                return std::nullopt;

            return pixel_to_dbu(interaction_.mouse_x_px, interaction_.mouse_y_px);
        }

        // mouse_dbu_position() rounded to the nearest multiple of the
        // minor grid spacing (round-to-nearest, not truncation - a mouse
        // position exactly between two grid points snaps to whichever the
        // division rounds to). nullopt under the same conditions as
        // mouse_dbu_position().
        std::optional<le::Point> snapped_mouse_position() const
        {
            const std::optional<le::Point> dbu = mouse_dbu_position();
            if (!dbu)
                return std::nullopt;

            auto snap = [spacing = settings_.minor_grid_spacing](int64_t v)
            {
                return static_cast<int64_t>(std::llround(static_cast<double>(v) / static_cast<double>(spacing))) * spacing;
            };
            return le::Point{snap(dbu->x), snap(dbu->y)};
        }

        // --- Drag-select / drag-zoom gesture ---
        // Which high-level action a drag gesture should perform once it
        // ends - this handle itself doesn't interpret this, it's purely a
        // label the caller (mouse_down/zoom_drag_down, and later
        // mouse_up) attaches to and reads back, so the same rubber-band
        // machinery below serves both left-button drag-select and
        // right-button drag-zoom without duplicating it.
        enum class DragKind
        {
            SELECT,
            ZOOM,
        };

        // Tracks a mouse-down-to-mouse-up rubber-band gesture in screen
        // pixels (top-left origin, y down - same convention as
        // set_mouse_position). The frontend calls begin_drag on
        // mouse-down and end_drag on mouse-up (see mouse_down/
        // mouse_up), which decide there whether the gesture was a
        // plain click or an actual drag (by comparing the down/up pixel
        // distance against a small threshold) and perform the
        // corresponding action - this handle itself doesn't know which
        // interpretation applies, it just tracks the raw gesture state
        // (plus which `kind` was requested) and derives drag_rect_dbu()
        // from it plus the current mouse position. `kind` defaults to
        // SELECT so the existing mouse_down call site (left-button
        // drag-select) needs no change.
        void begin_drag(int32_t x_px, int32_t y_px, DragKind kind = DragKind::SELECT)
        {
            interaction_.dragging = true;
            interaction_.drag_start_x_px = x_px;
            interaction_.drag_start_y_px = y_px;
            interaction_.drag_kind = kind;
            ++interaction_.mouse_version; // so the drag-rect overlay (ComposeStage) starts showing immediately
        }

        void end_drag()
        {
            interaction_.dragging = false;
            ++interaction_.mouse_version; // so the drag-rect overlay stops showing
        }

        bool is_dragging() const { return interaction_.dragging; }
        DragKind drag_kind() const { return interaction_.drag_kind; }
        int32_t drag_start_x_px() const { return interaction_.drag_start_x_px; }
        int32_t drag_start_y_px() const { return interaction_.drag_start_y_px; }

        // The drag rectangle in dbu space, normalized (ll <= ur regardless
        // of which direction the drag went) - nullopt if no drag is in
        // progress, or no mouse position has been set yet (the drag's
        // "current" corner - mirrors mouse_dbu_position()'s own nullopt
        // condition).
        std::optional<le::Rect> drag_rect_dbu() const
        {
            if (!interaction_.dragging)
                return std::nullopt;

            const std::optional<le::Point> current = mouse_dbu_position();
            if (!current)
                return std::nullopt;

            const le::Point start = pixel_to_dbu(interaction_.drag_start_x_px, interaction_.drag_start_y_px);
            return le::Rect{
                .ll = le::Point{std::min(start.x, current->x), std::min(start.y, current->y)},
                .ur = le::Point{std::max(start.x, current->x), std::max(start.y, current->y)},
            };
        }

        // --- Mode ---
        // Clicks and drags change the selection in Select and Edit mode
        // alike; only Edit mode has the tools that change the design (Move,
        // Resize, Delete), and an armed one takes the clicks it needs first
        // (input.cpp's edit_mouse_up_unlocked). Ruler mode is documented in
        // the Rulers section below.
        using Mode = le::InteractionMode;

        // Leaving Ruler mode always finishes whatever ruler was active
        // (see finish_active_ruler) - keeps "an active ruler exists only
        // in Ruler mode" an invariant callers (render, tests) can rely on
        // rather than a coincidence. Bumps interaction_.mouse_version on
        // an actual mode change only - the ghost-ruler overlay's content
        // is mode-dependent (ComposeStage) and needs to invalidate on
        // mode switch.
        void set_mode(Mode mode)
        {
            if (mode == interaction_.mode)
                return;
            if (interaction_.mode == Mode::RULER)
                finish_active_ruler();
            if (interaction_.mode == Mode::EDIT)
            {
                end_move();   // leaving Edit mode cancels an in-progress (not yet committed) Move, same reasoning as finishing an active ruler above
                end_resize(); // ...and likewise Resize
            }
            interaction_.mode = mode;
            if (mode != Mode::EXTENSION)
                interaction_.extension_mode.clear();
            ++interaction_.mouse_version;
        }
        Mode mode() const { return interaction_.mode; }

        // An extension's mode (Mode::EXTENSION), by its registered name;
        // leaving a core mode for it finishes, cancels or disarms as
        // set_mode does. The caller checks that `name` is registered.
        void set_extension_mode(std::string name)
        {
            if (interaction_.mode == Mode::EXTENSION && interaction_.extension_mode == name)
                return;
            set_mode(Mode::EXTENSION);
            interaction_.extension_mode = std::move(name);
            ++interaction_.mouse_version;
        }
        // The current extension mode's name; empty in a core mode.
        const std::string &extension_mode() const { return interaction_.extension_mode; }

        // --- Rulers ---
        // A ruler is a polyline of already-committed (grid-snapped)
        // points; `finished` is set once the user presses Esc to stop
        // adding to it (see finish_ruler) or leaves Ruler mode (see
        // set_mode above). Multiple rulers can exist at once - starting
        // a new one never clears an existing one. The *last* entry is "the active
        // ruler" new clicks append to, if and only if it exists and
        // isn't finished - this struct maintains that as an invariant
        // rather than something callers have to check for themselves.
        using Ruler = le::Ruler;

        // --- Move ---
        // Transient, uncommitted drag state for the two-click Move
        // gesture in Edit mode - the direct analog of Ruler above (armed/
        // anchored/free-form flag instead of a committed polyline), see
        // arm_move()/move_set_anchor()/move_delta()/end_move(). Never
        // itself mutates Root - a committed Move is recorded as an
        // ordinary editing::Transaction of per-piece update steps by the
        // caller (see input.cpp's mouse_up EDIT-mode branch), once the
        // second click lands. Piece-granular: `moving_pieces` is a direct
        // copy of `selection_.objects` at
        // arm time, so Move moves exactly whichever pieces are selected,
        // not necessarily every piece of their owning Shapes.
        // `moving_geometry` is a snapshot of each moving *piece's* own
        // current one-piece geometry (Geometry::extract_piece), parallel
        // to `moving_pieces`, taken once at arm_move()/re-arm time (Move
        // never changes *which* pieces are moving mid-gesture, only the
        // offset) - this keeps the render-side ghost overlay
        // (ComposeStage) Root-agnostic.
        //
        // Placement moves ride the same
        // state: `anchor_raw` is the anchor's own unsnapped dbu position
        // (a Placement's delta comes from the raw mouse - its own
        // snapping, placement_snap_mode(), replaces the user-grid snap).
        // Reset on every arm/re-arm.
        struct MoveState
        {
            bool armed = false;
            std::optional<le::Point> anchor;
            std::optional<le::Point> anchor_raw;
            std::vector<SelectedObject> moving_pieces;
            std::vector<le::ShapeData> moving_geometry;
            // selection_version() when moving_pieces was copied: another
            // value now means the selection has changed since.
            uint64_t selection_version = 0;
            bool free_form = false;
        };

        // Arms Move: snapshots the current selection (a no-op, stays
        // unarmed, if the selection is empty - nothing to move).
        // `geometry` must be parallel to LeHandle::selection() at the
        // moment of the call (one one-piece Shape per selected piece, in
        // the same order - see Geometry::extract_piece) - input.cpp's
        // arm_move_unlocked builds it from Root right before calling
        // this, since this handle's own view state has no Root access
        // here. Does not itself check Mode - callers gate this on
        // Mode::EDIT (see input.cpp's Key::MOVE handler).
        void arm_move(std::vector<le::ShapeData> geometry)
        {
            if (selection_.objects.empty())
                return;

            end_resize(); // one Edit-mode tool at a time
            interaction_.move.armed = true;
            interaction_.move.anchor.reset();
            interaction_.move.anchor_raw.reset();
            interaction_.move.moving_pieces = selection_.objects;
            interaction_.move.moving_geometry = std::move(geometry);
            interaction_.move.selection_version = selection_.version;
            ++interaction_.mouse_version;
        }

        // Re-snapshots the ghost-preview geometry for the *current*
        // moving_pieces, leaving armed/anchor/free_form untouched -
        // unlike arm_move(), which also resets the anchor and rebuilds
        // moving_pieces from the current selection. For when something
        // *other* than Move itself changed the moving pieces' geometry
        // while a move is still armed - namely undo/redo: committing move
        // A stays armed for a follow-up move,
        // but if the user then undoes move A instead, the armed move's
        // own moving_geometry snapshot (taken at arm/re-arm time) still
        // reflects move A's *result*, not the reverted state - a
        // subsequent move without this refresh would ghost-preview from
        // the wrong base position. A no-op if Move isn't armed - nothing
        // to refresh. `geometry` must be parallel to moving_pieces, same
        // convention as arm_move's own parameter.
        void refresh_move_geometry(std::vector<le::ShapeData> geometry)
        {
            if (!interaction_.move.armed)
                return;

            interaction_.move.moving_geometry = std::move(geometry);
            ++interaction_.mouse_version;
        }

        // Commits the current mouse position as the move's anchor point
        // (the first click of the two-click gesture) - a no-op (returns
        // false) if Move isn't armed, an anchor is already set, or no
        // mouse position is available yet.
        bool move_set_anchor()
        {
            if (!interaction_.move.armed || interaction_.move.anchor || !interaction_.has_mouse_position)
                return false;

            interaction_.move.anchor = snapped_mouse_position();
            interaction_.move.anchor_raw = mouse_dbu_position();
            ++interaction_.mouse_version;
            return true;
        }

        // Placement counterpart of move_delta: the *unsnapped* mouse
        // offset from anchor_raw, axis-constrained the same way unless
        // `free_form`. nullopt until anchored (the ghost, like a shape
        // move's, only shows from the first click), or with no mouse
        // position.
        std::optional<le::Point> move_raw_delta(bool free_form) const
        {
            if (!interaction_.move.armed || !interaction_.move.anchor_raw)
                return std::nullopt;

            const std::optional<le::Point> raw = mouse_dbu_position();
            if (!raw)
                return std::nullopt;

            const int64_t dx = raw->x - interaction_.move.anchor_raw->x;
            const int64_t dy = raw->y - interaction_.move.anchor_raw->y;
            if (free_form)
                return le::Point{dx, dy};
            return std::llabs(dx) >= std::llabs(dy) ? le::Point{dx, 0} : le::Point{0, dy};
        }

        // The PlacementIds among moving_pieces, in selection order - empty
        // unless Move is armed with at least one Placement selected (the
        // secondary toolbar's own visibility condition).
        std::vector<le::PlacementId> moving_placements() const
        {
            std::vector<le::PlacementId> ids;
            for (const SelectedObject &selected : interaction_.move.moving_pieces)
                if (const le::PlacementId *id = std::get_if<le::PlacementId>(&selected))
                    ids.push_back(*id);
            return ids;
        }

        // --- Resize ---
        // A tool like Move, armed in Edit mode (arm_resize - one of the two
        // at a time), then driven by two clicks, like Move: while nothing is
        // grabbed, `hover` is the selected piece's edge/segment under the
        // mouse (highlighted, and the GUI's resize cursor); a click on it
        // grabs it (`grab`: which piece and handle, the piece's original
        // one-piece geometry, and the raw dbu click point), the ghost
        // follows the mouse, and a second click commits it (input.cpp).
        // Escape cancels a grab (and disarms when nothing is grabbed);
        // otherwise it stays armed across grabs until leaving Edit mode.
        struct ResizeGrab
        {
            ShapePiece piece;
            le::ResizeHandle handle;
            le::ShapeData original;
            le::Point start;
        };
        struct ResizeState
        {
            bool armed = false;
            std::optional<ResizeGrab> grab;
            std::optional<le::ResizeHandleSegment> hover;
        };

        // Arms Resize, disarming Move - a no-op with nothing selected.
        // Callers gate on Mode::EDIT (input.cpp's arm_resize_unlocked).
        void arm_resize()
        {
            if (selection_.objects.empty())
                return;
            end_move();
            interaction_.resize.armed = true;
            interaction_.resize.grab.reset();
            ++interaction_.mouse_version;
        }

        void begin_resize_grab(ResizeGrab grab)
        {
            if (!interaction_.resize.armed)
                return;
            interaction_.resize.grab = std::move(grab);
            interaction_.resize.hover.reset();
            ++interaction_.mouse_version;
        }

        // The hover indicator - input.cpp's set_mouse_position recomputes
        // it on every mouse move while armed and nothing is grabbed.
        void set_resize_hover(std::optional<le::ResizeHandleSegment> hover)
        {
            const auto same = [](const std::optional<le::ResizeHandleSegment> &a, const std::optional<le::ResizeHandleSegment> &b)
            {
                if (a.has_value() != b.has_value())
                    return false;
                return !a || (a->a.x == b->a.x && a->a.y == b->a.y && a->b.x == b->b.x && a->b.y == b->b.y && a->axis == b->axis);
            };
            if (same(interaction_.resize.hover, hover))
                return;
            interaction_.resize.hover = hover;
            ++interaction_.mouse_version;
        }

        void end_resize_grab()
        {
            if (!interaction_.resize.grab)
                return;
            interaction_.resize.grab.reset();
            ++interaction_.mouse_version;
        }

        void end_resize()
        {
            if (!interaction_.resize.armed && !interaction_.resize.grab)
                return;
            interaction_.resize = ResizeState{};
            ++interaction_.mouse_version;
        }

        const ResizeState &resize() const { return interaction_.resize; }

        // Per piece kind (PieceKind's own ordinal): what a resized
        // edge/segment snaps to - persists across grabs, USER_GRID by
        // default (always available). Bumps interaction_.mouse_version on a real
        // change so a live ghost re-snaps immediately.
        // Vias and via arrays share the path slot (le::shape_snap_slot) -
        // they snap only when moved.
        void set_shape_snap_mode(le::PieceKind kind, le::ShapeSnapMode mode)
        {
            le::ShapeSnapMode &slot = settings_.shape_snap_modes[static_cast<size_t>(le::shape_snap_slot(kind))];
            if (slot == mode)
                return;
            slot = mode;
            ++interaction_.mouse_version;
        }
        le::ShapeSnapMode shape_snap_mode(le::PieceKind kind) const { return settings_.shape_snap_modes[static_cast<size_t>(le::shape_snap_slot(kind))]; }

        // What a moving Placement's location snaps to (the secondary
        // toolbar's snap buttons) - persists across moves, SITE by
        // default. Bumps interaction_.mouse_version on a real change so the ghost
        // re-snaps immediately.
        void set_placement_snap_mode(le::PlacementSnapMode mode)
        {
            if (mode == settings_.placement_snap_mode)
                return;
            settings_.placement_snap_mode = mode;
            ++interaction_.mouse_version;
        }
        le::PlacementSnapMode placement_snap_mode() const { return settings_.placement_snap_mode; }

        // The offset the moving shapes would be translated by right now
        // (or the ghost preview should show) - snapped_mouse_position()
        // minus the anchor, then unless `free_form`, constrained to
        // whichever axis has the larger magnitude (the other pinned to
        // 0) - the same orthogonal-by-default rule ruler_next_point
        // already uses, just as a relative delta instead of an absolute
        // point. nullopt if not armed, no anchor yet, or no mouse
        // position.
        std::optional<le::Point> move_delta(bool free_form) const
        {
            if (!interaction_.move.armed || !interaction_.move.anchor)
                return std::nullopt;

            const std::optional<le::Point> snapped = snapped_mouse_position();
            if (!snapped)
                return std::nullopt;

            const int64_t dx = snapped->x - interaction_.move.anchor->x;
            const int64_t dy = snapped->y - interaction_.move.anchor->y;
            if (free_form)
                return le::Point{dx, dy};

            return std::llabs(dx) >= std::llabs(dy) ? le::Point{dx, 0} : le::Point{0, dy};
        }

        // Clears all Move state - called both on commit (the second
        // click, after the caller has already applied move_delta() to
        // every moving shape and recorded the resulting Transaction) and
        // on cancel (Escape, sharing Key::FINISH_RULER's handler - see
        // input.cpp). A no-op if Move wasn't armed.
        void end_move()
        {
            if (!interaction_.move.armed && interaction_.move.moving_pieces.empty())
                return;

            interaction_.move = MoveState{};
            ++interaction_.mouse_version;
        }

        const MoveState &move() const { return interaction_.move; }

        // Same dedup-then-bump pattern as set_ruler_free_form - input.cpp
        // resyncs this from Key::SHIFT on every key event, right next
        // to its own interaction_.ruler_free_form resync.
        void set_move_free_form(bool free_form)
        {
            if (free_form != interaction_.move.free_form)
            {
                interaction_.move.free_form = free_form;
                ++interaction_.mouse_version;
            }
        }
        bool move_free_form() const { return interaction_.move.free_form; }

        // The point a click would commit right now (or the ghost
        // preview should show) - grid-snapped (snapped_mouse_position()),
        // then unless `free_form` or there's no active ruler with a
        // prior committed point, constrained to whichever axis has the
        // larger delta from that point (the other axis pinned to it
        // exactly) - "orthogonal by default, shift for non-orthogonal".
        // `free_form` is passed in rather than read
        // from held keys internally - see set_ruler_free_form's own
        // comment for why this handle stays agnostic of which key is Shift.
        std::optional<le::Point> ruler_next_point(bool free_form) const
        {
            const std::optional<le::Point> snapped = snapped_mouse_position();
            if (!snapped)
                return std::nullopt;

            const bool has_active_last_point = !interaction_.rulers.empty() && !interaction_.rulers.back().finished && !interaction_.rulers.back().points.empty();
            if (free_form || !has_active_last_point)
                return snapped;

            const le::Point &last = interaction_.rulers.back().points.back();
            const int64_t dx = std::llabs(snapped->x - last.x);
            const int64_t dy = std::llabs(snapped->y - last.y);
            return dx >= dy ? le::Point{snapped->x, last.y} : le::Point{last.x, snapped->y};
        }

        // Commits ruler_next_point(free_form). If there's no active
        // ruler (none exist yet, or the last one is finished), this
        // starts a new one - unless the most recently finished ruler
        // exists and its own last point is within
        // kNewRulerMinDistancePx (converted through the current scale)
        // of the new point, in which case this is a no-op: a guard
        // against a stray click landing so close to where the last ruler
        // just finished that it would spawn a spurious near-zero-length
        // new ruler right on top of it.
        void add_ruler_point(bool free_form)
        {
            const std::optional<le::Point> point = ruler_next_point(free_form);
            if (!point)
                return;

            const bool has_active = !interaction_.rulers.empty() && !interaction_.rulers.back().finished;
            if (has_active && !interaction_.rulers.back().points.empty())
            {
                const le::Point &last = interaction_.rulers.back().points.back();
                if (last.x == point->x && last.y == point->y)
                    return; // identical to the last committed point - a
                            // no-op rather than growing the polyline with
                            // a zero-length final segment (a real observed
                            // case: it broke the "total: " label, whose
                            // own perpendicular-direction math degenerates
                            // for a zero-length last segment).
            }

            if (!has_active)
            {
                if (!interaction_.rulers.empty() && !interaction_.rulers.back().points.empty())
                {
                    const le::Point &last_finished = interaction_.rulers.back().points.back();
                    const double dx = static_cast<double>(point->x - last_finished.x);
                    const double dy = static_cast<double>(point->y - last_finished.y);
                    const double pixel_distance = std::sqrt(dx * dx + dy * dy) * view_.scale;
                    if (pixel_distance < kNewRulerMinDistancePx)
                        return;
                }
                interaction_.rulers.emplace_back();
            }
            interaction_.rulers.back().points.push_back(*point);
            ++interaction_.ruler_version;
        }

        // Marks the active ruler (if any) finished - a no-op if there
        // isn't one. Called both by the Esc-to-finish gesture
        // (finish_ruler) and by set_mode when leaving Ruler mode.
        void finish_active_ruler()
        {
            if (!interaction_.rulers.empty() && !interaction_.rulers.back().finished)
            {
                interaction_.rulers.back().finished = true;
                ++interaction_.ruler_version;
            }
        }

        // Ensures Ruler mode is active and finishes whatever ruler was
        // already in progress, ready for the next click to start a
        // fresh one (still subject to add_ruler_point's own distance
        // guard against restarting too close to the just-abandoned
        // ruler). Called for every Key::RULER_MODE / set_mode(RULER)
        // - including when mode is already RULER, which is what lets
        // 'r' double as an explicit "abandon the current ruler"
        // shortcut (a plain set_mode(RULER) would no-op when the mode
        // doesn't actually change).
        void reset_ruler_mode()
        {
            finish_active_ruler();
            // Through set_mode, not a bare interaction_.mode assignment, so leaving Edit
            // mode this way ('r' from Edit) also disarms Move/Resize.
            set_mode(Mode::RULER);
        }

        // Adds a finished ruler through `points`, ahead of the active
        // ruler if one is being drawn, which stays active.
        void add_ruler(std::vector<le::Point> points)
        {
            const bool has_active = !interaction_.rulers.empty() && !interaction_.rulers.back().finished;
            const auto at = has_active ? std::prev(interaction_.rulers.end()) : interaction_.rulers.end();
            interaction_.rulers.insert(at, Ruler{.points = std::move(points), .finished = true});
            ++interaction_.ruler_version;
        }

        void clear_rulers()
        {
            if (!interaction_.rulers.empty())
            {
                interaction_.rulers.clear();
                ++interaction_.ruler_version;
            }
        }

        const std::vector<Ruler> &rulers() const { return interaction_.rulers; }

        // Bumped only on a real ruler change (a point added, a ruler
        // finished, rulers cleared) - never on mouse move alone, so a
        // cached stage keyed on this doesn't have to re-walk every
        // ruler's geometry on every pointer event (same reasoning as
        // selection_version()).
        uint64_t ruler_version() const { return interaction_.ruler_version; }

        // Whether the current/next ruler point should ignore the
        // orthogonal constraint - a plain, key-code-agnostic flag;
        // input.cpp resyncs it (from its own knowledge of Key::SHIFT,
        // which this handle doesn't know the meaning of) on every key
        // event, so render-side code can read "free-form active right
        // now" every frame without needing to know what Key::SHIFT
        // means. Dedups (only bumps interaction_.mouse_version on an actual change)
        // since a resync happens on every key event, not just shift's.
        void set_ruler_free_form(bool free_form)
        {
            if (free_form != interaction_.ruler_free_form)
            {
                interaction_.ruler_free_form = free_form;
                ++interaction_.mouse_version;
            }
        }
        bool ruler_free_form() const { return interaction_.ruler_free_form; }

        // The on-screen text size (px) for every ruler label - tick
        // values, each segment's own point-to-point distance, and a
        // ruler's running total. Runtime-configurable (ruler_label_size/
        // set_ruler_label_size) rather than a fixed style constant,
        // since legible label size varies with display/preferences.
        // Bumps view_.visibility_version (not a dedicated counter), the same
        // signal set_minor_grid_spacing/set_major_grid_spacing already
        // use for "affects rendered content", so ruler overlays redraw
        // with no new plumbing. Non-positive
        // values are rejected (keeps the last valid size), same guard as
        // set_minor_grid_spacing.
        void set_ruler_label_size_px(double px)
        {
            if (px > 0.0)
            {
                settings_.ruler_label_size_px = px;
                ++view_.visibility_version;
            }
        }
        double ruler_label_size_px() const { return settings_.ruler_label_size_px; }

        // Smallest / largest on-screen size (px) a shape or placement label
        // is drawn at - labels scale with their geometry between the two
        // (the Settings panel's min/max label font sizes). Same view_.visibility_version
        // signal and non-positive guard as set_ruler_label_size_px. Not
        // cross-checked against each other (setting them in either order
        // must work) - a min above the max yields to it at draw time.
        void set_label_min_size_px(double px)
        {
            if (px > 0.0)
            {
                settings_.label_min_size_px = px;
                ++view_.visibility_version;
            }
        }
        double label_min_size_px() const { return settings_.label_min_size_px; }
        void set_label_max_size_px(double px)
        {
            if (px > 0.0)
            {
                settings_.label_max_size_px = px;
                ++view_.visibility_version;
            }
        }
        double label_max_size_px() const { return settings_.label_max_size_px; }

        // Colors picked in the Layers panel, by row name (a Layer's name,
        // or a pseudo-row's) - applied
        // on top of the default palette by every view_layers rebuild
        // (view_options.cpp's rebuild_view_layers) and by the render graph's own
        // LayerGenerationStage (ViewRenderOptions::layer_color_overrides).
        // A name with no row yet (a settings file read before the LEF) is
        // kept and applies once the row exists. Opaque - alpha is ignored.
        void set_layer_color(const std::string &row_name, le::Color color)
        {
            color.a = 255;
            settings_.layer_color_overrides[row_name] = color;
            view_layers.set_row_color(row_name, color);
        }
        // True if `row_name` had a color to drop - the caller then rebuilds
        // view_layers so the row goes back to its default.
        bool reset_layer_color(const std::string &row_name) { return settings_.layer_color_overrides.erase(row_name) > 0; }
        const std::map<std::string, le::Color> &layer_color_overrides() const { return settings_.layer_color_overrides; }
        void set_layer_color_overrides(std::map<std::string, le::Color> overrides) { settings_.layer_color_overrides = std::move(overrides); }

        // --- Held keys ---
        // A generic set of currently-held key codes, set by the frontend
        // via press_key/release_key (see key_down/key_up) on every
        // key-down/key-up event - decoupled from any specific gesture
        // (mouse clicks, future keyboard shortcuts) so those can query
        // "is X held" internally without needing modifier/key state
        // threaded through their own call's parameter list (e.g.
        // mouse_up reading is_key_held for shift-click/shift-drag,
        // rather than taking a shift parameter itself). Key codes are
        // opaque ints here - le::Key gives them their meaning; this
        // handle itself doesn't interpret them.
        void press_key(int32_t key_code) { interaction_.held_keys.insert(key_code); }
        void release_key(int32_t key_code) { interaction_.held_keys.erase(key_code); }
        bool is_key_held(int32_t key_code) const { return interaction_.held_keys.contains(key_code); }

        // Call when the widget/window receiving key events loses focus
        // (see clear_keys) - a key's matching release is not
        // guaranteed to still reach a widget that no longer has focus by
        // the time the physical key comes up, so without this a modifier
        // held at the moment of a focus loss would stay "held" from this
        // API's point of view indefinitely, silently changing later
        // gestures that consult it (e.g. every future click reading as
        // shift-click) until that same key happens to be pressed and
        // released again while focused.
        void clear_all_keys() { interaction_.held_keys.clear(); }

        // --- Layer visibility (defaults to visible until toggled, except
        // TRACK_PREFERRED/TRACK_NON_PREFERRED/ROW/GCELLGRID, pre-seeded
        // invisible below) ---
        // Two independent axes, deliberately *not* per-ViewLayerId: by
        // layer name (every purpose-column of that ViewLayerRow, e.g.
        // toggling "M1" off hides both M1/TERMINAL and M1/OBSTRUCTION) and
        // by purpose (every layer with that purpose, e.g. toggling
        // OBSTRUCTION off hides every layer's obstructions at once) -
        // matching a layer-visibility widget's row-header/column-header
        // checkboxes rather than one checkbox per grid cell. A given
        // ViewLayer's effective visibility is the AND of both axes - see
        // is_view_layer_visible().
        void set_layer_name_visible(std::string layer_name, bool visible)
        {
            view_.layer_name_visible[std::move(layer_name)] = visible;
            ++view_.visibility_version;
        }

        bool is_layer_name_visible(const std::string &layer_name) const
        {
            auto it = view_.layer_name_visible.find(layer_name);
            return it == view_.layer_name_visible.end() ? true : it->second;
        }

        void set_purpose_visible(le::ViewLayerPurpose purpose, bool visible)
        {
            view_.purpose_visible[purpose] = visible;
            ++view_.visibility_version;
        }

        bool is_purpose_visible(le::ViewLayerPurpose purpose) const
        {
            auto it = view_.purpose_visible.find(purpose);
            return it == view_.purpose_visible.end() ? true : it->second;
        }

        // The actual per-ViewLayer visibility question rendering asks:
        // visible only if both its layer-name axis and its
        // purpose axis are visible.
        bool is_view_layer_visible(const std::string &layer_name, le::ViewLayerPurpose purpose) const
        {
            return is_layer_name_visible(layer_name) && is_purpose_visible(purpose);
        }

        // Read-only access to both maps directly, for a caller (view_options.cpp's
        // own view_render_options_for) building a ViewRenderOptions
        // snapshot to hand to the new pipelines module - copied by value
        // there rather than threading a reference/pointer into
        // ViewRenderOptions, which otherwise has no dependency on this
        // handle's own type at all.
        const std::unordered_map<std::string, bool> &layer_name_visibility() const { return view_.layer_name_visible; }
        const std::unordered_map<std::string, bool> &layer_name_selectability() const { return view_.layer_name_selectable; }
        const std::unordered_map<le::ViewLayerPurpose, bool> &purpose_visibility() const { return view_.purpose_visible; }

        // Monotonic counter bumped by set_layer_name_visible/set_purpose_visible
        // - cheap for a caller to compare instead of comparing both maps by
        // value.
        uint64_t visibility_version() const { return view_.visibility_version; }

        // --- Layer selectability (defaults to selectable until toggled,
        // except TRACK_PREFERRED/TRACK_NON_PREFERRED/GCELLGRID, pre-seeded
        // non-selectable below) ---
        // Same two-axis shape as visibility above, but deliberately doesn't
        // bump any version counter: it's consulted only by hit-testing
        // (is_view_layer_selectable), never by rendering, so there's no
        // cache to invalidate.
        void set_layer_name_selectable(std::string layer_name, bool selectable)
        {
            view_.layer_name_selectable[std::move(layer_name)] = selectable;
        }

        bool is_layer_name_selectable(const std::string &layer_name) const
        {
            auto it = view_.layer_name_selectable.find(layer_name);
            return it == view_.layer_name_selectable.end() ? true : it->second;
        }

        void set_purpose_selectable(le::ViewLayerPurpose purpose, bool selectable)
        {
            view_.purpose_selectable[purpose] = selectable;
        }

        /// @brief The purpose's selectable toggle as last set, whether or
        /// not anything drawn on it can be selected - what settings save.
        bool purpose_selectable_toggle(le::ViewLayerPurpose purpose) const
        {
            auto it = view_.purpose_selectable.find(purpose);
            return it == view_.purpose_selectable.end() ? true : it->second;
        }

        /// @brief Whether shapes on `purpose` can be selected: never for a
        /// purpose with no selectable objects, whatever its toggle says.
        bool is_purpose_selectable(le::ViewLayerPurpose purpose) const
        {
            return le::purpose_has_selectable_objects(purpose) && purpose_selectable_toggle(purpose);
        }

        bool is_view_layer_selectable(const std::string &layer_name, le::ViewLayerPurpose purpose) const
        {
            return is_layer_name_selectable(layer_name) && is_purpose_selectable(purpose);
        }

        // --- Placement and route value filters (LeObjectFilter) ---
        // Per-value visibility and selectability, on top of the purpose
        // axes above: a Placement or Route draws only if its purpose and
        // its value are both visible. Values are matched upper-case
        // (le::to_filter_value); everything is visible and selectable by
        // default. Hiding a value bumps view_.visibility_version.
        void set_object_filter_visible(le::ObjectFilter filter, const std::string &value, bool visible)
        {
            if (std::set<std::string> *values = filter_values(view_.hidden_objects, filter))
            {
                set_membership(*values, le::to_filter_value(value), !visible);
                ++view_.visibility_version;
            }
        }

        bool is_object_filter_visible(le::ObjectFilter filter, const std::string &value) const
        {
            const std::set<std::string> *values = filter_values(view_.hidden_objects, filter);
            return !values || !values->contains(le::to_filter_value(value));
        }

        void set_object_filter_selectable(le::ObjectFilter filter, const std::string &value, bool selectable)
        {
            if (std::set<std::string> *values = filter_values(view_.unselectable_objects, filter))
                set_membership(*values, le::to_filter_value(value), !selectable);
        }

        bool is_object_filter_selectable(le::ObjectFilter filter, const std::string &value) const
        {
            const std::set<std::string> *values = filter_values(view_.unselectable_objects, filter);
            return !values || !values->contains(le::to_filter_value(value));
        }

        // Hidden values (rendering and selection) and unselectable ones
        // (selection only).
        const le::ObjectFilterSets &hidden_objects() const { return view_.hidden_objects; }
        const le::ObjectFilterSets &unselectable_objects() const { return view_.unselectable_objects; }

        // object_filter_values' ObjectFilter::PLACEMENT_TYPE list, rebuilt
        // when Root has changed since. Read under a shared
        // lock, so it has a mutex of its own.
        const std::vector<std::string> &placement_type_values() const
        {
            std::lock_guard<std::mutex> lock(placement_type_values_mutex_);
            if (placement_type_values_version_ != root.mutation_version())
            {
                placement_type_values_ = le::placement_type_values(root);
                placement_type_values_version_ = root.mutation_version();
            }
            return placement_type_values_;
        }

        // The loaded Liberty libraries, compiled: again only after an object of
        // one of their classes changed, and then only the libraries it can be
        // about, or all if the change log no longer covers the change.
        // Immutable, so one held stays as it is. Read under a shared lock, so
        // it has a mutex of its own.
        std::shared_ptr<const le::liberty::CompiledLibraries> liberty_libraries() const;

        // The connectivity of `top` with `options`' leaf Designs, built on
        // first use, then patched from the change log as each write ends
        // and when read, and rebuilt when a patch can't follow a change.
        // Copy-on-write: one still held when a change arrives is copied
        // before the patch, so a held snapshot never changes. Read under a
        // shared lock, so the cache has a mutex of its own.
        std::expected<std::shared_ptr<const le::FlatConnectivity>, std::string> connectivity(le::DesignId top,
                                                                                              const le::ConnectivityOptions &options) const;

        // --- Selection ---
        // ComposeStage draws a white outline around every selected piece -
        // selection_.version lets its cache know when the
        // selection changes, decoupled from view_.viewport_version/
        // view_.visibility_version (selection is neither a viewport nor a
        // layer-visibility concern). Only bumped on an actual change, not
        // a redundant no-op call (matches clear_mouse_position's own
        // convention) - a no-op bump would invalidate the composed frame
        // for nothing.
        //
        // Dedup is by SelectedObject identity (selection_.keys, an ordered
        // std::set<SelectedObject> - every alternative already has
        // operator<=>, so no custom hash/tuple wrapper is needed) -
        // piece-granular selection: two different
        // pieces of the same Shape are two independent selected entries,
        // not deduped against each other, but re-selecting the exact same
        // piece (or the same whole Row/Placement/Region) twice (e.g.
        // shift-clicking it again, or a drag-select re-enclosing it)
        // still no-ops. This still needs to stay cheap per call:
        // mouse_up's drag-select branch (selection.cpp) calls select() once
        // per enclosed piece, and a real design can put hundreds of
        // thousands of pieces under one shared Obstruction's OBS block.
        void select(le::ShapeId shape_id, le::PieceKind piece_kind = le::PieceKind::RECT, size_t piece_index = 0)
        {
            select_object(SelectedObject{ShapePiece{.shape_id = shape_id, .piece_kind = piece_kind, .piece_index = piece_index}});
        }
        void select(le::WireId wire_id, le::PieceKind piece_kind, size_t piece_index)
        {
            select_object(SelectedObject{ShapePiece{.wire_id = wire_id, .piece_kind = piece_kind, .piece_index = piece_index}});
        }

        // Whole-object selection for a kind with no piece concept
        // (no backing Shape to address a rect/polygon/path within - see
        // SelectedObject's own comment). One overload per bare-id
        // alternative rather than a single templated `select(auto)`: the
        // implicit SelectedObject construction below only works for a
        // type that's actually one of the variant's own alternatives, and
        // an explicit overload set gives a real compile error at the call
        // site for anything else, not a confusing variant-construction one.
        void select(le::RowId row_id) { select_object(SelectedObject{row_id}); }
        void select(le::PlacementId placement_id) { select_object(SelectedObject{placement_id}); }
        void select(le::RegionId region_id) { select_object(SelectedObject{region_id}); }
        void select(const le::RenderedObject &object) { select_object(SelectedObject{object}); }
        void select(const le::SchematicObject &object) { select_object(SelectedObject{object}); }

        void deselect(le::ShapeId shape_id, le::PieceKind piece_kind = le::PieceKind::RECT, size_t piece_index = 0)
        {
            deselect_object(SelectedObject{ShapePiece{.shape_id = shape_id, .piece_kind = piece_kind, .piece_index = piece_index}});
        }
        void deselect(const ShapePiece &piece) { deselect_object(SelectedObject{piece}); }
        void deselect(le::RowId row_id) { deselect_object(SelectedObject{row_id}); }
        void deselect(le::PlacementId placement_id) { deselect_object(SelectedObject{placement_id}); }
        void deselect(le::RegionId region_id) { deselect_object(SelectedObject{region_id}); }
        void deselect(const le::RenderedObject &object) { deselect_object(SelectedObject{object}); }
        void deselect(const le::SchematicObject &object) { deselect_object(SelectedObject{object}); }

        void clear_selection()
        {
            if (!selection_.objects.empty())
            {
                selection_.objects.clear();
                selection_.keys.clear();
                ++selection_.version;
            }
        }

        // True if *any* piece of `shape_id`'s own Shape is currently
        // selected - a whole-shape convenience query (e.g. "is this
        // object selected at all"), not piece-precise. A linear scan
        // over the current selection - fine since, unlike select()
        // itself, nothing performance-sensitive calls this today (no
        // per-enclosed-piece loop reaches it).
        bool is_selected(le::ShapeId shape_id) const
        {
            return std::ranges::any_of(selection_.objects, [&](const SelectedObject &selected)
                                        {
                const auto *piece = std::get_if<ShapePiece>(&selected);
                return piece && piece->shape_id == shape_id; });
        }

        // Whole-object selected query, one overload per bare-id
        // alternative, same reasoning as the select() overload set above.
        bool is_selected(le::RowId row_id) const { return selection_.keys.contains(SelectedObject{row_id}); }
        bool is_selected(le::PlacementId placement_id) const { return selection_.keys.contains(SelectedObject{placement_id}); }
        bool is_selected(le::RegionId region_id) const { return selection_.keys.contains(SelectedObject{region_id}); }

        const std::vector<SelectedObject> &selection() const { return selection_.objects; }
        uint64_t selection_version() const { return selection_.version; }

        // Adds one already-built SelectedObject of any kind - for a caller
        // holding a mixed list of candidates (selection.cpp's click cycling).
        void select_any(const SelectedObject &object) { select_object(object); }

    private:
        // Shared core of every select()/deselect() overload above - one
        // place that maintains selection_, so every public overload
        // (ShapeId+piece, or a bare RowId/PlacementId/RegionId) goes
        // through the identical dedup/bump logic instead of re-deriving it
        // per overload.
        void select_object(SelectedObject object)
        {
            if (!selection_.keys.insert(object).second)
                return; // duplicate, no-op

            selection_.objects.push_back(object);
            ++selection_.version;
        }

        void deselect_object(const SelectedObject &object)
        {
            if (selection_.keys.erase(object) == 0)
                return;

            std::erase(selection_.objects, object);
            ++selection_.version;
        }

        // Minimum on-screen distance (px, converted via the current
        // scale) a new ruler's first point must be from the most
        // recently finished ruler's last point - see add_ruler_point.
        // A placeholder, tunable like every other threshold constant.
        static constexpr double kNewRulerMinDistancePx = 20.0;

        // {purpose, false} for each purpose whose `flag` is false in the
        // generated registry.
        static std::unordered_map<le::ViewLayerPurpose, bool> purposes_off_by_default(bool le::ViewLayerPurposeInfo::*flag)
        {
            std::unordered_map<le::ViewLayerPurpose, bool> off;
            for (const le::ViewLayerPurposeInfo &info : le::kViewLayerPurposes)
                if (!(info.*flag))
                    off.emplace(info.purpose, false);
            return off;
        }

        // `sets`' value set for `filter`; nullptr for an unknown one.
        template <typename Sets>
        static auto filter_values(Sets &sets, le::ObjectFilter filter) -> decltype(&sets.placement_types)
        {
            switch (filter)
            {
            case le::ObjectFilter::PLACEMENT_TYPE:
                return &sets.placement_types;
            case le::ObjectFilter::ROUTE_USE:
                return &sets.route_uses;
            case le::ObjectFilter::PLACEMENT_STATUS:
                return &sets.placement_statuses;
            case le::ObjectFilter::ROUTING_STATUS:
                return &sets.routing_statuses;
            case le::ObjectFilter::ROUTE_SHAPE:
                return &sets.route_shapes;
            }
            return nullptr;
        }
        static void set_membership(std::set<std::string> &values, std::string value, bool member)
        {
            if (member)
                values.insert(std::move(value));
            else
                values.erase(value);
        }

        // What is shown and how: the open Abstract or Layout, how deep it
        // recurses, the viewport transform, and layer/purpose/object-filter
        // visibility and selectability.
        struct ViewState
        {
            le::AbstractId current_abstract;
            le::LayoutId current_layout;
            int hierarchy_depth = 0;
            uint64_t hierarchy_version = 0;
            le::Point pan{0, 0};
            double scale = 1.0;
            int viewport_width_px = 0;
            int viewport_height_px = 0;
            std::optional<PendingFit> pending_fit;
            le::ViewFlip view_flip = le::ViewFlip::NONE;
            uint64_t viewport_version = 0;
            std::unordered_map<std::string, bool> layer_name_visible;
            // Pre-seeded with every purpose the registry hides by default; the
            // rest fall back to is_purpose_visible()'s "unknown key -> visible",
            // and the pipeline reads this map the same way.
            std::unordered_map<le::ViewLayerPurpose, bool> purpose_visible = purposes_off_by_default(&le::ViewLayerPurposeInfo::visible_by_default);
            std::unordered_map<std::string, bool> layer_name_selectable;
            // Pre-seeded the same way from selectable_by_default.
            std::unordered_map<le::ViewLayerPurpose, bool> purpose_selectable = purposes_off_by_default(&le::ViewLayerPurposeInfo::selectable_by_default);
            le::ObjectFilterSets hidden_objects;
            le::ObjectFilterSets unselectable_objects;
            // Bumped by everything else that changes the rendered picture:
            // visibility, grid spacing, label sizes.
            uint64_t visibility_version = 0;
        };

        // The mouse, held keys, and the mode and gesture in progress
        // (drag, rulers, Move, Resize).
        struct InteractionState
        {
            int32_t mouse_x_px = 0;
            int32_t mouse_y_px = 0;
            bool has_mouse_position = false;
            uint64_t mouse_version = 0;
            bool dragging = false;
            DragKind drag_kind = DragKind::SELECT;
            int32_t drag_start_x_px = 0;
            int32_t drag_start_y_px = 0;
            std::unordered_set<int32_t> held_keys;
            Mode mode = Mode::SELECT;
            std::string extension_mode; // set only in Mode::EXTENSION
            std::vector<Ruler> rulers;
            uint64_t ruler_version = 0;
            bool ruler_free_form = false;
            MoveState move;
            ResizeState resize;
        };

        // The selected objects in selection order, and the same objects as
        // a set for select()'s dedup.
        struct SelectionState
        {
            std::vector<SelectedObject> objects;
            std::set<SelectedObject> keys;
            uint64_t version = 0;
        };

        // The preferences settings.json saves that sit behind validating
        // setters; the rest are public fields below.
        struct SettingsState
        {
            int64_t minor_grid_spacing = 5;
            int64_t major_grid_spacing = 50;
            double ruler_label_size_px = 11.0;
            double label_min_size_px = 12.0; // draw_helpers.hpp's kMinLabelPixelSize
            double label_max_size_px = 24.0; // draw_helpers.hpp's kMaxLabelPixelSize
            int flightline_max_fanout = 10;
            std::array<le::ShapeSnapMode, 4> shape_snap_modes{le::ShapeSnapMode::USER_GRID, le::ShapeSnapMode::USER_GRID, le::ShapeSnapMode::USER_GRID, le::ShapeSnapMode::USER_GRID}; // RECT, POLYGON, PATH (+ VIA, VIA_ITERATE), unused VIA slot
            le::PlacementSnapMode placement_snap_mode = le::PlacementSnapMode::SITE;
            std::map<std::string, le::Color> layer_color_overrides;
        };

        ViewState view_;
        InteractionState interaction_;
        SelectionState selection_;
        SettingsState settings_;

        mutable std::mutex placement_type_values_mutex_;
        mutable std::vector<std::string> placement_type_values_;
        mutable uint64_t placement_type_values_version_ = std::numeric_limits<uint64_t>::max();

        mutable std::mutex liberty_mutex_;
        mutable std::shared_ptr<const le::liberty::CompiledLibraries> liberty_;
        // What liberty_ was compiled from: Root::serial() and the change-log
        // sequence it is current at.
        mutable uint64_t liberty_serial_ = 0;
        mutable uint64_t liberty_sequence_ = 0;

        struct ConnectivityEntry
        {
            le::DesignId top;
            // Sorted.
            std::vector<le::DesignId> leaf_designs;
            // The change-log sequence it is current at.
            uint64_t sequence = 0;
            std::shared_ptr<le::FlatConnectivity> snapshot;
            // A patch failed or the log moved past `sequence`: rebuild.
            bool stale = false;
        };
        // Patches `entry` up to the log's end, copying it first if held
        // elsewhere when `copy` (else leaving it); false when it is stale.
        bool patch_connectivity(ConnectivityEntry &entry, bool copy) const;
        mutable std::mutex connectivity_mutex_;
        // Most recently used first.
        mutable std::vector<ConnectivityEntry> connectivity_;

    public:
        // What "saved" means for the exit
        // confirmation. The design is unsaved once root's mutation version
        // moves past saved_mutation_version (set at creation and by a
        // successful write_db or read_db - only a .led file holds the whole
        // database, so a design read from LEF/DEF/Verilog, or written only to
        // them, is unsaved). Settings are unsaved once
        // settings_to_json no longer matches saved_settings_json (set at
        // creation, by save_settings/load_settings, and by a clean read,
        // which can fill in grid spacing in um). Maintained by api.cpp and settings.cpp.
        uint64_t saved_mutation_version = 0;
        // The native database file last read or written (read_db/write_db),
        // the GUI's File > Save target; empty until there is one.
        std::string db_path;
        // Whether the GUI asks before a Save overwrites a design file (a
        // setting, saved in settings.json).
        bool confirm_overwrite = true;
        // What keeps a register's bits apart when a schematic's registers are
        // collapsed (a setting). The collapsing takes it: what is shown already
        // doesn't change with it.
        le::schematic::RegisterSplit schematic_register_split{};
        // The GUI color theme, an index into le::kThemes (a setting).
        size_t theme = 0;
        // The units physical quantities (time, capacitance, ...) cross Tcl,
        // -filter and the Properties panel in; stored values stay SI.
        le::UserUnits user_units;
        // Grid spacing (um) from a settings file read before any
        // Technology existed to convert it to dbu - applied by api.cpp once
        // one does.
        std::optional<double> pending_minor_grid_um;
        std::optional<double> pending_major_grid_um;

        // Bumped by ExtensionContext::request_redraw (from any thread): the
        // render's extension_overlay_version, so Compose redraws.
        std::atomic<uint64_t> extension_overlay_version{0};
        std::string saved_settings_json;
        // The last loaded settings file's top-level keys this version
        // doesn't know (a JSON object, or "" for none) - written back by
        // save_settings so a newer layout_engine's settings survive a save
        // from this one.
        std::string unknown_settings_json;
        // settings.json's "extensions" sections whose extension this build
        // doesn't have (a JSON object, or empty): kept and written back, so
        // a build without an extension doesn't lose its settings.
        std::string unknown_extension_settings_json;

        // --- The schematic view ---
        // Session state: neither undoable nor saved.

        /// @brief What the schematic view shows.
        const le::schematic::Contents &schematic_contents() const { return schematic_contents_; }
        void set_schematic_contents(le::schematic::Contents contents)
        {
            schematic_contents_ = std::move(contents);
            ++schematic_version_;
        }
        /// @brief Bumped each time the contents are set.
        uint64_t schematic_version() const { return schematic_version_; }

        /// @brief What cells do, by name, which their symbols are drawn from.
        /// Kept through read_db: it is of cells, not of what is in the database.
        const le::schematic::CellLogicLibrary &cell_logic() const { return cell_logic_; }
        void set_cell_logic(le::schematic::CellLogicLibrary logic)
        {
            cell_logic_ = std::move(logic);
            ++cell_logic_version_;
        }
        /// @brief Bumped each time that is set.
        uint64_t cell_logic_version() const { return cell_logic_version_; }

        bool is_schematic_layer_visible(le::SchematicLayer layer) const { return schematic_visible_.at(static_cast<size_t>(layer)); }
        void set_schematic_layer_visible(le::SchematicLayer layer, bool visible) { schematic_visible_.at(static_cast<size_t>(layer)) = visible; }
        bool is_schematic_layer_selectable(le::SchematicLayer layer) const { return schematic_selectable_.at(static_cast<size_t>(layer)); }
        void set_schematic_layer_selectable(le::SchematicLayer layer, bool selectable)
        {
            if (le::kSchematicLayers.at(static_cast<size_t>(layer)).selectable)
                schematic_selectable_.at(static_cast<size_t>(layer)) = selectable;
        }

    private:
        static std::array<bool, le::kSchematicLayers.size()> schematic_layer_defaults(bool le::SchematicLayerInfo::*flag)
        {
            std::array<bool, le::kSchematicLayers.size()> values{};
            for (const le::SchematicLayerInfo &info : le::kSchematicLayers)
                values[static_cast<size_t>(info.layer)] = info.*flag;
            return values;
        }

        le::schematic::Contents schematic_contents_;
        uint64_t schematic_version_ = 0;
        le::schematic::CellLogicLibrary cell_logic_;
        uint64_t cell_logic_version_ = 0;
        std::array<bool, le::kSchematicLayers.size()> schematic_visible_ = schematic_layer_defaults(&le::SchematicLayerInfo::visible_by_default);
        std::array<bool, le::kSchematicLayers.size()> schematic_selectable_ = schematic_layer_defaults(&le::SchematicLayerInfo::selectable);

    public:
#include "generated/api/handle_fields.inc"
};

// Tells extensions' mutation listeners what changed since they were last
// called, if anything did. Call with no lock on `handle` held. Defined in
// extension.cpp.
void dispatch_mutation_listeners(LeHandle *handle);

