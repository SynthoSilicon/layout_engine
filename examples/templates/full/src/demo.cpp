// demo_ext's core: the register function Layout Engine calls at startup,
// and the operations its Tcl commands and GUI share.

#include "demo_ext/demo.hpp"

#include <le/extension_overlay.hpp>

#include <vector>

// Fails the build if Layout Engine's extension API moves on: the changelog in
// docs/EXTENSION_SDK.md says what to change.
static_assert(LE_EXTENSION_API_VERSION == 1, "demo_ext targets extension API v1");

namespace demo
{
    int marker_count(le::ext::ExtensionContext &ctx)
    {
        // A ReadView holds the session's lock shared for as long as it
        // lives: keep it short, and open no other view on this thread
        // meanwhile.
        const le::ext::ReadView view = ctx.read();
        const le::LayoutId layout = view.current_layout();
        if (!view.root().get_layout(layout))
            return 0;
        return static_cast<int>(view.root().get_layout_demo_markers(layout).size());
    }

    std::expected<le::DemoMarkerId, std::string> add_marker(le::ext::ExtensionContext &ctx, const std::string &name, double x_um, double y_um,
                                                              double size_um)
    {
        // write(label) makes every edit through the view one undo step,
        // named `label` in the command history. Inside a typed Tcl command,
        // which is a step already, it joins that one.
        le::ext::WriteView view = ctx.write("demo_add_marker " + name);
        // create_<type> checks the parent exists and the name is unique, and
        // returns std::expected: the id, or why not.
        const auto marker = view.create_demo_marker({.layout = view.current_layout(), .name = name});
        if (!marker)
        {
            // fail() rolls back the view's edits when it ends.
            view.fail();
            return std::unexpected(marker.error());
        }
        // build_shape takes microns and creates one Shape, owned here by the
        // marker, undoably. A Shape with no layer needs a purpose.
        const auto shape = view.build_shape(le::ShapeOwner::demo_marker(*marker))
                               .purpose(le::ShapePurpose::DEBUG)
                               .rect(x_um, y_um, x_um + size_um, y_um + size_um)
                               .create();
        if (!shape)
        {
            view.fail(); // the marker goes too
            return std::unexpected(shape.error());
        }
        ctx.with_data<State>([](State &state) { ++state.markers_added; });
        return *marker;
    }

    int clear_markers(le::ext::ExtensionContext &ctx)
    {
        // A Transaction makes the edits of every view opened while it lives
        // one undo step, for an operation that reads and writes in turns.
        le::ext::Transaction transaction = ctx.transaction("demo_clear_markers");
        std::vector<le::DemoMarkerId> markers;
        {
            const le::ext::ReadView view = ctx.read();
            const le::LayoutId layout = view.current_layout();
            if (view.root().get_layout(layout))
                markers = view.root().get_layout_demo_markers(layout);
        }
        le::ext::WriteView view = ctx.write();
        for (const le::DemoMarkerId marker : markers)
        {
            // delete_<type> also deletes what the object owns: its shapes.
            if (!view.delete_demo_marker(marker))
            {
                transaction.fail(); // rolls back the deletes already made
                return 0;
            }
        }
        return static_cast<int>(markers.size());
    }
}

namespace
{
    // demo_ext's section of settings.json:
    // {"version": 1, "show_origin": true, "marker_size_um": 1.0}. Both
    // callbacks run with the session locked: use with_data, never a view.
    nlohmann::json save_settings(le::ext::ExtensionContext &ctx)
    {
        return ctx.with_data<demo::State>([](const demo::State &state)
                                          { return nlohmann::json{{"show_origin", state.show_origin}, {"marker_size_um", state.marker_size_um}}; });
    }

