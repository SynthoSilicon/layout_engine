#pragma once
#include <cstddef>

namespace le::editing
{
    /// @brief A savepoint in the recording undo step, or a note that its
    /// opener opened the step itself (CommandHistory::open_scope).
    struct StepScope
    {
        bool owns = false;
        std::size_t mark = 0; // the step's size when a joining scope opened
    };
}
