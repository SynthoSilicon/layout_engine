#include "status_bar.hpp"

#include "gui_provider.hpp"
#include "imgui.h"
#include "panels.hpp"

#include <cstdio>

namespace le::gui
{
    namespace
    {
        const char *mode_label(InteractionMode mode)
        {
            switch (mode)
            {
            case InteractionMode::SELECT:
                return "Select";
            case InteractionMode::EDIT:
                return "Edit";
            case InteractionMode::RULER:
                return "Ruler";
            default:
                return "?";
            }
        }
    }

    // A 2-column table (mode | coordinates+selection) - the stretching
    // first column pushes the fixed-width second one flush against the
    // table's own right edge (`width`, matching the outer table size
    // passed below). The mode's instructions are shown in the Info panel
    // (info_panel.hpp), where a long one isn't clipped.
    void draw_status_bar(GuiProvider &provider, float width)
    {
        const GuiProvider::State &state = provider.state();
        ImGui::Separator();

        // A small left/right inset - the caller's own window has zero
        // WindowPadding (le_gui.cpp's own comment on why), so without
        // this the row's own text would sit flush against the window's
        // physical edges.
        constexpr float kHorizontalInset = 8.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + kHorizontalInset);
        const float table_width = width - (2.0f * kHorizontalInset);

        if (!ImGui::BeginTable(
                "status_bar_row", 2,
                ImGuiTableFlags_SizingFixedFit,
                ImVec2(table_width, 0.0f)))
        {
            return;
        }
        ImGui::TableSetupColumn("mode", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("coords", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);
        if (state.mode == InteractionMode::EXTENSION)
        {
            // An extension's mode: its button's label, else its name.
            const ExtensionMode *registered = find_extension_mode(state.extension_mode);
            ImGui::Text("Mode: %s", registered && !registered->mode.label.empty() ? registered->mode.label.c_str() : state.extension_mode.c_str());
        }
        else
            ImGui::Text("Mode: %s", mode_label(state.mode));
        // No render-in-progress marker here - a text marker toggling every
        // render reads as flicker; le_gui.cpp's "rendering..." corner
        // overlay on the design view covers that signal.

        ImGui::TableSetColumnIndex(1);
        const std::optional<PointUm> &pos = state.status_bar.snapped_mouse_position;
        char coords_text[64];
        if (pos)
        {
            std::snprintf(coords_text, sizeof(coords_text), "X: %.3f Y: %.3f", pos->x, pos->y);
        }
        else
        {
            std::snprintf(coords_text, sizeof(coords_text), "X: - Y: -");
        }
        ImGui::Text("%s   Selected: %zu", coords_text, state.status_bar.selection_count);

        ImGui::EndTable();
    }
}
