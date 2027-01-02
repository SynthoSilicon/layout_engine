#pragma once
// Drives the whole design window as a person would, without a screen: real
// mouse and key events go in through Dear ImGui, widgets are found by the
// text they show, and the Tcl commands they queue run in a real interpreter,
// as le_shell runs them. Everything happens on the calling thread, and time
// is counted in frames, so a test does the same thing on every run.

#include "main_window.hpp"
#include "views.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct Tcl_Interp;

namespace le::gui::test
{
    /// @brief Matches any open menu or popup, in place of a window's title.
    constexpr const char *kMenu = "(menu)";
    constexpr const char *kMenuBar = "##MainMenuBar";

    /// @brief A widget as it was last drawn.
    struct Widget
    {
        ImGuiID id = 0;
        std::string window; // the panel, dialog or menu it is in
        std::string label;  // as given to Dear ImGui, with any "##id"
        ImRect rect;
        ImRect visible; // the part of its window that isn't scrolled or clipped away
        ImGuiWindow *in = nullptr;
        bool disabled = false;
        bool checked = false;
        bool open = false; // a tree node or a menu
    };

    // A wrong step (no such widget, one that is disabled, out of reach or
    // covered by another) is a test failure that says why.
    class WindowDriver
    {
    public:
        explicit WindowDriver(ImVec2 size = {1280, 800});
        ~WindowDriver();
        WindowDriver(const WindowDriver &) = delete;
        WindowDriver &operator=(const WindowDriver &) = delete;

        Session &session() { return session_; }
        MainWindow &window() { return *window_; }

        /// @brief Runs a line as if typed in le_shell, then lets the window
        /// settle. Returns its result; an error is a test failure.
        std::string tcl(const std::string &line);
        /// @brief Draws frames until nothing is left to do: queued commands,
        /// renders, a schematic being placed, a size that waits to be set.
        void settle();

        /// @brief Every widget of a window (a panel's title, kMenu or
        /// kMenuBar) showing `label`, or all of them without one.
        std::vector<Widget> widgets(const std::string &window, const std::string &label = "") const;
        /// @brief The one widget showing `label`; none or several is a failure.
        std::optional<Widget> widget(const std::string &window, const std::string &label);

        /// @brief Clicks a panel's tab, so that it is in front.
        void show_panel(const std::string &title);
        /// @brief Scrolls to the widget, moves the mouse there and clicks.
        void click(const std::string &window, const std::string &label);
        /// @brief Chooses from the menu bar: {"Window", "Reports"}.
        void choose(const std::vector<std::string> &path);
        bool is_checked(const std::string &window, const std::string &label);

        void move_to(ImVec2 at);
        void click_at(ImVec2 at, ImGuiMouseButton button = ImGuiMouseButton_Left);
        void drag(ImVec2 from, ImVec2 to, ImGuiMouseButton button = ImGuiMouseButton_Left);
        /// @brief Presses and releases a key, with modifiers as ImGuiMod_Ctrl.
        void press(ImGuiKey key, ImGuiKeyChord modifiers = 0);

        /// @brief Does `steps` as if a render took all that time: the picture
        /// stays and queued commands wait. Then lets the window settle.
        void during_render(const std::function<void()> &steps);

        /// @brief Where a point of the design, in microns, is on the screen.
        ImVec2 on_design(double x_um, double y_um);

    private:
        void frame();
        bool run_queued_commands();
        bool render_if_needed();
        void fail(const std::string &what, const std::string &window = "") const;

        Session session_;
        Tcl_Interp *interp_ = nullptr;
        ImGuiContext *context_ = nullptr;
        std::unique_ptr<MainWindow> window_;
        std::shared_ptr<const void> last_render_;
        bool rendering_ = false; // during_render
    };
}
