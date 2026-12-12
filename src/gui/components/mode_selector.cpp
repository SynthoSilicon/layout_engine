#include "mode_selector.hpp"

#include "compact_button.hpp"
#include "gui_provider.hpp"
#include "imgui.h"
#include "panels.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace le::gui
{
    namespace
    {
        const char *mode_keyword(InteractionMode mode)
        {
            switch (mode)
            {
            case InteractionMode::SELECT:
                return "select";
            case InteractionMode::EDIT:
                return "edit";
            case InteractionMode::RULER:
                return "ruler";
            default:
                return "select";
            }
        }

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

        Icon mode_icon(InteractionMode mode)
        {
            switch (mode)
            {
            case InteractionMode::SELECT:
                return Icon::Select;
            case InteractionMode::EDIT:
                return Icon::Edit;
            case InteractionMode::RULER:
                return Icon::Ruler;
            default:
                return Icon::Select;
            }
        }

        const char *mode_shortcut(InteractionMode mode)
        {
            switch (mode)
            {
            case InteractionMode::SELECT:
                return "s";
            case InteractionMode::EDIT:
                return "e";
            case InteractionMode::RULER:
                return "r";
            default:
                return "";
            }
        }

        // Fills le_gui.cpp's 64px-wide mode_selector_column child (48 +
        // its 8px WindowPadding on each side); every mode label fits.
        constexpr float kButtonWidth = 48.0f;

        // A mode's key: a core mode's keyword, or an extension mode's name
        // (Registry::add_mode refuses the core keywords, so they can't clash).
        std::string current_mode_key(const GuiProvider &provider)
        {
            const InteractionMode mode = provider.state().mode;
            return mode == InteractionMode::EXTENSION ? provider.state().extension_mode : mode_keyword(mode);
        }

        // Same "optimistic until confirmed" reasoning as
        // layer_manager.cpp's own draw_optimistic_checkbox/hierarchy
        // depth field - set_mode is enqueued (evaluated on le_shell's
        // own console thread up to ~100ms later), so re-reading
        // the mode on the very next frame would otherwise flicker
        // the highlighted button back to the old mode until that lands.
        // `choose` queues the switch.
        void draw_mode_button(const std::string &key, ext::IconRef icon, const char *label, const char *tooltip, const std::string &display_key,
                              bool &has_pending, std::string &pending, const std::function<void()> &choose)
        {
            const bool selected = display_key == key;
            // Selected keeps a permanent highlighted background (a
            // neutral dark gray - compact_button.hpp's own
            // kSelectedIconButtonColor, not the theme's own
            // ButtonActive); unselected now draws no resting background
            // at all - only the icon - so ButtonHovered/ButtonActive
            // stay themed for hover/press feedback but the idle state is
            // fully transparent.
            ImGui::PushStyleColor(ImGuiCol_Button,
                                   selected ? kSelectedIconButtonColor
                                            : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            const bool clicked = labeled_icon_button(icon, label, "mode_" + key, kButtonWidth);
            // Clicking the already-active mode is a no-op - guarded with
            // a plain `!selected`
            // check rather than wrapping the button in BeginDisabled(selected)
            // (the more obvious-looking way to express "already active,
            // ignore clicks"), because BeginDisabled also multiplies
            // everything drawn inside it by style.Alpha * DisabledAlpha
            // (60% by default) - it faded the icon itself along
            // with disabling the click, a real reported bug (measured:
            // (156,160,163) selected vs (230,237,242) unselected, not
            // just a duller background).
            if (clicked && !selected)
            {
                choose();
                has_pending = true;
                pending = key;
            }
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && tooltip[0] != '\0')
            {
                ImGui::SetTooltip("%s", tooltip);
            }
        }
    }

    void draw_mode_selector(GuiProvider &provider)
    {
        static bool has_pending_mode = false;
        static std::string pending_mode;

        const std::string backend_mode = current_mode_key(provider);
        if (has_pending_mode && backend_mode == pending_mode)
        {
            has_pending_mode = false;
        }
        const std::string display_mode = has_pending_mode ? pending_mode : backend_mode;

        bool first = true;
        for (const InteractionMode mode : {InteractionMode::SELECT, InteractionMode::EDIT, InteractionMode::RULER})
        {
            if (!first)
                ImGui::Spacing();
            first = false;
            draw_mode_button(mode_keyword(mode), mode_icon(mode), mode_label(mode), mode_shortcut(mode), display_mode, has_pending_mode, pending_mode,
                             [&provider, mode] { provider.set_mode(mode); });
        }
        // Extensions' modes (GuiRegistry::add_mode), in registration order.
        for (const ExtensionMode &registered : extension_modes())
        {
            const ext::GuiMode &mode = registered.mode;
            ImGui::Spacing();
            draw_mode_button(mode.name, mode.icon, mode.label.c_str(), mode.tooltip.empty() ? mode.name.c_str() : mode.tooltip.c_str(), display_mode,
                             has_pending_mode, pending_mode, [&provider, name = mode.name] { provider.set_extension_mode(name); });
        }
    }
}