    // `version` is the one the section was saved at: tolerate missing or
    // unexpected keys, and migrate an older version's here.
    void load_settings(le::ext::ExtensionContext &ctx, const nlohmann::json &section, int /*version*/)
    {
        ctx.with_data<demo::State>([&](demo::State &state)
                                   {
            if (section.contains("show_origin") && section["show_origin"].is_boolean())
                state.show_origin = section["show_origin"].get<bool>();
            if (section.contains("marker_size_um") && section["marker_size_um"].is_number())
                state.marker_size_um = section["marker_size_um"].get<double>(); });
    }

    // Draws a ring at the design's origin when it's in view. Overlays run on
    // the render thread with the session locked for reading, on every
    // redraw: read root() and with_data, never open a view, and be quick.
    void draw_origin(le::ext::OverlayContext &ctx)
    {
        if (!ctx.with_data<demo::State>([](const demo::State &state) { return state.show_origin; }))
            return;
        const le::Rect area = ctx.visible_area(); // dbu
        if (area.ll.x > 0 || area.ll.y > 0 || area.ur.x < 0 || area.ur.y < 0)
            return;
        // to_pixel maps dbu to pixels, following the view's flip.
        const BLPoint origin = ctx.to_pixel(le::Point{0, 0});
        ctx.canvas().set_stroke_style(BLRgba32(0xFF00C8FF));
        ctx.canvas().set_stroke_width(2.0);
        ctx.canvas().stroke_circle(origin.x, origin.y, 8.0);
    }

    // Called after the database changes, from any source (Tcl, the GUI,
    // undo, another extension), with what changed: once for a typed line,
    // or sooner if an extension's command or a view of its ExtensionContext
    // follows an edit in it, so the state kept here is up to date there. It
    // runs with no lock held, so it may read() and write(). Its edits join
    // the undo step of the change that triggered them. `event.replay` marks
    // an undo, a redo or a failed command's rollback: update your own state
    // then, but don't edit, since your earlier edits are replayed with it. Here it only counts marker changes, replays
    // included.
    void on_mutation(le::ext::ExtensionContext &ctx, const le::ext::MutationEvent &event)
    {
        int changes = 0;
        for (const le::ChangeLogEntry &change : event.changes)
            changes += change.klass == le::ChangeKlass::DemoMarker;
        // `everything`: too much changed to list (a file read, say).
        if (event.everything || changes > 0)
            ctx.with_data<demo::State>([&](demo::State &state) { state.marker_changes += event.everything ? 1 : changes; });
    }
}

// Called once at startup. Register what the core provides here; the GUI
// registers separately (gui/demo_gui.cpp).
void le_ext_demo_ext_register(le::ext::Registry &registry)
{
    registry.add_settings({.version = 1, .save = save_settings, .load = load_settings});
    registry.add_overlay(draw_origin);
    registry.add_mutation_listener(on_mutation);
    // A mode of your own, chosen with `set_mode demo_place` (or its button,
    // added in gui/demo_gui.cpp). Its name must not be a core mode's.
    registry.add_mode({.name = "demo_place", .description = "Click to add a marker there (demo_ext)"});
    // A computed property: worked out each time it's read, never stored.
    // get_properties, -filter {.demo_pin_count > 2} and the Properties panel
    // see it. Instance is a core class, so its name starts with your prefix.
    registry.add_property<le::InstanceId>({.name = "demo_pin_count", .description = "How many pins the instance has (demo_ext)"},
                                          [](const le::ext::ReadView &view, le::InstanceId id) -> le::ext::ComputedValue
                                          { return static_cast<int64_t>(view.root().get_instance_pins(id).size()); });
    // One that reads your own state takes an ExtensionContext first. The
    // reader holds the session's lock: use with_data and `view`, never
    // ctx.read() or ctx.write(). Layout is a core class too.
    registry.add_property<le::LayoutId>({.name = "demo_marker_changes", .description = "How many marker changes this session has seen (demo_ext)"},
                                        [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &, le::LayoutId) -> le::ext::ComputedValue
                                        { return ctx.with_data<demo::State>([](const demo::State &state)
                                                                            { return static_cast<int64_t>(state.marker_changes); }); });
}
