#pragma once
// The extension SDK's GUI side, for an extension's GUI_SOURCES (linked into
// le_shell only - an extension's core library has no GUI dependency). Draw
// with Dear ImGui (<imgui.h>) inside a window's draw function; change the
// design by running a Tcl command, so the change lands in the console's
// history and in undo like every core GUI action.

#include "le/extension.hpp"
#include "le/extension_icon.hpp"

#include <imgui.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace le::gui
{
    class GuiProvider;
}

namespace le::ext
{
    /// @brief An extension's access to the GUI's session during one draw or
    /// menu callback. Valid only for that call.
    class ExtGuiContext
    {
    public:
        ExtGuiContext(gui::GuiProvider &provider, LeHandle *handle, std::string_view extension_name);

        /// @brief A render or Tcl command is in progress, so the design may
        /// be about to change. Renders happen on every mouse move and are
        /// usually over within a frame or two, so don't flip visible UI on
        /// it (disabling a button would make it flicker).
        bool is_busy() const;

        /// @brief How many objects are selected, and the `index`th of them:
        /// a piece as its Shape or Wire, or the Row, Placement or Region;
        /// nullopt past the end.
        int32_t selection_count() const;
        std::optional<ObjectId> selected_object(size_t index) const;

        /// @brief Queues `script` for the Tcl console to run, as if typed:
        /// the way to change the design from the GUI.
        void run_tcl_command(const std::string &script);

        /// @brief A read-only view of the database, or an invalid one
        /// (`!view.valid()`) while an edit holds it: the GUI thread never
        /// waits, so draw what you had last frame instead.
        ReadView read() const;

        /// @brief This extension's per-session state, shared with its Tcl
        /// commands and overlays (ExtensionContext::data). GUI callbacks run
        /// on the GUI thread without the session lock: for state another
        /// thread also uses, use with_data<T>().
        template <class T>
        T &data()
        {
            return extension_.data<T>();
        }
        /// @brief ExtensionContext::with_data.
        template <class T, class Fn>
        decltype(auto) with_data(Fn &&fn)
        {
            return extension_.with_data<T>(std::forward<Fn>(fn));
        }

        /// @brief Redraws the design view's overlays (ExtensionContext::request_redraw).
        void request_redraw() { extension_.request_redraw(); }

        /// @brief ExtensionContext::other: a GUI context on the same session
        /// for the extension called `extension`, valid for the same call.
        std::expected<ExtGuiContext, std::string> other(std::string_view extension) const;

        /// @brief A font this extension registered with add_font, or the
        /// default font if it isn't loaded (its file is missing).
        ImFont *font(const std::string &name) const;

        /// @brief The mouse cursor over the design view while this
        /// extension's mode is current, from now until it's set again or
        /// the mode is left (GuiMode::cursor until then). Call it from a
        /// mode's handlers, e.g. on_hover for a hand over something
        /// draggable.
        void set_cursor(ImGuiMouseCursor cursor);
        /// @brief Back to GuiMode::cursor.
        void reset_cursor();

    private:
        gui::GuiProvider &provider_;
        LeHandle *handle_;
        ExtensionContext extension_;
        std::string extension_name_;
    };

    /// @brief Where a window docks in the default layout.
    enum class Dock
    {
        LEFT,   // with Browser
        RIGHT,  // a tab beside Properties/Layers/Settings
        BOTTOM, // a strip below the design view
        CENTER, // a tab beside the design view
    };

    /// @brief A dockable panel, listed in the Window menu. Its open/closed
    /// state is saved with the window layout.
    struct GuiWindow
    {
        std::string title;
        Dock dock = Dock::RIGHT;
        void (*draw)(ExtGuiContext &) = nullptr; // between ImGui::Begin and End
        bool open_by_default = true;
    };

    /// @brief An item in the Extensions menu.
    struct GuiMenuItem
    {
        std::string label;
        void (*action)(ExtGuiContext &) = nullptr;
    };

    /// @brief The design view's modes, for GuiToolbarButton::modes.
    enum ToolbarModes : uint32_t
    {
        TOOLBAR_SELECT = 1u << 0,
        TOOLBAR_EDIT = 1u << 1,
        TOOLBAR_RULER = 1u << 2,
        /// @brief Any extension's mode (GuiMode).
        TOOLBAR_EXTENSION_MODES = 1u << 3,
        TOOLBAR_ALL_MODES = TOOLBAR_SELECT | TOOLBAR_EDIT | TOOLBAR_RULER | TOOLBAR_EXTENSION_MODES,
    };

    /// @brief A button in the design view's toolbar, after the core ones.
    struct GuiToolbarButton
    {
        IconRef icon{};      // a built-in le::Icon, or one of the extension's GUI_ICONS
        std::string label;   // under the icon
        std::string tooltip; // on hover (empty: none)
        uint32_t modes = TOOLBAR_ALL_MODES;
        /// @brief An extension mode's name: shown in that mode only, and
        /// `modes` is ignored. Empty: `modes` decides.
        std::string mode;
        void (*action)(ExtGuiContext &) = nullptr;
    };

