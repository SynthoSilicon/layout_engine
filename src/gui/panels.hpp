#pragma once
// The dockable panels (every window but the design view): the core ones and
// those extensions register, drawn the same way, toggled from the Window
// menu, with their open/closed state saved in the window layout file. Uses
// Dear ImGui only (no GLFW), so it runs headless in tests.

#include "le/extension_gui.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace le::gui
{
    /// @brief Where a panel goes in the default dock layout.
    enum class DockSlot
    {
        LEFT,
        LEFT_BOTTOM, // below LEFT
        RIGHT,
        BOTTOM, // below the design view; split off only if a panel asks for it
        CENTER,
    };

    DockSlot dock_slot(ext::Dock dock);

    struct Panel
    {
        std::string title; // the tab and Window menu text
        std::string id;    // unique; the saved open state's key and the ImGui ID
        DockSlot slot = DockSlot::RIGHT;
        std::function<void()> draw;
        bool open = true;
        bool to_front = false; // its tab is brought to the front when next drawn

        /// @brief The ImGui window name: the title, plus "###id" when they differ.
        std::string imgui_name() const { return title == id ? title : title + "###" + id; }
    };

    class PanelList
    {
    public:
        void add(Panel panel) { panels_.push_back(std::move(panel)); }
        const std::vector<Panel> &panels() const { return panels_; }
        Panel *find(const std::string &id);
        bool any_in(DockSlot slot) const;

        /// @brief One checkable item per panel; call inside a BeginMenu.
        void draw_window_menu_items();
        /// @brief Begin/draw/End for each open panel, each with a close button.
        void draw();

        /// @brief After a saved dock layout loads (before the first Begin):
        /// docks each panel the layout has never seen beside a panel of the
        /// same slot that it has, else beside `center_window` (the design
        /// view) - without this a newly added panel would open floating.
        void dock_panels_missing_from_saved_layout(const char *center_window) const;

        /// @brief The [LayoutEngine][Panels] ini section: one `id=0|1` line
        /// per panel. Lines for panels this build doesn't have are kept
        /// and written back, so a build without an extension doesn't
        /// forget its windows.
        void read_ini_line(const char *line);
        std::string ini_section() const;

    private:
        std::vector<Panel> panels_;
        std::map<std::string, bool> unknown_;
    };

    /// @brief What extensions registered (register_all_gui), in order.
    struct ExtensionWindow
    {
        std::string extension;
        ext::GuiWindow window;
    };
    struct ExtensionMenuItem
    {
        std::string extension;
        ext::GuiMenuItem item;
    };
    const std::vector<ExtensionWindow> &extension_windows();
    const std::vector<ExtensionMenuItem> &extension_menu_items();

    /// @brief The Extensions menu's submenus: one per extension with menu
    /// items, in registration order, each with its items in order.
    struct ExtensionMenu
    {
        std::string extension;
        std::vector<const ext::GuiMenuItem *> items;
    };
    std::vector<ExtensionMenu> extension_menus();

    struct ExtensionToolbarButton
    {
        std::string extension;
        ext::GuiToolbarButton button;
    };
    struct ExtensionKeyBinding
    {
        std::string extension;
        ext::GuiKeyBinding binding;
    };
    struct ExtensionSettingsPanel
    {
        std::string extension;
        void (*draw)(ext::ExtGuiContext &);
    };
    struct ExtensionMode
    {
        std::string extension;
        ext::GuiMode mode;
    };
    const std::vector<ExtensionToolbarButton> &extension_toolbar_buttons();
    const std::vector<ExtensionKeyBinding> &extension_key_bindings();
    const std::vector<ExtensionSettingsPanel> &extension_settings_panels();
    /// @brief Every extension mode with a GUI (GuiRegistry::add_mode), in registration order.
    const std::vector<ExtensionMode> &extension_modes();
    /// @brief The GUI of the extension mode `name`, or nullptr.
    const ExtensionMode *find_extension_mode(std::string_view name);

    /// @brief Whether `button` shows in the toolbar in `mode` (and, for
    /// InteractionMode::EXTENSION, the extension mode `extension_mode`).
    bool toolbar_button_shown(const ext::GuiToolbarButton &button, InteractionMode mode, std::string_view extension_mode);
    /// @brief Whether `binding` is live in the current extension mode
    /// `extension_mode` (empty in a core mode).
    bool key_binding_live(const ext::GuiKeyBinding &binding, std::string_view extension_mode);

    /// @brief One frame of the design view's mouse, as ExtensionModeInput reads it.
    struct DesignViewInput
    {
        bool hovered = false;
        /// @brief The mouse, in the design view's pixels (top-left origin).
        int32_t x_px = 0;
        int32_t y_px = 0;
        bool left_pressed = false;  // went down this frame
        bool left_down = false;     // is held
        bool left_released = false; // came up this frame
        bool escape_pressed = false;
        bool ctrl = false;
        bool shift = false;
        bool alt = false;
    };

    /// @brief A design-view pixel in the design's coordinates.
    struct DesignPoint
    {
        Point dbu;
        std::optional<PointUm> um; // nullopt until a Technology is read
    };

    /// @brief Calls the current extension mode's GuiMode handlers from the
    /// design view's mouse, one frame at a time; kept per window.
    class ExtensionModeInput
    {
    public:
        /// @brief This frame's handlers for `extension_mode` (the current
        /// extension mode, empty in a core mode): its on_exit and the new
        /// one's on_enter when it changed since the last frame, then
        /// press, drag, release, cancel or hover. `to_design` converts a
        /// pixel.
        struct Result
        {
            /// @brief An extension mode is current: the core gets no
            /// left-button gesture.
            bool takes_left_button = false;
            /// @brief Escape cancelled a press; the core shouldn't act on it too.
            bool escape_consumed = false;
            /// @brief The cursor to show over the design view (an
            /// ImGuiMouseCursor): the mode's, or what its handlers set.
            /// nullopt in a core mode or one with no GUI.
            std::optional<int> cursor;
        };
        Result frame(GuiProvider &provider, LeHandle *handle, const std::string &extension_mode, const DesignViewInput &input,
                     const std::function<DesignPoint(int32_t, int32_t)> &to_design);

    private:
        std::string current_;
        bool pressing_ = false;
        int32_t start_x_px_ = 0;
        int32_t start_y_px_ = 0;
        DesignPoint start_;
        int32_t last_x_px_ = 0;
        int32_t last_y_px_ = 0;
        bool has_last_ = false;
    };

    /// @brief Whether the core's own shortcuts use `key` (with any modifiers).
    bool is_core_key(ImGuiKey key);

    /// @brief Adds every extension's named font (add_font) to `atlas`, for
    /// ExtGuiContext::font. Call once per atlas, before it's built.
    void add_extension_fonts(ImFontAtlas *atlas);
    /// @brief Forgets every registration - for tests.
    void clear_extension_gui_registrations();
}
