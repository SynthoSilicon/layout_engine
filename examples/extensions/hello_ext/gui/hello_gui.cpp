// hello_ext's GUI: a "Hello" window and an Extensions menu item. Edits go
// through Tcl commands, so they show in the console and undo like any other.

#include "hello_ext/hello.hpp"
#include "hello_ext/icons.hpp" // generated from gui/icons.svg (GUI_ICONS)

#include <le/extension_gui.hpp>

#include <imgui.h>

#include <algorithm>
#include <format>

namespace
{
    // What the window remembers between frames, per session.
    struct WindowState
    {
        int library_count = 0;
        int added = 0; // numbers the libraries the GUI adds
        int marks = 0;  // numbers the markers the hello_mark mode adds
    };

    // Adds "hello_<library_name><n>", as a Tcl command (so it's in the
    // console history and undo).
    void add_library(le::ext::ExtGuiContext &ctx)
    {
        WindowState &state = ctx.data<WindowState>();
        const std::string name = ctx.with_data<hello::State>([](const hello::State &hello) { return hello.library_name; });
        ctx.run_tcl_command("hello_add_library " + name + std::to_string(++state.added));
    }

    void draw_hello_window(le::ext::ExtGuiContext &ctx)
    {
        // The read view can't be had while an edit holds the database; show
        // the last count until it can.
        WindowState &state = ctx.data<WindowState>();
        if (const le::ext::ReadView view = ctx.read(); view.valid())
            state.library_count = static_cast<int>(view.root().get_library_ids().size());
        ImGui::Text("Libraries: %d", state.library_count);
        ImGui::Text("Libraries added this session: %d", ctx.with_data<hello::State>([](const hello::State &hello) { return hello.libraries_added; }));
        ImGui::Text("Selected objects: %d", ctx.selection_count());
        // Queued, so it's safe to click mid-render: it runs when the console is free.
        if (ImGui::Button("Add library"))
            add_library(ctx);
    }

    // The hello_mark mode: a drag previews its rectangle (the overlay draws
    // State::mark_preview), and the release adds a marker over it - a click,
    // a 1 um square - as one Tcl script, so it's one undo step.
    void preview_mark(le::ext::ExtGuiContext &ctx, const le::ext::ModeEvent &event)
    {
        const le::Rect rect{{std::min(event.start_dbu.x, event.dbu.x), std::min(event.start_dbu.y, event.dbu.y)},
                            {std::max(event.start_dbu.x, event.dbu.x), std::max(event.start_dbu.y, event.dbu.y)}};
        ctx.with_data<hello::State>([&](hello::State &hello) { hello.mark_preview = rect; });
        ctx.request_redraw();
    }

    void clear_mark_preview(le::ext::ExtGuiContext &ctx)
    {
        ctx.with_data<hello::State>([](hello::State &hello) { hello.mark_preview.reset(); });
        ctx.request_redraw();
    }

    void add_mark(le::ext::ExtGuiContext &ctx, const le::ext::ModeEvent &event)
    {
        clear_mark_preview(ctx);
        if (!event.um || !event.start_um)
            return; // no Technology, so no microns
        double llx = std::min(event.start_um->x, event.um->x), lly = std::min(event.start_um->y, event.um->y);
        double urx = std::max(event.start_um->x, event.um->x), ury = std::max(event.start_um->y, event.um->y);
        if (event.is_click)
        {
            llx = event.um->x - 0.5, lly = event.um->y - 0.5;
            urx = event.um->x + 0.5, ury = event.um->y + 0.5;
        }
        const std::string name = std::format("mark{}", ++ctx.data<WindowState>().marks);
        ctx.run_tcl_command(std::format("create_shape -hello_marker [create_hello_marker -layout [current_layout] -name {}] "
                                        "-purpose DEBUG -rects {{{{{{{} {}}} {{{} {}}}}}}}",
                                        name, llx, lly, urx, ury));
    }

    // hello_ext's section of the Settings panel.
    void draw_settings(le::ext::ExtGuiContext &ctx)
    {
        char buffer[64] = {};
        ctx.with_data<hello::State>([&](const hello::State &hello) { hello.library_name.copy(buffer, sizeof(buffer) - 1); });
        if (ImGui::InputText("Library name", buffer, sizeof(buffer)))
            ctx.with_data<hello::State>([&](hello::State &hello) { hello.library_name = buffer; });
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Libraries added from the GUI are named hello_<this><n>");
    }
}

void le_ext_hello_ext_register_gui(le::ext::GuiRegistry &registry)
{
    registry.add_window({.title = "Hello", .dock = le::ext::Dock::RIGHT, .draw = draw_hello_window});
    registry.add_menu_item({.label = "Add a library", .action = add_library});
    // Not a database change, so the overlay is asked to redraw.
    registry.add_menu_item({.label = "Show/hide the origin marker", .action = [](le::ext::ExtGuiContext &ctx) {
                                ctx.with_data<hello::State>([](hello::State &hello) { hello.show_origin = !hello.show_origin; });
                                ctx.request_redraw();
                            }});
    registry.add_toolbar_button({.icon = le::Icon::AddDocument, .label = "Hello", .tooltip = "Add a library (hello_ext) - H", .action = add_library});
    registry.add_key_binding({.key = ImGuiKey_H, .action = add_library});
    registry.add_settings_panel(draw_settings);

    // The hello_mark mode registered in hello.cpp: its button in the mode
    // column, with an icon from this extension's own sheet.
    registry.add_mode({.name = "hello_mark",
                       .label = "Mark",
                       .icon = hello_ext::icons::icon(hello_ext::icons::Icon::Mark),
                       .tooltip = "Drag a rectangle to add a marker (hello_ext)",
                       .on_press = preview_mark,
                       .on_drag = preview_mark,
                       .on_release = add_mark,
                       .on_cancel = clear_mark_preview,
                       .cursor = ImGuiMouseCursor_Hand});
    // Shown only in that mode.
    registry.add_toolbar_button({.icon = le::Icon::Delete,
                                 .label = "Undo mark",
                                 .tooltip = "Undo the last edit (hello_ext)",
                                 .mode = "hello_mark",
                                 .action = [](le::ext::ExtGuiContext &ctx) { ctx.run_tcl_command("undo"); }});
}
