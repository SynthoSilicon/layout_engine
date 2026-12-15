// Creating many objects of one class through the generated edit ops, inside
// one recording transaction as one typed command would:
//
//  - BM_CreateRoutesOneByOne: N create_route calls (one undo record and
//    one change-log entry each).
//  - BM_CreateRoutesBatch: one create_route_batch of N (one undo record,
//    one ChangeOp::BULK entry).
//
// Time per object should stay flat as N grows.

#include "../edit_ops.hpp"
#include "../le_handle.hpp"

#include <benchmark/benchmark.h>

#include <memory>
#include <string>
#include <vector>

using namespace le;

namespace
{
    struct Design
    {
        std::unique_ptr<LeHandle> handle = std::make_unique<LeHandle>();
        LayoutId layout;

        Design()
        {
            Root &root = handle->root;
            const LibraryId library = root.create_library(LibraryData{.name = "lib"});
            layout = root.create_layout(LayoutData{.design = root.create_design(DesignData{.library = library, .name = "top"})});
        }
    };

    std::vector<RouteData> items(LayoutId layout, int64_t n)
    {
        std::vector<RouteData> data;
        data.reserve(static_cast<size_t>(n));
        for (int64_t i = 0; i < n; ++i)
            data.push_back(RouteData{.layout = layout, .name = "n" + std::to_string(i)});
        return data;
    }

    template <class Body>
    void run(benchmark::State &state, Body &&body)
    {
        for (auto _ : state)
        {
            state.PauseTiming();
            auto design = std::make_unique<Design>();
            std::vector<RouteData> data = items(design->layout, state.range(0));
            design->handle->command_history.begin("create");
            state.ResumeTiming();
            body(*design, std::move(data));
            state.PauseTiming();
            design->handle->command_history.end(true);
            design.reset();
            state.ResumeTiming();
        }
        state.SetItemsProcessed(state.iterations() * state.range(0));
    }

    void BM_CreateRoutesOneByOne(benchmark::State &state)
    {
        run(state, [](Design &design, std::vector<RouteData> data)
            {
                for (RouteData &route : data)
                    benchmark::DoNotOptimize(edit::create_route(*design.handle, std::move(route)));
            });
    }

    void BM_CreateRoutesBatch(benchmark::State &state)
    {
        run(state, [](Design &design, std::vector<RouteData> data)
            { benchmark::DoNotOptimize(edit::create_route_batch(*design.handle, std::move(data))); });
    }
}

BENCHMARK(BM_CreateRoutesOneByOne)->RangeMultiplier(10)->Range(10'000, 1'000'000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_CreateRoutesBatch)->RangeMultiplier(10)->Range(10'000, 1'000'000)->Unit(benchmark::kMillisecond);

BENCHMARK_MAIN();
