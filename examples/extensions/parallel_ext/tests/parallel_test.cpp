#include "parallel_ext/parallel.hpp"

#include <le/extension.hpp>

#include <gtest/gtest.h>

// A session's concurrency limit (oneTBB's process-wide one) caps the loop.
TEST(Parallel, PeakConcurrencyStaysWithinTheSessionLimit)
{
    le::Session session;
    le::ext::WriteView(session.handle()).set_max_concurrency(2);
    const int peak = parallel::peak_concurrency(200);
    EXPECT_GE(peak, 1);
    EXPECT_LE(peak, 2);
}
