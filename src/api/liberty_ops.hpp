#pragma once
// Liberty libraries in the session: making them from built files, in file
// order, replacing those of the same name. What reads them compiled is
// ReadView::liberty_libraries().

#include "../liberty/builder.hpp"
#include "views.hpp"

#include <expected>
#include <string>
#include <vector>

namespace le::liberty
{
    /// @brief Creates a built library: the LibertyLibrary, then one batch per
    /// class. Fails, creating nothing, if a library of that name exists
    /// (LIB-011) or an object is refused (LIB-013).
    Result<LibertyLibraryId> create_library(WriteView &view, LibraryBuild build);

    struct LoadResult
    {
        /// @brief The libraries made, in file order.
        std::vector<LibertyLibraryId> libraries;
        /// @brief The names of those that replaced a loaded library.
        std::vector<std::string> replaced;
    };

    /// @brief Loads build_files()'s results into the session. First checks
    /// them all: every file's errors, a file with no library group (LIB-012)
    /// and a library name given twice (LIB-011) are returned together and
    /// nothing changes. Then deletes each loaded library of the same name as
    /// a new one and creates the new ones in file order. What their cells do
    /// is added to the session's cell_logic(), the last library read winning
    /// where two have a cell of one name.
    std::expected<LoadResult, std::vector<Error>> load_libraries(WriteView &view, std::vector<Result<BuildResult>> builds,
                                                                 const std::vector<std::string> &paths);
}
