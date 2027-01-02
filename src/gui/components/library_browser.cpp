#include "library_browser.hpp"

#include "gui_provider.hpp"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace le::gui
{
    namespace
    {
        bool contains_ignore_case(const std::string &haystack_text, const char *needle)
        {
            if (needle == nullptr || needle[0] == '\0')
            {
                return true;
            }
            const char *haystack = haystack_text.c_str();
            const size_t haystack_len = haystack_text.size();
            const size_t needle_len = std::strlen(needle);
            if (needle_len > haystack_len)
            {
                return false;
            }
            for (size_t offset = 0; offset + needle_len <= haystack_len; ++offset)
            {
                bool matched = true;
                for (size_t i = 0; i < needle_len; ++i)
                {
                    if (std::tolower(static_cast<unsigned char>(haystack[offset + i])) !=
                        std::tolower(static_cast<unsigned char>(needle[i])))
                    {
                        matched = false;
                        break;
                    }
                }
                if (matched)
                {
                    return true;
                }
            }
            return false;
        }

        // The views of `design` whose kind is checked.
        ViewKinds listed_views(const GuiProvider::DesignEntry &design, const ViewKinds &checked)
        {
            return {.layout = design.has_layout && checked.layout,
                    .schematic = design.has_schematic && checked.schematic,
                    .abstract = design.has_abstract && checked.abstract};
        }

        // A checkbox of the row above the filter, on the next line when the
        // window is too narrow for it.
        void draw_kind_checkbox(const char *label, const char *tooltip, bool &checked, bool first)
        {
            const ImGuiStyle &style = ImGui::GetStyle();
            if (!first)
            {
                const float width = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
                ImGui::SameLine();
                if (ImGui::GetContentRegionAvail().x < width)
                    ImGui::NewLine();
            }
            // Its own ID scope: a library in the tree below may have its name.
            ImGui::PushID("kinds");
            ImGui::Checkbox(label, &checked);
            ImGui::PopID();
            ImGui::SetItemTooltip("%s", tooltip);
        }

        // One Design row: a tree node with a leaf for each of `views`.
        // Clicking the design
        // row itself only expands/collapses its own view list - opening
        // a view is unambiguous only for its own leaves
        // below, each its own click target.
        void draw_design_node(GuiProvider &provider, const GuiProvider::DesignEntry &design, const ViewKinds &views)
        {
            if (!ImGui::TreeNode(design.name.c_str()))
            {
                return;
            }
            if (views.abstract)
            {
                ImGui::TreeNodeEx("Abstract", ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
                if (ImGui::IsItemClicked())
                {
                    provider.open_design_abstract(design.id);
                }
            }
            if (views.layout)
            {
                ImGui::TreeNodeEx("Layout", ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
                if (ImGui::IsItemClicked())
                {
                    provider.open_design_layout(design.id);
                }
            }
            if (views.schematic)
            {
                ImGui::TreeNodeEx("Schematic", ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
                if (ImGui::IsItemClicked())
                {
                    provider.open_design_schematic(design.id);
                }
            }
            ImGui::TreePop();
        }
    }

    bool design_shown_in_browser(const GuiProvider::DesignEntry &design, const char *filter, const ViewKinds &checked)
    {
        const ViewKinds views = listed_views(design, checked);
        if (!views.layout && !views.schematic && !views.abstract)
            return false;
        return contains_ignore_case(design.name, filter) ||
               (views.layout && contains_ignore_case("Layout", filter)) ||
               (views.schematic && contains_ignore_case("Schematic", filter)) ||
               (views.abstract && contains_ignore_case("Abstract", filter));
    }

    void LibraryBrowser::draw(GuiProvider &provider)
    {
        draw_kind_checkbox("Layout", "List the designs' layouts", checked_.layout, true);
        draw_kind_checkbox("Schematic", "List the designs' schematics", checked_.schematic, false);
        draw_kind_checkbox("Abstract", "List the designs' abstracts", checked_.abstract, false);
        ImGui::SetNextItemWidth(-1.0f);
        // Libraries start collapsed.
        // Editing the filter opens every library still shown (so its
        // matches are visible) or, once cleared, collapses them again -
        // only on the frame the text changes, so a library can still be
        // collapsed/expanded by hand while a filter is active.
        const bool filter_changed = ImGui::InputTextWithHint("##library_browser_filter", "filter", filter_.data(), filter_.size());

        const std::vector<GuiProvider::LibraryEntry> &libraries = provider.libraries();
        if (libraries.empty())
        {
            ImGui::TextDisabled("Nothing loaded yet");
            return;
        }

        for (const GuiProvider::LibraryEntry &library : libraries)
        {
            const bool library_name_matches = contains_ignore_case(library.name, filter_.data());

            // A library is shown if its own name matches, or at least
            // one of its designs does (an ancestor stays reachable
            // whenever any descendant still matches, even if the
            // ancestor's own title doesn't).
            const bool library_visible = library_name_matches || std::ranges::any_of(library.designs, [&](const GuiProvider::DesignEntry &design)
                                                                                     { return design_shown_in_browser(design, filter_.data(), checked_); });
            if (!library_visible)
            {
                continue;
            }

            if (filter_changed)
                ImGui::SetNextItemOpen(filter_[0] != '\0', ImGuiCond_Always);
            if (!ImGui::TreeNode(library.name.c_str()))
            {
                continue;
            }
            for (const GuiProvider::DesignEntry &design : library.designs)
            {
                // The library itself matching its own name (not a
                // descendant match) still shows every one of its
                // designs with a checked view - only a library shown *because* a
                // descendant matched needs its own designs individually
                // filtered.
                if (design_shown_in_browser(design, library_name_matches ? "" : filter_.data(), checked_))
                    draw_design_node(provider, design, listed_views(design, checked_));
            }
            ImGui::TreePop();
        }
    }
}
