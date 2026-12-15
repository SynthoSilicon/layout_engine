// parallel_client_ext's core: calls parallel_ext's C++ API (its header and
// library come with the [dependencies] entry).

#include "parallel_client_ext/parallel_client.hpp"

#include <parallel_ext/parallel.hpp>

static_assert(LE_EXTENSION_API_VERSION == 1, "parallel_client_ext targets extension API v1");

namespace parallel_client
{
    bool within_limit(le::ext::ExtensionContext &ctx, int items)
    {
        const int limit = ctx.read().max_concurrency();
        return parallel::peak_concurrency(items) <= limit;
    }
}

void le_ext_parallel_client_ext_register(le::ext::Registry &)
{
}
