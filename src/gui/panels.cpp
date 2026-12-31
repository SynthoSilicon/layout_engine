#include "panels.hpp"

#include "components/icon.hpp"
#include "gui_provider.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <utility>

namespace le::gui
{
    namespace
    {
        std::vector<ExtensionWindow> &windows_storage()
        {
            static std::vector<ExtensionWindow> windows;
            return windows;
        }

        std::vector<ExtensionMenuItem> &menu_items_storage()
        {
            static std::vector<ExtensionMenuItem> items;
            return items;
        }

        std::vector<ExtensionToolbarButton> &toolbar_storage()
        {
            static std::vector<ExtensionToolbarButton> buttons;
            return buttons;
        }

        std::vector<ExtensionMode> &mode_storage()
        {
            static std::vector<ExtensionMode> modes;
            return modes;
        }

        std::vector<ExtensionKeyBinding> &key_storage()
        {
            static std::vector<ExtensionKeyBinding> bindings;
            return bindings;
        }

        std::vector<ExtensionSettingsPanel> &settings_storage()
        {
            static std::vector<ExtensionSettingsPanel> panels;
            return panels;
        }

        struct NamedFont
        {
            std::string extension;
            std::string name;
            std::string file;
            float size_px;
            ImFont *loaded = nullptr; // in the current atlas
        };
        std::vector<NamedFont> &font_storage()
        {
            static std::vector<NamedFont> fonts;
            return fonts;
        }

        // An extension's font file, or "" (with a warning) if it isn't there.
        std::string font_path(const std::string &extension, const std::string &file)
        {
            const std::string path = ext::registry().resource(extension, file);
            std::error_code ec;
            if (path.empty() || !std::filesystem::exists(path, ec))
            {
                spdlog::warn("gui: extension {}'s font {} wasn't found{}", extension, file, path.empty() ? " (its directory isn't known)" : " at " + path);
                return {};
            }
            return path;
        }
    }

    DockSlot dock_slot(ext::Dock dock)
    {
        switch (dock)
        {
        case ext::Dock::LEFT:
            return DockSlot::LEFT;
        case ext::Dock::BOTTOM:
            return DockSlot::BOTTOM;
        case ext::Dock::CENTER:
            return DockSlot::CENTER;
        case ext::Dock::RIGHT:
            break;
        }
        return DockSlot::RIGHT;
    }

    Panel *PanelList::find(const std::string &id)
    {
        for (Panel &panel : panels_)
            if (panel.id == id)
                return &panel;
        return nullptr;
    }

    bool PanelList::any_in(DockSlot slot) const
    {
        for (const Panel &panel : panels_)
            if (panel.slot == slot)
                return true;
        return false;
    }

    void PanelList::dock_panels_missing_from_saved_layout(const char *center_window) const
    {
        const auto saved_dock = [](const std::string &name) -> ImGuiID
        {
            const ImGuiWindowSettings *settings = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
            return settings != nullptr ? settings->DockId : 0;
        };
        const auto is_saved = [](const std::string &name) { return ImGui::FindWindowSettingsByID(ImHashStr(name.c_str())) != nullptr; };
        const ImGuiID center = saved_dock(center_window);
        for (const Panel &panel : panels_)
        {
            if (is_saved(panel.imgui_name()))
                continue;
            ImGuiID target = 0;
            for (const Panel &other : panels_)
                if (other.slot == panel.slot && is_saved(other.imgui_name()) && (target = saved_dock(other.imgui_name())) != 0)
                    break;
            if (target == 0)
                target = center;
            if (target != 0)
                ImGui::DockBuilderDockWindow(panel.imgui_name().c_str(), target);
        }
    }

    void PanelList::draw_window_menu_items()
    {
        for (Panel &panel : panels_)
            ImGui::MenuItem(panel.imgui_name().c_str(), nullptr, &panel.open);
    }

    void PanelList::draw()
    {
        for (Panel &panel : panels_)
        {
            if (!panel.open)
                continue;
            if (std::exchange(panel.to_front, false))
                ImGui::SetNextWindowFocus();
            // A docked tab that isn't selected is "collapsed": End without drawing.
            if (ImGui::Begin(panel.imgui_name().c_str(), &panel.open) && panel.draw)
                panel.draw();
            ImGui::End();
        }
    }

