#include "reports_panel.hpp"

#include "../gui_provider.hpp"
#include "selectable_text.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <charconv>
#include <optional>

namespace le::gui
{
    namespace
    {
        std::optional<double> as_number(const std::string &cell)
        {
            double value = 0.0;
            const char *end = cell.data() + cell.size();
            const auto [ptr, ec] = std::from_chars(cell.data(), end, value);
            if (ec != std::errc() || ptr != end)
                return std::nullopt;
            return value;
        }

        // < for one column: numbers first (by value), then text.
        bool cell_less(const std::string &a, const std::string &b, bool numeric)
        {
            if (!numeric)
                return a < b;
            const std::optional<double> x = as_number(a);
            const std::optional<double> y = as_number(b);
            if (x && y)
                return *x < *y;
            if (x != y)
                return x.has_value();
            return a < b;
        }

        std::string column_heading(const ReportColumn &column)
        {
            return column.units.empty() ? column.name : column.name + " (" + column.units + ")";
        }
    }

    std::vector<ReportStatusCount> report_status_counts(const ReportTableData &table)
    {
        std::vector<ReportStatusCount> counts;
        for (const ReportRow &row : table.rows)
        {
            auto it = std::ranges::find(counts, row.status, &ReportStatusCount::status);
            if (it == counts.end())
                counts.push_back({row.status, 1});
            else
                ++it->count;
        }
        return counts;
    }

    std::vector<uint32_t> report_view_rows(const ReportTableData &table, std::string_view status, int sort_column, bool ascending)
    {
        std::vector<uint32_t> rows;
        rows.reserve(table.rows.size());
        for (uint32_t i = 0; i < table.rows.size(); ++i)
            if (status.empty() || table.rows[i].status == status)
                rows.push_back(i);
        if (sort_column < -1 || sort_column >= static_cast<int>(table.columns.size()))
            return rows;
        const bool numeric = sort_column >= 0 && table.columns[static_cast<size_t>(sort_column)].type != ReportColumnType::STRING;
        const auto key = [&](uint32_t row) -> const std::string & {
            static const std::string kMissing;
            const ReportRow &r = table.rows[row];
            if (sort_column < 0)
                return r.status;
            return static_cast<size_t>(sort_column) < r.cells.size() ? r.cells[static_cast<size_t>(sort_column)] : kMissing;
        };
        std::ranges::stable_sort(rows, [&](uint32_t a, uint32_t b) {
            return ascending ? cell_less(key(a), key(b), numeric) : cell_less(key(b), key(a), numeric);
        });
        return rows;
    }

    ImVec4 report_status_color(std::string_view status)
    {
        if (status == "pass")
            return {0.30f, 0.75f, 0.35f, 1.0f};
        if (status == "fail")
            return {0.90f, 0.30f, 0.30f, 1.0f};
        if (status == "review")
            return {0.95f, 0.70f, 0.20f, 1.0f};
        if (status == "error")
            return {0.85f, 0.35f, 0.85f, 1.0f};
        return {0.60f, 0.60f, 0.60f, 1.0f};
    }

    void ReportsPanel::draw(GuiProvider &provider)
    {
        const std::vector<GuiProvider::ReportTableEntry> &tables = provider.report_tables();
        std::erase_if(tables_, [&](const auto &entry) { return std::ranges::find(tables, entry.first, &GuiProvider::ReportTableEntry::id) == tables.end(); });
        if (tables.empty())
        {
            ImGui::TextDisabled("No report tables");
            return;
        }
        if (!ImGui::BeginTabBar("##report_tables", ImGuiTabBarFlags_FittingPolicyScroll))
            return;
        for (const GuiProvider::ReportTableEntry &entry : tables)
        {
            ImGui::PushID(static_cast<int>(entry.id.index));
            if (ImGui::BeginTabItem(entry.name.c_str()))
            {
                draw_table(*entry.content, entry.description, entry.source, tables_[entry.id]);
                ImGui::EndTabItem();
            }
            ImGui::PopID();
        }
        ImGui::EndTabBar();
    }

