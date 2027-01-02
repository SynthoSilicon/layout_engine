#pragma once
// Everything in the design window, one frame at a time: the menu bar, the
// dock layout, the panels, the design view with its input, and the close
// dialog. Uses Dear ImGui only (no GLFW or OpenGL), so it runs headless in
// tests; le_gui.cpp gives it a real window.

#include "gui_provider.hpp"
#include "panels.hpp"

#include "imgui.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace le::gui
{
    /// @brief The latest render of the design view: a render thread publishes
    /// into it while the GUI thread goes on polling input and drawing the
    /// window, however long a render takes.
    struct RenderMailbox
    {
        std::mutex mutex;
        std::vector<uint8_t> pixels; // a copy, made opaque for ImGui's straight-alpha blending
        int width = 0;
        int height = 0;
        int64_t row_bytes = 0;
        ViewState view;          // what they show and where
        uint64_t generation = 0; // goes up with each render, so an unchanged one isn't uploaded again

        /// @brief Takes a render's pixels, under `mutex`; an empty one is ignored.
        void publish(const RenderedFrame &frame);
    };

    /// @brief How the window is closing.
    enum class CloseChoice
    {
        NONE,
        CLOSE_WINDOW, // le_shell keeps running; show_gui reopens it
        EXIT,         // exit le_shell
    };

    /// @brief Sets up the current ImGui context: docking, sizes, colors and
    /// fonts. Call before the renderer backend's Init, which uploads the fonts.
    void set_up_imgui();

    class MainWindow
    {
    public:
        /// @brief Makes the texture showing the mailbox's pixels, for the
        /// design view; called with the mailbox's mutex held.
        using Upload = std::function<ImTextureID(const RenderMailbox &)>;

        MainWindow(LeHandle *handle, Upload upload);
        ~MainWindow();
        MainWindow(const MainWindow &) = delete;
        MainWindow &operator=(const MainWindow &) = delete;

        /// @brief Every panel but the design view, for the saved layout's ini section.
        PanelList &panels();
        /// @brief ImGui restores a saved dock layout at its first NewFrame:
        /// don't build the default one over it.
        void keep_saved_layout();
        /// @brief Draws everything, between ImGui::NewFrame and Render. The
        /// scales are framebuffer pixels per window point (HiDPI).
        void frame(float scale_x, float scale_y);

        /// @brief Whether the design view's size has been set: a render before
        /// that would be at a size about to change, which can take seconds.
        bool view_is_sized() const;
        RenderMailbox &mailbox();

        /// @brief The design view's top left corner on the screen, in window points.
        ImVec2 view_position() const;
        /// @brief What the last frame showed of the session.
        GuiProvider &provider();

        /// @brief Opens the close dialog, as the window's close button does.
        void ask_to_close();
        CloseChoice close_choice() const;

    private:
        struct State;
        std::unique_ptr<State> state_;
    };
}
