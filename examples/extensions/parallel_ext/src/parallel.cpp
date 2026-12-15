// parallel_ext's core: the register function Layout Engine calls at
// startup, and a oneTBB loop that measures its own concurrency.

#include "parallel_ext/parallel.hpp"

#include <le/extension.hpp>

#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

static_assert(LE_EXTENSION_API_VERSION == 1, "parallel_ext targets extension API v1");

namespace parallel
{
    int peak_concurrency(int items)
    {
        std::atomic<int> running = 0;
        std::atomic<int> peak = 0;
        // One task per item, each long enough for every worker TBB allows
        // to join in.
        oneapi::tbb::parallel_for(0, items, [&](int)
                                  {
                                      const int now = running.fetch_add(1) + 1;
                                      int seen = peak.load();
                                      while (now > seen && !peak.compare_exchange_weak(seen, now))
                                      {
                                      }
                                      std::this_thread::sleep_for(std::chrono::milliseconds(2));
                                      running.fetch_sub(1); });
        return peak.load();
    }
}

void le_ext_parallel_ext_register(le::ext::Registry &)
{
}