    void PanelList::read_ini_line(const char *line)
    {
        const char *equals = std::strrchr(line, '=');
        if (equals == nullptr || equals == line)
            return;
        const std::string id(line, equals);
        const bool open = std::strcmp(equals + 1, "0") != 0;
        if (Panel *panel = find(id))
            panel->open = open;
        else
            unknown_[id] = open;
    }

    std::string PanelList::ini_section() const
    {
        std::string out = "[LayoutEngine][Panels]\n";
        for (const Panel &panel : panels_)
            out += panel.id + (panel.open ? "=1\n" : "=0\n");
        for (const auto &[id, open] : unknown_)
            out += id + (open ? "=1\n" : "=0\n");
        return out + "\n";
    }

    const std::vector<ExtensionWindow> &extension_windows()
    {
        return windows_storage();
    }

    const std::vector<ExtensionMenuItem> &extension_menu_items()
    {
        return menu_items_storage();
    }

    std::vector<ExtensionMenu> extension_menus()
    {
        std::vector<ExtensionMenu> menus;
        for (const ExtensionMenuItem &registered : menu_items_storage())
        {
            auto menu = std::find_if(menus.begin(), menus.end(), [&](const ExtensionMenu &m) { return m.extension == registered.extension; });
            if (menu == menus.end())
                menu = menus.insert(menus.end(), {registered.extension, {}});
            menu->items.push_back(&registered.item);
        }
        return menus;
    }

    const std::vector<ExtensionMode> &extension_modes() { return mode_storage(); }

    const ExtensionMode *find_extension_mode(std::string_view name)
    {
        for (const ExtensionMode &registered : mode_storage())
            if (registered.mode.name == name)
                return &registered;
        return nullptr;
    }

    bool toolbar_button_shown(const ext::GuiToolbarButton &button, InteractionMode mode, std::string_view extension_mode)
    {
        if (!button.mode.empty())
            return mode == InteractionMode::EXTENSION && button.mode == extension_mode;
        uint32_t bit = ext::TOOLBAR_SELECT;
        switch (mode)
        {
        case InteractionMode::EDIT:
            bit = ext::TOOLBAR_EDIT;
            break;
        case InteractionMode::RULER:
            bit = ext::TOOLBAR_RULER;
            break;
        case InteractionMode::EXTENSION:
            bit = ext::TOOLBAR_EXTENSION_MODES;
            break;
        case InteractionMode::SELECT:
            break;
        }
        return (button.modes & bit) != 0;
    }

    bool key_binding_live(const ext::GuiKeyBinding &binding, std::string_view extension_mode)
    {
        return binding.mode.empty() || binding.mode == extension_mode;
    }

