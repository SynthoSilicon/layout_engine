#include "mode_toolbar.hpp"

#include "compact_button.hpp"
#include "gui_provider.hpp"
#include "imgui.h"

#include <cstdint>
#include <string>

namespace le::gui
{
    namespace
    {
        // Labeled icons; le_gui.cpp's mode_toolbar_row is sized for
        // kLabeledIconButtonHeight plus its padding.
        constexpr float kButtonMinWidth = 56.0f;

        // Hover shows `shortcut` (none -> no tooltip), or `disabled_reason`
        // in its place while the button is disabled.
        void draw_tooltip(const char *shortcut, const char *disabled_reason = nullptr)
        {
            if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                return;
            if (disabled_reason != nullptr)
                ImGui::SetTooltip("%s", disabled_reason);
            else if (shortcut != nullptr && shortcut[0] != '\0')
                ImGui::SetTooltip("%s", shortcut);
        }

        // No resting background (matching mode_selector.cpp's unselected
        // buttons) - every button here is a momentary action, so
        // ButtonHovered/ButtonActive alone give it a press/hover cue.
        // `disabled_reason` non-null greys it out and replaces its tooltip.
        bool draw_button(ext::IconRef icon, const char *label, const char *shortcut, const char *disabled_reason = nullptr)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::BeginDisabled(disabled_reason != nullptr);
            const bool clicked = labeled_icon_button(icon, label, label, kButtonMinWidth);
            ImGui::EndDisabled();
            ImGui::PopStyleColor();
            draw_tooltip(shortcut, disabled_reason);
            return clicked;
        }

        // An Edit-mode tool button (Move, Resize) - highlighted while its
        // tool is armed. Same "optimistic until confirmed" reasoning as
        // mode_selector.cpp's own draw_mode_button: arming is enqueued, not
        // applied synchronously, so re-reading the armed state on the very
        // next frame would otherwise flicker the button back to unarmed
        // until the queued command lands. Armed keeps a permanent
        // highlighted background (compact_button.hpp's own
        // kSelectedIconButtonColor); unarmed draws only the icon.
        // Clicking while armed is a no-op - a plain `!armed` guard rather
        // than BeginDisabled(armed), which would also fade the icon.
        // A pending arm the backend refuses (nothing suitable selected)
        // never shows up as armed - it expires after this many frames
        // rather than leaving the button highlighted forever.
        constexpr int kPendingArmFrames = 30;

        struct ToolButtonState
        {
            bool has_pending = false;
            int pending_since_frame = 0;
        };

        template <typename OnArm>
        void draw_tool_button(Icon icon, const char *label, const char *shortcut, bool backend_armed, ToolButtonState &state, OnArm on_arm,
                              const char *disabled_reason = nullptr)
        {
            if (state.has_pending && (backend_armed || ImGui::GetFrameCount() - state.pending_since_frame > kPendingArmFrames))
                state.has_pending = false;
            const bool armed = state.has_pending || backend_armed;

            ImGui::PushStyleColor(ImGuiCol_Button, armed ? kSelectedIconButtonColor : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::BeginDisabled(disabled_reason != nullptr);
            const bool clicked = labeled_icon_button(icon, label, label, kButtonMinWidth);
            ImGui::EndDisabled();
            ImGui::PopStyleColor();
            draw_tooltip(shortcut, disabled_reason);
            if (clicked && !armed)
            {
                on_arm();
                state.has_pending = true;
                state.pending_since_frame = ImGui::GetFrameCount();
            }
        }
    }

    bool draw_toolbar_button(ext::IconRef icon, const char *label, const char *tooltip) { return draw_button(icon, label, tooltip); }

    void draw_mode_toolbar(GuiProvider &provider, const std::function<void()> &extra)
    {
        const InteractionMode mode = provider.state().mode;
        switch (mode)
        {
        case InteractionMode::SELECT:
            if (draw_button(Icon::SelectNone, "Deselect All", "ctrl-d"))
                provider.deselect_all();
            break;

        case InteractionMode::EDIT:
        {
            static ToolButtonState move_state;
            // arm_move refuses placements selected alongside anything
            // else - they snap differently.
            const size_t placement_count = provider.state().placement_move.selected_count;
            // arm_move also refuses FIXED and COVER placements.
            const bool mixed_selection = placement_count > 0 && provider.state().status_bar.selection_count > placement_count;
            const bool locked = placement_count > 0 && provider.state().placement_move.locked_count > 0;
            draw_tool_button(Icon::Move, "Move", "ctrl-m", provider.state().is_move_armed, move_state,
                             [&]
                             { provider.arm_move(); },
                             mixed_selection ? "Not available with placements and other objects selected together"
                             : locked        ? "Unlock FIXED or COVER placements first"
                                             : nullptr);
            ImGui::SameLine();
            // Resize: click an edge of a selected shape, then click again
            // to place it; its snap options appear in the secondary
            // toolbar while armed.
            static ToolButtonState resize_state;
            draw_tool_button(Icon::Resize, "Resize", "ctrl-r", provider.state().is_resize_armed, resize_state,
                             [&]
                             { provider.arm_resize(); },
                             // arm_resize refuses a selection with a
                             // placement in it.
                             provider.state().placement_move.selected_count > 0 ? "Not available while a placement is selected" : nullptr);

            // Delete: removes the selected shape pieces (and any shape left
            // empty), never their owners, and selected rendered objects
            // whole.
            ImGui::SameLine();
            if (draw_button(Icon::Delete, "Delete", "Del",
                            provider.state().deletable_count == 0 ? "Select shapes to delete first" : nullptr))
                provider.delete_selected_pieces();

            // Lock: fixes the selected placements in place; once every one
            // is FIXED it becomes Unlock, which makes them PLACED again.
            // Disabled while a Move is under way.
            ImGui::SameLine();
            const bool all_fixed = placement_count > 0 && provider.state().placement_move.all_fixed;
            if (draw_button(all_fixed ? Icon::Unlock : Icon::Lock, all_fixed ? "Unlock" : "Lock", nullptr,
                            placement_count == 0                             ? "Select placements to lock or unlock first"
                            : provider.state().placement_move.is_move_anchored ? "Not available while moving (Esc to cancel the move)"
                                                                               : nullptr))
                provider.set_selected_placements_fixed(!all_fixed);

            // No Rotate/Align buttons until those features exist.
            ImGui::SameLine();
            if (draw_button(Icon::SelectNone, "Deselect All", "ctrl-d"))
                provider.deselect_all();
            ImGui::SameLine();
            if (draw_button(Icon::Undo, "Undo", "ctrl-z"))
                provider.undo();
            ImGui::SameLine();
            if (draw_button(Icon::Redo, "Redo", "shift-ctrl-z"))
                provider.redo();
            break;
        }

        case InteractionMode::RULER:
            if (draw_button(Icon::ClearRulers, "Clear Rulers", nullptr))
                provider.clear_rulers();
            break;

        case InteractionMode::EXTENSION:
            break; // only the extensions' own buttons (`extra`)
        }
        if (extra)
            extra();
    }
}
