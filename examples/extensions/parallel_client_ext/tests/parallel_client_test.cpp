#include "parallel_client_ext/parallel_client.hpp"

#include <gtest/gtest.h>

TEST(ParallelClient, CallsItsDependencysCppApi)
{
    le::Session session;
    le::ext::WriteView(session.handle()).set_max_concurrency(2);
    le::ext::ExtensionContext ctx(session.handle(), "parallel_client_ext");
    EXPECT_TRUE(parallel_client::within_limit(ctx, 100));
}