    void ReportsPanel::draw_table(const ReportTableData &content, const std::string &description, const std::string &source, TableState &state)
    {
        if (!description.empty())
            ImGui::TextWrapped("%s", description.c_str());
        if (!source.empty())
            ImGui::TextDisabled("Source: %s", source.c_str());

        // The status buttons: All, then each status; the chosen one is the filter.
        const auto status_button = [&](const std::string &status, size_t count, const ImVec4 &color) {
            const bool chosen = state.status == status;
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            if (chosen)
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            const std::string label = (status.empty() ? std::string("All") : status) + " (" + std::to_string(count) + ")##" + status;
            if (ImGui::SmallButton(label.c_str()) && !chosen)
            {
                state.status = status;
                state.page = 0;
                state.stale = true;
            }
            ImGui::PopStyleColor(chosen ? 2 : 1);
        };
        status_button("", content.rows.size(), ImGui::GetStyleColorVec4(ImGuiCol_Text));
        for (const ReportStatusCount &count : report_status_counts(content))
        {
            ImGui::SameLine();
            status_button(count.status, count.count, report_status_color(count.status));
        }

        // A table has one status column plus its own, up to ImGui's limit.
        const int columns = static_cast<int>(std::min<size_t>(content.columns.size(), IMGUI_TABLE_MAX_COLUMNS - 1)) + 1;
        if (state.stale)
        {
            state.rows = report_view_rows(content, state.status, state.sort_column, state.ascending);
            state.stale = false;
        }
        const size_t pages = std::max<size_t>(1, (state.rows.size() + kRowsPerPage - 1) / kRowsPerPage);
        state.page = std::min(state.page, pages - 1);
        if (pages > 1)
        {
            ImGui::BeginDisabled(state.page == 0);
            if (ImGui::ArrowButton("##previous", ImGuiDir_Left))
                --state.page;
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(state.page + 1 >= pages);
            if (ImGui::ArrowButton("##next", ImGuiDir_Right))
                ++state.page;
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::Text("Rows %zu-%zu of %zu", state.page * kRowsPerPage + 1, std::min(state.rows.size(), (state.page + 1) * kRowsPerPage),
                        state.rows.size());
        }

        constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate | ImGuiTableFlags_Borders |
                                           ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX |
                                           ImGuiTableFlags_ScrollY;
        if (!ImGui::BeginTable("##rows", columns, kFlags))
            return;
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("Status");
        for (int c = 0; c + 1 < columns; ++c)
            ImGui::TableSetupColumn(column_heading(content.columns[static_cast<size_t>(c)]).c_str());
        ImGui::TableHeadersRow();
        if (ImGuiTableSortSpecs *specs = ImGui::TableGetSortSpecs(); specs && specs->SpecsDirty)
        {
            if (specs->SpecsCount > 0)
            {
                state.sort_column = specs->Specs[0].ColumnIndex - 1;
                state.ascending = specs->Specs[0].SortDirection != ImGuiSortDirection_Descending;
            }
            else
                state.sort_column = -2;
            specs->SpecsDirty = false;
            state.rows = report_view_rows(content, state.status, state.sort_column, state.ascending);
        }

        const size_t first = state.page * kRowsPerPage;
        const size_t count = std::min(kRowsPerPage, state.rows.size() - std::min(first, state.rows.size()));
        // Each cell is selectable text; no frame padding keeps the rows as
        // tall as plain text and lines the text up with the headings.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(count));
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const uint32_t index = state.rows[first + static_cast<size_t>(i)];
                const ReportRow &row = content.rows[index];
                ImGui::PushID(static_cast<int>(index));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushStyleColor(ImGuiCol_Text, report_status_color(row.status));
                selectable_text("##status", row.status);
                ImGui::PopStyleColor();
                for (int c = 0; c + 1 < columns; ++c)
                {
                    ImGui::TableNextColumn();
                    if (static_cast<size_t>(c) < row.cells.size())
                    {
                        ImGui::PushID(c);
                        selectable_text("##cell", row.cells[static_cast<size_t>(c)]);
                        ImGui::PopID();
                    }
                }
                ImGui::PopID();
            }
        ImGui::PopStyleVar();
        ImGui::EndTable();
    }
}
