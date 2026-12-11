// demo_ext's GUI (GUI_SOURCES, linked into le_shell only): a window, an
// Extensions menu item, a toolbar button, a shortcut, a Settings panel
// section and a mode, drawn with Dear ImGui. Everything here runs on the
// GUI thread.
//
// The GUI changes the design through Tcl commands (run_tcl_command), so
// each change shows in the console's history and is one undo step, just as
// if it were typed.

#include "demo_ext/demo.hpp"
#include "demo_ext/icons.hpp" // generated from gui/icons.svg (GUI_ICONS)

#include <le/extension_gui.hpp>

#include <imgui.h>

#include <format>
#include <string>

namespace
{
    // What the window keeps between frames, per session. Only the GUI
    // thread uses it, so data<T>() needs no lock.
    struct WindowState
    {
        int marker_count = 0;
        int added = 0; // numbers the markers the GUI adds
    };

    // Queues `demo_add_marker gui<n>` for the console: safe to call
    // mid-render, it runs when the console is free.
    void add_marker(le::ext::ExtGuiContext &ctx)
    {
        WindowState &window = ctx.data<WindowState>();
        const double size = ctx.with_data<demo::State>([](const demo::State &state) { return state.marker_size_um; });
        ctx.run_tcl_command("demo_add_marker gui" + std::to_string(++window.added) + " -at {" + std::to_string(window.added * 2 * size) + " 0} -size " +
                            std::to_string(size));
    }

    void draw_window(le::ext::ExtGuiContext &ctx)
    {
        // read() never waits: while an edit holds the database it returns
        // an invalid view, so show the last count until it's free.
        WindowState &window = ctx.data<WindowState>();
        if (const le::ext::ReadView view = ctx.read(); view.valid())
        {
            const le::LayoutId layout = view.current_layout();
            window.marker_count = view.root().get_layout(layout) ? static_cast<int>(view.root().get_layout_demo_markers(layout).size()) : 0;
        }
        ImGui::Text("Markers in this layout: %d", window.marker_count);
        ImGui::Text("Marker changes seen: %d", ctx.with_data<demo::State>([](const demo::State &state) { return state.marker_changes; }));
        ImGui::Text("Selected objects: %d", ctx.selection_count());
        if (ImGui::Button("Add a marker"))
            add_marker(ctx);
        ImGui::SameLine();
        if (ImGui::Button("Clear markers"))
            ctx.run_tcl_command("demo_clear_markers");
    }

    // The demo_place mode: a click adds a marker centred on it. Edits go
    // through Tcl, like every GUI edit; a drag would come with on_drag.
    void place_marker(le::ext::ExtGuiContext &ctx, const le::ext::ModeEvent &event)
    {
        if (!event.is_click || !event.um)
            return; // a drag, or no Technology (so no microns) yet
        WindowState &window = ctx.data<WindowState>();
        const double size = ctx.with_data<demo::State>([](const demo::State &state) { return state.marker_size_um; });
        ctx.run_tcl_command(std::format("demo_add_marker gui{} -at {{{} {}}} -size {}", ++window.added, event.um->x - size / 2, event.um->y - size / 2, size));
    }

    // demo_ext's section of the Settings panel. The values are saved by the
    // add_settings callbacks in src/demo.cpp.
    void draw_settings(le::ext::ExtGuiContext &ctx)
    {
        demo::State settings = ctx.with_data<demo::State>([](const demo::State &state) { return state; });
        bool changed = ImGui::Checkbox("Mark the origin", &settings.show_origin);
        changed |= ImGui::InputDouble("Marker size (um)", &settings.marker_size_um, 0.5, 1.0, "%.3f");
        if (!changed)
            return;
        ctx.with_data<demo::State>([&](demo::State &state)
                                   {
            state.show_origin = settings.show_origin;
            state.marker_size_um = settings.marker_size_um > 0 ? settings.marker_size_um : state.marker_size_um; });
        // Only demo_ext's own state changed, which the view doesn't watch.
        ctx.request_redraw();
    }
}

// Called once at startup, in le_shell only.
void le_ext_demo_ext_register_gui(le::ext::GuiRegistry &registry)
{
    // Listed in the Window menu; its open state is saved with the layout.
    registry.add_window({.title = "Demo", .dock = le::ext::Dock::RIGHT, .draw = draw_window});
    // Extensions -> demo_ext -> Add a marker.
    registry.add_menu_item({.label = "Add a marker", .action = add_marker});
    // After the core buttons in the design view's toolbar; `modes` picks
    // the modes it shows in.
    registry.add_toolbar_button({.icon = le::Icon::AddDocument, .label = "Marker", .tooltip = "Add a marker (demo_ext) - K", .action = add_marker});
    // Live while the mouse is over the design view. Keys the core uses are
    // refused, and logged.
    registry.add_key_binding({.key = ImGuiKey_K, .action = add_marker});
    registry.add_settings_panel(draw_settings);
    // The button and mouse handling for the demo_place mode registered in
    // src/demo.cpp: a button in the mode column, with your own icon. While
    // it's current the core leaves clicks and drags in the view to you
    // (on_press/on_drag/on_release/on_cancel/on_hover); pan and zoom stay.
    registry.add_mode({.name = "demo_place",
                       .label = "Place",
                       .icon = demo_ext::icons::icon(demo_ext::icons::Icon::Place),
                       .tooltip = "Click to add a marker (demo_ext)",
                       .on_release = place_marker});
    // add_font(name, file, size) adds a font for your windows (ctx.font(name));
    // list the file under `resources` in le_extension.toml.
}