    /// @brief A shortcut, live while the mouse is over the design view (and
    /// no text field has focus). Keys the core uses - Z F D S E R M 0-9,
    /// the arrows, Escape and Delete, with any modifiers - are refused.
    struct GuiKeyBinding
    {
        ImGuiKey key = ImGuiKey_None;
        bool ctrl = false;
        bool shift = false;
        bool alt = false;
        /// @brief An extension mode's name: live in that mode only, so
        /// modes may reuse each other's keys. Empty: in every mode.
        std::string mode;
        void (*action)(ExtGuiContext &) = nullptr;
    };

    /// @brief A click, drag or hover in the design view, for a GuiMode.
    struct ModeEvent
    {
        /// @brief Where the mouse is, in database units.
        Point dbu;
        /// @brief The same in microns; nullopt until a Technology is read.
        std::optional<PointUm> um;
        /// @brief Where the left button went down (on_drag, on_release);
        /// `dbu`/`um` themselves for on_press and on_hover.
        Point start_dbu;
        std::optional<PointUm> start_um;
        /// @brief on_release: the mouse barely moved since the press - a
        /// click rather than a drag.
        bool is_click = false;
        bool ctrl = false;
        bool shift = false;
        bool alt = false;
    };

    /// @brief The GUI side of a mode the extension added with
    /// Registry::add_mode: its button below Select, Edit and Ruler, and
    /// what the left mouse button does in the design view while it's the
    /// current mode. Panning, zooming (wheel, right-drag) and the core's
    /// keys work as in any mode. Every handler is optional; like any GUI
    /// callback, change the design by run_tcl_command, so each action is in
    /// the console's history and undoes as one step, and draw previews
    /// with an overlay (Registry::add_overlay) from state in data<T>()
    /// (with_data<T>(): the overlay draws on the render thread).
    struct GuiMode
    {
        /// @brief The Registry::add_mode name this is the GUI of.
        std::string name;
        /// @brief Under its icon; the mode column fits about eight characters.
        std::string label;
        IconRef icon{};
        /// @brief On hover; empty shows the mode's name.
        std::string tooltip;
        /// @brief It became the current mode (its button, `set_mode`, ...),
        /// or stopped being it.
        void (*on_enter)(ExtGuiContext &) = nullptr;
        void (*on_exit)(ExtGuiContext &) = nullptr;
        /// @brief The left button went down over the design view.
        void (*on_press)(ExtGuiContext &, const ModeEvent &) = nullptr;
        /// @brief The mouse moved with the left button held.
        void (*on_drag)(ExtGuiContext &, const ModeEvent &) = nullptr;
        /// @brief The left button came up (ModeEvent::is_click tells a
        /// click from a drag).
        void (*on_release)(ExtGuiContext &, const ModeEvent &) = nullptr;
        /// @brief A press ended without a release: Escape, or the release
        /// went to another window.
        void (*on_cancel)(ExtGuiContext &) = nullptr;
        /// @brief The mouse moved over the design view with no button held.
        void (*on_hover)(ExtGuiContext &, const ModeEvent &) = nullptr;
        /// @brief The mouse cursor over the design view while the mode is
        /// current; a handler can change it (ExtGuiContext::set_cursor).
        ImGuiMouseCursor cursor = ImGuiMouseCursor_Arrow;
    };

    /// @brief One extension's GUI registrations, passed to its
    /// `le_ext_<name>_register_gui(GuiRegistry &)`.
    class GuiRegistry
    {
    public:
        explicit GuiRegistry(std::string extension_name) : extension_name_(std::move(extension_name)) {}

        void add_window(GuiWindow window);
        void add_menu_item(GuiMenuItem item);
        void add_toolbar_button(GuiToolbarButton button);
        void add_key_binding(GuiKeyBinding binding);
        /// @brief The GUI of a mode this extension added with
        /// Registry::add_mode; ignored, with a warning, if it added no mode
        /// of that name or already gave it a GUI.
        void add_mode(GuiMode mode);
        /// @brief A collapsible section of the Settings panel - for this
        /// extension's settings (Registry::add_settings saves them).
        void add_settings_panel(void (*draw)(ExtGuiContext &));
        /// @brief A font for this extension's windows, fetched with
        /// ExtGuiContext::font(name). `file` is relative to the extension's
        /// directory (a resource).
        void add_font(std::string name, std::string file, float size_px);

    private:
        std::string extension_name_;
    };

    /// @brief Draws `icon` (built-in or one of the extension's GUI_ICONS)
    /// as an ImGui item `size` px square (0: the current font size) in the
    /// text color - beside a label, `ImGui::SameLine()`.
    void icon(IconRef icon, float size = 0.0f);

    /// @brief Calls each extension's `le_ext_<name>_register_gui` (those
    /// with GUI_SOURCES), in dependency order - generated; le_shell calls it
    /// once at startup. Idempotent.
    void register_all_gui();
}
