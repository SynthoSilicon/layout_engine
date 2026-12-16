// Memory and copy time of 1 M objects each holding a 32-element double
// array, as std::vector<double> and as SharedArray<double>:
//
//  - BM_*Distinct: every object has its own array.
//  - BM_*Shared: the objects use 1000 distinct tables (copies of them), as
//    cells' lookup tables do.
//
// heap_bytes_per_object counts every byte operator new handed out while
// the objects were built (this executable replaces it), plus the holder's
// own size.

#include "database.hpp"

#include <benchmark/benchmark.h>

#include <array>
#include <atomic>
#include <span>
#include <type_traits>
#include <cstdlib>
#include <new>
#include <vector>

namespace
{
    std::atomic<size_t> g_allocated{0};
}

void *operator new(std::size_t size)
{
    g_allocated.fetch_add(size, std::memory_order_relaxed);
    if (void *p = std::malloc(size))
        return p;
    throw std::bad_alloc();
}
void *operator new(std::size_t size, std::align_val_t align)
{
    g_allocated.fetch_add(size, std::memory_order_relaxed);
    if (void *p = std::aligned_alloc(static_cast<size_t>(align), (size + static_cast<size_t>(align) - 1) / static_cast<size_t>(align) * static_cast<size_t>(align)))
        return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete(void *p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void *p, std::size_t, std::align_val_t) noexcept { std::free(p); }

namespace
{
    constexpr size_t kObjects = 1'000'000;
    constexpr size_t kElements = 32;
    constexpr size_t kTables = 1000;

    std::array<double, kElements> table(size_t seed)
    {
        std::array<double, kElements> values{};
        for (size_t i = 0; i < kElements; ++i)
            values[i] = static_cast<double>(seed * kElements + i);
        return values;
    }

    template <class Array>
    Array make(const std::array<double, kElements> &values)
    {
        if constexpr (std::is_same_v<Array, std::vector<double>>)
            return Array(values.begin(), values.end());
        else
            return Array(std::span<const double>(values));
    }

    template <class Array>
    void run(benchmark::State &state, bool shared)
    {
        std::vector<Array> tables;
        for (size_t t = 0; t < kTables; ++t)
            tables.push_back(make<Array>(table(t)));
        size_t bytes = 0;
        for (auto _ : state)
        {
            state.PauseTiming();
            std::vector<Array> objects;
            objects.reserve(kObjects);
            const size_t before = g_allocated.load();
            state.ResumeTiming();
            for (size_t i = 0; i < kObjects; ++i)
                objects.push_back(shared ? tables[i % kTables] : make<Array>(table(i)));
            state.PauseTiming();
            // The holders were reserved before counting: add their size.
            bytes = g_allocated.load() - before + kObjects * sizeof(Array);
            benchmark::DoNotOptimize(objects.data());
            state.ResumeTiming();
        }
        state.counters["heap_bytes_per_object"] = static_cast<double>(bytes) / kObjects;
    }

    void BM_VectorDistinct(benchmark::State &state) { run<std::vector<double>>(state, false); }
    void BM_SharedArrayDistinct(benchmark::State &state) { run<le::SharedArray<double>>(state, false); }
    void BM_VectorShared(benchmark::State &state) { run<std::vector<double>>(state, true); }
    void BM_SharedArrayShared(benchmark::State &state) { run<le::SharedArray<double>>(state, true); }
}

BENCHMARK(BM_VectorDistinct)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_SharedArrayDistinct)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_VectorShared)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_SharedArrayShared)->Unit(benchmark::kMillisecond);

BENCHMARK_MAIN();