    ExtensionModeInput::Result ExtensionModeInput::frame(GuiProvider &provider, LeHandle *handle, const std::string &extension_mode,
                                                         const DesignViewInput &input, const std::function<DesignPoint(int32_t, int32_t)> &to_design)
    {
        Result result;
        if (extension_mode != current_)
        {
            if (const ExtensionMode *old = find_extension_mode(current_))
            {
                ext::ExtGuiContext context(provider, handle, old->extension);
                if (pressing_ && old->mode.on_cancel)
                    old->mode.on_cancel(context);
                if (old->mode.on_exit)
                    old->mode.on_exit(context);
            }
            current_ = extension_mode;
            pressing_ = false;
            has_last_ = false;
            provider.set_extension_mode_cursor(std::nullopt);
            if (const ExtensionMode *entered = find_extension_mode(current_); entered && entered->mode.on_enter)
            {
                ext::ExtGuiContext context(provider, handle, entered->extension);
                entered->mode.on_enter(context);
            }
        }
        if (current_.empty())
            return result;
        // In an extension mode the core leaves the left button alone, with
        // or without a GUI for it.
        result.takes_left_button = true;
        const ExtensionMode *registered = find_extension_mode(current_);
        if (!registered)
            return result;
        const ext::GuiMode &mode = registered->mode;
        ext::ExtGuiContext context(provider, handle, registered->extension);
        // Read once the handlers have run: they may change it.
        const auto finish = [&]
        {
            result.cursor = provider.extension_mode_cursor().value_or(mode.cursor);
            return result;
        };
        const auto event_at = [&](const DesignPoint &start)
        {
            const DesignPoint here = to_design(input.x_px, input.y_px);
            return ext::ModeEvent{.dbu = here.dbu, .um = here.um, .start_dbu = start.dbu, .start_um = start.um,
                                  .ctrl = input.ctrl, .shift = input.shift, .alt = input.alt};
        };
        const bool moved = !has_last_ || input.x_px != last_x_px_ || input.y_px != last_y_px_;
        last_x_px_ = input.x_px;
        last_y_px_ = input.y_px;
        has_last_ = true;

        bool just_pressed = false;
        if (!pressing_ && input.hovered && input.left_pressed)
        {
            just_pressed = true;
            pressing_ = true;
            start_x_px_ = input.x_px;
            start_y_px_ = input.y_px;
            start_ = to_design(input.x_px, input.y_px);
            if (mode.on_press)
                mode.on_press(context, event_at(start_));
        }
        else if (pressing_ && input.escape_pressed)
        {
            pressing_ = false;
            result.escape_consumed = true;
            if (mode.on_cancel)
                mode.on_cancel(context);
            return finish();
        }
        if (pressing_)
        {
            if (input.left_released)
            {
                // The core's own click threshold (input.cpp): a release
                // within 4 px of the press is a click.
                constexpr int32_t kClickThresholdPx = 4;
                const int32_t dx = input.x_px - start_x_px_;
                const int32_t dy = input.y_px - start_y_px_;
                pressing_ = false;
                ext::ModeEvent event = event_at(start_);
                event.is_click = dx * dx + dy * dy < kClickThresholdPx * kClickThresholdPx;
                if (mode.on_release)
                    mode.on_release(context, event);
            }
            else if (!input.left_down)
            {
                // The release went to another window.
                pressing_ = false;
                if (mode.on_cancel)
                    mode.on_cancel(context);
            }
            else if (moved && !just_pressed && mode.on_drag)
                mode.on_drag(context, event_at(start_));
        }
        else if (input.hovered && moved && mode.on_hover)
        {
            const DesignPoint here = to_design(input.x_px, input.y_px);
            mode.on_hover(context, event_at(here));
        }
        return finish();
    }

    const std::vector<ExtensionToolbarButton> &extension_toolbar_buttons() { return toolbar_storage(); }
    const std::vector<ExtensionKeyBinding> &extension_key_bindings() { return key_storage(); }
    const std::vector<ExtensionSettingsPanel> &extension_settings_panels() { return settings_storage(); }

    bool is_core_key(ImGuiKey key)
    {
        static constexpr ImGuiKey kCoreKeys[] = {
            ImGuiKey_Z, ImGuiKey_F, ImGuiKey_D, ImGuiKey_S, ImGuiKey_E, ImGuiKey_R, ImGuiKey_M, ImGuiKey_0, ImGuiKey_1, ImGuiKey_2,
            ImGuiKey_3, ImGuiKey_4, ImGuiKey_5, ImGuiKey_6, ImGuiKey_7, ImGuiKey_8, ImGuiKey_9, ImGuiKey_LeftArrow, ImGuiKey_RightArrow,
            ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Escape, ImGuiKey_Delete,
        };
        return std::ranges::find(kCoreKeys, key) != std::end(kCoreKeys);
    }

    void add_extension_fonts(ImFontAtlas *atlas)
    {
        for (NamedFont &font : font_storage())
        {
            const std::string path = font_path(font.extension, font.file);
            font.loaded = path.empty() ? nullptr : atlas->AddFontFromFileTTF(path.c_str(), font.size_px);
        }
    }

    void clear_extension_gui_registrations()
    {
        windows_storage().clear();
        menu_items_storage().clear();
        toolbar_storage().clear();
        mode_storage().clear();
        key_storage().clear();
        settings_storage().clear();
        font_storage().clear();
    }
}

namespace le::ext
{
    void GuiRegistry::add_window(GuiWindow window)
    {
        gui::windows_storage().push_back({extension_name_, std::move(window)});
    }

    void GuiRegistry::add_menu_item(GuiMenuItem item)
    {
        gui::menu_items_storage().push_back({extension_name_, std::move(item)});
    }

