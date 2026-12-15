#pragma once
// parallel_client_ext's core: checks parallel_ext's loop against the session.

#include <le/extension.hpp>

namespace parallel_client
{
    /// @brief Whether parallel_ext's loop over `items` tasks stays within the
    /// session's concurrency limit.
    bool within_limit(le::ext::ExtensionContext &ctx, int items);
}
