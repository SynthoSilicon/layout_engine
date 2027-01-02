#pragma once

#include "gui_provider.hpp"

#include <array>

namespace le::gui
{
    /// @brief One flag for each kind of view the Browser lists.
    struct ViewKinds
    {
        bool layout = true;
        bool schematic = true;
        bool abstract = true;
    };

    /// @brief Whether the Browser lists `design`: it has a view of a
    /// `checked` kind, and its name or the kind of such a view contains
    /// `filter`.
    bool design_shown_in_browser(const GuiProvider::DesignEntry &design, const char *filter, const ViewKinds &checked);

    // The "Browser" window: a filterable Library -> Design -> {Abstract,
    // Layout, Schematic} tree, with a checkbox for each kind of view. Clicking
    // a Design row only expands/collapses its own view list; each view is its
    // own click target. Draws GuiProvider::libraries() every frame, which
    // re-reads the tree only after the database changes.
    class LibraryBrowser
    {
    public:
        /// @brief Draws into the current ImGui window, once per frame.
        void draw(GuiProvider &provider);

    private:
        ViewKinds checked_;
        std::array<char, 256> filter_{};
    };
}
