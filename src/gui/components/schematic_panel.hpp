#pragma once

#include "gui_provider.hpp"

#include "schematic/pick.hpp"

#include <imgui.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace le::gui
{
    // The schematic window: GuiProvider::schematic_view() drawn with Dear
    // ImGui's own lines and text. The mouse and keys are the design view's: the
    // wheel zooms, a drag with the left button selects and with the right one
    // zooms, F fits, the arrows pan. The middle button drags the drawing. A
    // double-click opens or closes a block, takes a group apart, or shows the
    // rest of a net. A right click on an object opens its menu: what drives it,
    // what it drives, hide it; one beside them, that which collapses buses,
    // registers and buffer chains. Draws into the current ImGui window.
    class SchematicPanel
    {
    public:
        void draw(GuiProvider &provider);

        /// @brief Where a point of the scene, in its grid units, is on the screen.
        ImVec2 to_screen(double x, double y) const;

    private:
        void place_view(const GuiProvider::SchematicView &view);
        void fit(double x0, double y0, double x1, double y1);
        void fit_selection(const GuiProvider::SchematicView &view);
        void handle_input(GuiProvider &provider, const GuiProvider::SchematicView &view, bool hovered);
        void handle_keys(GuiProvider &provider, const GuiProvider::SchematicView &view);
        void double_click(GuiProvider &provider, const schematic::Scene &scene, const schematic::SceneItem &item);
        void open_menu(const schematic::Scene &scene, const schematic::SceneItem &item);
        void draw_menu(GuiProvider &provider, const GuiProvider::SchematicView &view);
        void draw_collapse_menu(GuiProvider &provider, const GuiProvider::SchematicView &view);
        std::optional<schematic::SceneItem> item_under_mouse(const GuiProvider::SchematicView &view) const;
        void draw_scene(const GuiProvider::SchematicView &view, const std::optional<schematic::SceneItem> &hovered) const;

        // The window's drawing area, on the screen.
        ImVec2 origin_;
        ImVec2 size_;
        // The scene point at the area's top left corner, and pixels per unit.
        double pan_x_ = 0;
        double pan_y_ = 0;
        double scale_ = 0; // 0: not fitted yet

        uint64_t scene_number_ = 0;
        uint64_t contents_version_ = 0;
        // What stays where it is on the screen when the scene that a
        // double-click or the menu asked for comes, and where that is.
        std::optional<SchematicObject> keep_;
        ImVec2 keep_at_;
        uint64_t zoom_kept_for_ = 0; // the contents_version that keeps the zoom also without a keep_

        enum class Drag : uint8_t
        {
            NONE,
            SELECT,
            ZOOM,
        };
        Drag drag_ = Drag::NONE;
        ImVec2 drag_start_;
        // What the menu is for; the whole view without objects. It holds objects, not items: the scene may
        // change while it is open.
        struct Menu
        {
            std::string title;
            std::vector<SchematicObject> objects;
            bool can_trace = true;
            bool can_hide = false;
            bool is_bus = false;
            std::optional<SchematicObject> keep; // stays where it is, with keep_at_
            ImVec2 at;
            std::optional<SchematicObject> neighbour; // the same, when the object is hidden
            ImVec2 neighbour_at;
        };
        Menu menu_;
        std::string error_; // of the last one chosen, until the next click
        // Done once the session is free: a click isn't lost to a render.
        std::function<void()> waiting_;
    };
}
