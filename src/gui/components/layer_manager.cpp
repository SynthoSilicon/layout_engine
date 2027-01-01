#include "layer_manager.hpp"

#include "gui_provider.hpp"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace le::gui
{
    namespace
    {
        const char *tcl_bool(bool value)
        {
            return value ? "true" : "false";
        }

        // Layer/purpose visibility+selectability changes go through a Tcl
        // command rather than a direct view call - see
        // GuiProvider::run_tcl_command's own doc comment (gui_provider.hpp).

        // A checkbox bound to a value this GUI doesn't own the truth
        // for - `backend_value` is only current as of the *last* frame's
        // own provider.refresh(), and a click here enqueues a Tcl
        // command (see GuiProvider::run_tcl_command) that won't actually
        // land on the backend for up to ~100ms (le_shell.cpp's console
        // poll interval) rather than applying
        // immediately. Without this, the checkbox would visibly toggle
        // on click, then snap back to the old value for the next few
        // frames once this function re-reads `backend_value` and finds
        // it still unchanged, then snap forward again once the queued
        // command finally lands - a real, reported "changes back to the
        // old value, then back to the new one" flicker. Instead, once
        // clicked, the checkbox shows *only* the just-clicked value
        // (ignoring backend_value entirely) until backend_value actually
        // catches up to it - tracked via ImGui's own per-widget
        // GetStateStorage() (keyed off `str_id`, scoped within the
        // caller's own PushID), not a variable this function could own
        // itself, since a fresh local `static` would be shared across
        // every row calling this same function rather than being
        // distinct per row/column.
        template <typename OnToggle>
        void draw_optimistic_checkbox(const char *str_id, bool backend_value, OnToggle &&on_toggle)
        {
            ImGuiStorage *storage = ImGui::GetStateStorage();
            ImGui::PushID(str_id);
            const ImGuiID has_pending_id = ImGui::GetID("has_pending");
            const ImGuiID pending_value_id = ImGui::GetID("pending_value");
            bool has_pending = storage->GetBool(has_pending_id, false);
            if (has_pending && backend_value == storage->GetBool(pending_value_id, false))
            {
                has_pending = false;
                storage->SetBool(has_pending_id, false);
            }

            bool display_value = has_pending ? storage->GetBool(pending_value_id, false) : backend_value;
            if (ImGui::Checkbox("##checkbox", &display_value))
            {
                on_toggle(display_value);
                storage->SetBool(has_pending_id, true);
                storage->SetBool(pending_value_id, display_value);
            }
            ImGui::PopID();
        }

        // The swatch's color picker popup, opened by a click on it - call
        // right after the swatch, in
        // its row's ID scope. The picked color is applied when a drag or
        // the hex field is finished (applying every frame of a drag would
        // queue a Tcl command per frame); "Default" drops it again.
        void draw_layer_color_picker(GuiProvider &provider, const GuiProvider::LayerRow &row)
        {
            if (!ImGui::BeginPopup("##color_picker"))
                return;
            static float edit[3] = {0.0f, 0.0f, 0.0f};
            if (ImGui::IsWindowAppearing())
            {
                edit[0] = static_cast<float>(row.color.r) / 255.0f;
                edit[1] = static_cast<float>(row.color.g) / 255.0f;
                edit[2] = static_cast<float>(row.color.b) / 255.0f;
            }
            ImGui::TextUnformatted(row.name.c_str());
            ImGui::ColorPicker3("##picker", edit, ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_DisplayHex);
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                const auto channel = [](float v)
                { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                provider.set_layer_color(row.name, Color{.r = channel(edit[0]), .g = channel(edit[1]), .b = channel(edit[2])});
            }
            if (ImGui::Button("Default"))
            {
                provider.reset_layer_color(row.name);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Go back to the default palette color");
            ImGui::EndPopup();
        }

        // One "name | V | S" row - draws two checkboxes (each acting
        // immediately on click, calling `on_visible`/`on_selectable`
        // with the new value) after whatever `draw_name` puts in the
        // first column (plain text for a purpose/aggregate row, a color
        // swatch + text for a layer row). `id` must be unique per row.
        // `has_selectable` false leaves the S cell empty - a purpose
        // nothing on which can ever be selected.
        template <typename DrawName, typename OnVisible, typename OnSelectable>
        void draw_toggle_row(
            const char *id, DrawName &&draw_name, bool visible, bool selectable, OnVisible &&on_visible,
            OnSelectable &&on_selectable, bool has_selectable = true)
        {
            ImGui::PushID(id);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            draw_name();
            ImGui::TableSetColumnIndex(1);
            draw_optimistic_checkbox("##visible", visible, on_visible);
            if (has_selectable)
            {
                ImGui::TableSetColumnIndex(2);
                draw_optimistic_checkbox("##selectable", selectable, on_selectable);
            }
            ImGui::PopID();
        }

        // Labels of the purposes with per-value filter
        // rows beneath them - a label is a purpose's stable identity.
        constexpr std::string_view kRoutePurpose = "route";
        constexpr std::string_view kPlacementPurpose = "placement";

        // One of a purpose's value filters (e.g. a route's use or status),
        // indented under its row: a heading, then a row per value - each
        // hides or locks just the objects with that value.
        void draw_filter_rows(GuiProvider &provider, ObjectFilter filter, const char *heading, const std::vector<GuiProvider::FilterRow> &rows)
        {
            ImGui::PushID(static_cast<int>(filter));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Indent();
            ImGui::TextDisabled("%s", heading);
            ImGui::Unindent();
            for (const GuiProvider::FilterRow &row : rows)
            {
                draw_toggle_row(
                    row.value.c_str(), [&]
                    {
                        ImGui::Indent();
                        ImGui::TextUnformatted(row.value.c_str());
                        ImGui::Unindent(); },
                    row.visible, row.selectable,
                    [&](bool value)
                    { provider.set_object_filter_visible(filter, row.value, value); },
                    [&](bool value)
                    { provider.set_object_filter_selectable(filter, row.value, value); });
            }
            ImGui::PopID();
        }

        // Draws a chevron toggle right-aligned in the current cell, after
        // the row's label, and returns whether the row is expanded. The
        // state lives in ImGui's per-window storage under the caller's ID
        // scope, so it lasts the session and starts collapsed.
        bool draw_expand_toggle()
        {
            ImGuiStorage *storage = ImGui::GetStateStorage();
            const ImGuiID open_id = ImGui::GetID("expanded");
            bool open = storage->GetBool(open_id, false);
            const float size = ImGui::GetFrameHeight();
            ImGui::SameLine();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - size));
            if (ImGui::InvisibleButton("expand", ImVec2(size, size)))
            {
                open = !open;
                storage->SetBool(open_id, open);
            }
            // Drawn as lines rather than an icon glyph: the merged icon
            // font follows the text font's ascent, which sits it high in
            // the frame.
            ImDrawList *draw_list = ImGui::GetWindowDrawList();
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            if (ImGui::IsItemHovered())
                draw_list->AddRectFilled(
                    min, max, ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                    ImGui::GetStyle().FrameRounding);
            const ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
            const float half_width = size * 0.22f;
            const float half_height = size * 0.11f * (open ? -1.0f : 1.0f);
            const ImVec2 points[] = {
                ImVec2(center.x - half_width, center.y - half_height),
                ImVec2(center.x, center.y + half_height),
                ImVec2(center.x + half_width, center.y - half_height),
            };
            draw_list->AddPolyline(points, 3, ImGui::GetColorU32(ImGuiCol_Text), ImDrawFlags_None, 1.5f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(open ? "Hide filters" : "Show filters");
            return open;
        }

        // The panel is three tables (All, Purposes, Layers) so a full-width
        // ImGui::Separator() can sit between them; identical column setup
        // keeps every section's checkboxes in the same two columns.
        bool begin_section_table(const char *id)
        {
            if (!ImGui::BeginTable(id, 3, ImGuiTableFlags_SizingFixedFit))
                return false;
            // A checkbox is a GetFrameHeight() square, so it follows the font size.
            const float checkbox_column_width = ImGui::GetFrameHeight();
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("V", ImGuiTableColumnFlags_WidthFixed, checkbox_column_width);
            ImGui::TableSetupColumn("S", ImGuiTableColumnFlags_WidthFixed, checkbox_column_width);
            return true;
        }

        // Plain labels rather than TableHeadersRow(), which left-aligns
        // them and gives the row a header background; V and S are
        // centered over their checkboxes and the name column is unlabeled.
        void draw_header_row()
        {
            ImGui::TableNextRow();
            for (int column : {1, 2})
            {
                ImGui::TableSetColumnIndex(column);
                const char *label = ImGui::TableGetColumnName(column);
                const float offset = (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x) * 0.5f;
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, offset));
                ImGui::TextUnformatted(label);
            }
        }
    }

    namespace
    {
        // The schematic window's rows, instead of the layout's.
        void draw_schematic_layers(GuiProvider &provider)
        {
            if (!begin_section_table("layer_manager_schematic"))
                return;
            draw_header_row();
            const std::vector<GuiProvider::FilterRow> rows = provider.schematic_layers();
            for (size_t i = 0; i < rows.size(); ++i)
            {
                const GuiProvider::FilterRow &row = rows[i];
                std::string label = row.value;
                std::ranges::replace(label, '_', ' ');
                draw_toggle_row(
                    row.value.c_str(), [&] { ImGui::TextUnformatted(label.c_str()); }, row.visible, row.selectable,
                    [&](bool value) { provider.set_schematic_layer_visible(row.value, value); },
                    [&](bool value) { provider.set_schematic_layer_selectable(row.value, value); }, kSchematicLayers[i].selectable);
            }
            ImGui::EndTable();
        }
    }

    void draw_layer_manager(GuiProvider &provider)
    {
        if (provider.schematic_in_front())
        {
            draw_schematic_layers(provider);
            return;
        }
        const GuiProvider::State &state = provider.state();

        // Pseudo-rows with no physical Technology Layer of their own
        // (ROW/BOUNDARY/GCELLGRID/PLACEMENT_BLOCKAGE/REGION/DEBUG/
        // FLIGHTLINE/...) are already filtered out of
        // state().layer_manager.layers by GuiProvider::refresh()
        // (has_physical_layer, gui_provider_test.cpp) - each already has
        // its own single-purpose entry below, showing it again as if it
        // were a whole extra layer would be a redundant, confusing
        // duplicate.
        const std::vector<GuiProvider::LayerRow> &layers = state.layer_manager.layers;
        bool all_layers_visible = true;
        bool all_layers_selectable = true;
        for (const GuiProvider::LayerRow &layer : layers)
        {
            all_layers_visible = all_layers_visible && layer.visible;
            all_layers_selectable = all_layers_selectable && layer.selectable;
        }

        const std::vector<GuiProvider::PurposeRow> &purposes = state.layer_manager.purposes;
        bool all_purposes_visible = true;
        bool all_purposes_selectable = true;
        for (const GuiProvider::PurposeRow &purpose : purposes)
        {
            all_purposes_visible = all_purposes_visible && purpose.visible;
            // A purpose without a selectable checkbox can't hold the
            // "All"/"Purposes" aggregate unchecked, and isn't toggled by it.
            if (purpose.has_selectable_objects)
                all_purposes_selectable = all_purposes_selectable && purpose.selectable;
        }

        if (!begin_section_table("layer_manager_all"))
            return;
        draw_header_row();

        // Every row/aggregate below is queued as *one* semicolon-joined
        // Tcl command when it covers more than one row (via
        // provider.run_tcl_command) - one command-history entry per user
        // action, not one per row (dozens for a big design's "All" click).
        draw_toggle_row(
            "all", []
            { ImGui::TextUnformatted("All"); }, all_layers_visible && all_purposes_visible,
            all_layers_selectable && all_purposes_selectable,
            [&](bool value)
            {
                std::string script;
                for (const GuiProvider::LayerRow &layer : layers)
                {
                    if (!script.empty())
                        script += "; ";
                    script += "set_layer_visible " + tcl_quote(layer.name) + " " + tcl_bool(value);
                }
                for (const GuiProvider::PurposeRow &purpose : purposes)
                {
                    if (!script.empty())
                        script += "; ";
                    script += std::string("set_purpose_visible ") + tcl_quote(purpose.name) + " " + tcl_bool(value);
                }
                if (!script.empty())
                    provider.run_tcl_command(script);
            },
            [&](bool value)
            {
                std::string script;
                for (const GuiProvider::LayerRow &layer : layers)
                {
                    if (!script.empty())
                        script += "; ";
                    script += "set_layer_selectable " + tcl_quote(layer.name) + " " + tcl_bool(value);
                }
                for (const GuiProvider::PurposeRow &purpose : purposes)
                {
                    if (!purpose.has_selectable_objects)
                        continue;
                    if (!script.empty())
                        script += "; ";
                    script += std::string("set_purpose_selectable ") + tcl_quote(purpose.name) + " " + tcl_bool(value);
                }
                if (!script.empty())
                    provider.run_tcl_command(script);
            });

        ImGui::EndTable();
        ImGui::Separator();
        if (!begin_section_table("layer_manager_purposes"))
            return;

        draw_toggle_row(
            "all_purposes", []
            { ImGui::TextUnformatted("Purposes"); }, all_purposes_visible, all_purposes_selectable,
            [&](bool value)
            {
                std::string script;
                for (const GuiProvider::PurposeRow &purpose : purposes)
                {
                    if (!script.empty())
                        script += "; ";
                    script += std::string("set_purpose_visible ") + tcl_quote(purpose.name) + " " + tcl_bool(value);
                }
                if (!script.empty())
                    provider.run_tcl_command(script);
            },
            [&](bool value)
            {
                std::string script;
                for (const GuiProvider::PurposeRow &purpose : purposes)
                {
                    if (!purpose.has_selectable_objects)
                        continue;
                    if (!script.empty())
                        script += "; ";
                    script += std::string("set_purpose_selectable ") + tcl_quote(purpose.name) + " " + tcl_bool(value);
                }
                if (!script.empty())
                    provider.run_tcl_command(script);
            });
        for (const GuiProvider::PurposeRow &purpose : purposes)
        {
            const bool has_filters = purpose.name == kPlacementPurpose || purpose.name == kRoutePurpose;
            bool show_filters = false;
            draw_toggle_row(
                purpose.name, [&]
                {
                    ImGui::TextUnformatted(purpose.name);
                    if (has_filters)
                        show_filters = draw_expand_toggle(); },
                purpose.visible, purpose.selectable,
                [&](bool value)
                { provider.set_purpose_visible(purpose.name, value); },
                [&](bool value)
                { provider.set_purpose_selectable(purpose.name, value); },
                purpose.has_selectable_objects);
            if (!show_filters)
                continue;
            if (purpose.name == kPlacementPurpose)
            {
                draw_filter_rows(provider, ObjectFilter::PLACEMENT_TYPE, "Type", state.layer_manager.placement_types);
                draw_filter_rows(provider, ObjectFilter::PLACEMENT_STATUS, "Status", state.layer_manager.placement_statuses);
            }
            else if (purpose.name == kRoutePurpose)
            {
                draw_filter_rows(provider, ObjectFilter::ROUTE_USE, "Use", state.layer_manager.route_uses);
                draw_filter_rows(provider, ObjectFilter::ROUTING_STATUS, "Status", state.layer_manager.routing_statuses);
                draw_filter_rows(provider, ObjectFilter::ROUTE_SHAPE, "Shape", state.layer_manager.route_shapes);
            }
        }

        ImGui::EndTable();
        ImGui::Separator();
        if (!begin_section_table("layer_manager_layers"))
            return;

        draw_toggle_row(
            "all_layers", []
            { ImGui::TextUnformatted("Layers"); }, all_layers_visible, all_layers_selectable,
            [&](bool value)
            {
                std::string script;
                for (const GuiProvider::LayerRow &layer : layers)
                {
                    if (!script.empty())
                        script += "; ";
                    script += "set_layer_visible " + tcl_quote(layer.name) + " " + tcl_bool(value);
                }
                if (!script.empty())
                    provider.run_tcl_command(script);
            },
            [&](bool value)
            {
                std::string script;
                for (const GuiProvider::LayerRow &layer : layers)
                {
                    if (!script.empty())
                        script += "; ";
                    script += "set_layer_selectable " + tcl_quote(layer.name) + " " + tcl_bool(value);
                }
                if (!script.empty())
                    provider.run_tcl_command(script);
            });
        for (const GuiProvider::LayerRow &layer : layers)
        {
            draw_toggle_row(
                layer.name.c_str(),
                [&]
                {
                    const ImVec4 color(
                        static_cast<float>(layer.color.r) / 255.0f, static_cast<float>(layer.color.g) / 255.0f,
                        static_cast<float>(layer.color.b) / 255.0f, 1.0f);
                    // Clicking the swatch opens a color picker; the choice
                    // is saved
                    // with the settings file.
                    if (ImGui::ColorButton(
                            "##swatch", color,
                            ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder | ImGuiColorEditFlags_NoAlpha,
                            ImVec2(16.0f, 16.0f)))
                        ImGui::OpenPopup("##color_picker");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Click to change %s's color", layer.name.c_str());
                    draw_layer_color_picker(provider, layer);
                    ImGui::SameLine();
                    ImGui::TextUnformatted(layer.name.c_str());
                },
                layer.visible, layer.selectable,
                [&](bool value)
                { provider.set_layer_visible(layer.name, value); },
                [&](bool value)
                { provider.set_layer_selectable(layer.name, value); });
        }

        ImGui::EndTable();
    }
}
