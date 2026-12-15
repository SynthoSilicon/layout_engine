#pragma once
// parallel_ext's core: a oneTBB loop that reports how parallel it ran.

namespace parallel
{
    /// @brief Runs `items` short tasks with tbb::parallel_for and returns the
    /// most that ran at once.
    int peak_concurrency(int items);
}
