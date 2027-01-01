#pragma once
// liberty_report: a formatted summary of a loaded library.

#include "../database/database.hpp"

#include <string>

namespace le::liberty
{
    struct LibraryReportOptions
    {
        /// @brief A glob of cell names to list, one row each; empty for none.
        std::string cells;
        /// @brief Also list the attributes Layout Engine doesn't read, with counts.
        bool unsupported = false;
    };

    /// @brief The summary: units, nominal conditions, thresholds, supplies,
    /// what it holds (cells, pins, arcs, tables, and its CCS, LVF, AOCV and
    /// noise data), what was skipped, and how many attributes Layout Engine doesn't
    /// read. Values are in SI units, named as they are printed.
    std::string report_library(const Root &root, LibertyLibraryId id, const LibraryReportOptions &options = {});
}