    void GuiRegistry::add_toolbar_button(GuiToolbarButton button)
    {
        gui::toolbar_storage().push_back({extension_name_, std::move(button)});
    }

    void GuiRegistry::add_key_binding(GuiKeyBinding binding)
    {
        if (gui::is_core_key(binding.key))
        {
            spdlog::warn("gui: extension {}'s shortcut on {} is ignored - Layout Engine uses that key", extension_name_, ImGui::GetKeyName(binding.key));
            return;
        }
        for (const gui::ExtensionKeyBinding &other : gui::key_storage())
            if (other.binding.key == binding.key && other.binding.ctrl == binding.ctrl && other.binding.shift == binding.shift && other.binding.alt == binding.alt &&
                (other.binding.mode.empty() || binding.mode.empty() || other.binding.mode == binding.mode))
            {
                spdlog::warn("gui: extension {}'s shortcut on {} is ignored - extension {} already uses it", extension_name_, ImGui::GetKeyName(binding.key),
                             other.extension);
                return;
            }
        gui::key_storage().push_back({extension_name_, binding});
    }

    void GuiRegistry::add_mode(GuiMode mode)
    {
        const auto &core_modes = registry().modes();
        const bool owns_it = std::ranges::any_of(core_modes, [&](const auto &registered)
                                                 { return registered.first == extension_name_ && registered.second.name == mode.name; });
        if (!owns_it)
        {
            spdlog::warn("gui: extension {}'s GUI for mode \"{}\" is ignored - it registered no mode of that name (Registry::add_mode)", extension_name_, mode.name);
            return;
        }
        if (gui::find_extension_mode(mode.name))
        {
            spdlog::warn("gui: extension {}'s GUI for mode \"{}\" is ignored - it already has one", extension_name_, mode.name);
            return;
        }
        gui::mode_storage().push_back({extension_name_, std::move(mode)});
    }

    void GuiRegistry::add_settings_panel(void (*draw)(ExtGuiContext &))
    {
        gui::settings_storage().push_back({extension_name_, draw});
    }

    void GuiRegistry::add_font(std::string name, std::string file, float size_px)
    {
        gui::font_storage().push_back({extension_name_, std::move(name), std::move(file), size_px});
    }

    void icon(IconRef icon, float size)
    {
        if (size <= 0.0f)
            size = ImGui::GetFontSize();
        const ImVec2 min = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(size, size));
        gui::draw_icon(ImGui::GetWindowDrawList(), icon, min, size, ImGui::GetColorU32(ImGuiCol_Text));
    }

    ImFont *ExtGuiContext::font(const std::string &name) const
    {
        for (const gui::NamedFont &font : gui::font_storage())
            if (font.extension == extension_name_ && font.name == name && font.loaded)
                return font.loaded;
        return ImGui::GetFont();
    }

    ExtGuiContext::ExtGuiContext(gui::GuiProvider &provider, LeHandle *handle, std::string_view extension_name)
        : provider_(provider), handle_(handle), extension_(handle, extension_name), extension_name_(extension_name)
    {
    }

    void ExtGuiContext::set_cursor(ImGuiMouseCursor cursor) { provider_.set_extension_mode_cursor(cursor); }

    void ExtGuiContext::reset_cursor() { provider_.set_extension_mode_cursor(std::nullopt); }

    std::expected<ExtGuiContext, std::string> ExtGuiContext::other(std::string_view extension) const
    {
        if (auto context = extension_.other(extension); !context)
            return std::unexpected(std::move(context.error()));
        return ExtGuiContext(provider_, handle_, extension);
    }

    bool ExtGuiContext::is_busy() const
    {
        return provider_.state().is_rendering || provider_.state().is_command_running;
    }

    int32_t ExtGuiContext::selection_count() const
    {
        return static_cast<int32_t>(provider_.state().status_bar.selection_count);
    }

    std::optional<ObjectId> ExtGuiContext::selected_object(size_t index) const
    {
        return provider_.selected_object(index);
    }

    void ExtGuiContext::run_tcl_command(const std::string &script)
    {
        provider_.run_tcl_command(script);
    }

    ReadView ExtGuiContext::read() const
    {
        return ReadView(handle_, std::try_to_lock);
    }
}
