#pragma once

#include "database.hpp"

#include <imgui.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace le::gui
{
    class GuiProvider;

    /// @brief How many rows have one status.
    struct ReportStatusCount
    {
        std::string status;
        size_t count = 0;
    };

    /// @brief Each status of `table`'s rows with its count, in the order
    /// the statuses first appear.
    std::vector<ReportStatusCount> report_status_counts(const ReportTableData &table);

    /// @brief The indexes of `table`'s rows with status `status` (every row
    /// if empty), sorted by `sort_column` (-1: the status, else a column
    /// index; anything else: table order). INTEGER and REAL columns
    /// compare numerically, cells that aren't numbers after those that are.
    /// Ties keep table order.
    std::vector<uint32_t> report_view_rows(const ReportTableData &table, std::string_view status, int sort_column, bool ascending);

    /// @brief The color a status is drawn in: pass green, fail red, review
    /// amber, error magenta, any other gray.
    ImVec4 report_status_color(std::string_view status);

    // The Reports panel: a tab per report table with its description, a
    // button per status count (and All) that filters the table, and the
    // rows, paged and sortable by any column, each cell's text selectable
    // and copyable. Draws into the current
    // ImGui window.
    class ReportsPanel
    {
    public:
        static constexpr size_t kRowsPerPage = 500;

        void draw(GuiProvider &provider);

    private:
        struct TableState
        {
            std::string status; // the filter; empty: all
            int sort_column = -2;
            bool ascending = true;
            size_t page = 0;
            std::vector<uint32_t> rows; // the view, for the filter and sort above
            bool stale = true;
        };
        std::map<ReportTableId, TableState> tables_;

        void draw_table(const ReportTableData &content, const std::string &description, const std::string &source, TableState &state);
    };
}
