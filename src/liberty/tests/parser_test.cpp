// The parser on whole libraries; its own tests are src/io's.

#include <le/liberty.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

using namespace le::liberty;

namespace
{
    struct Counter : NullVisitor
    {
        int cells = 0, groups = 0, depth = 0, max_depth = 0;
        void begin_group(std::string_view name, std::span<const Value>, const Location &) override
        {
            ++groups;
            if (name == "cell")
                ++cells;
            max_depth = std::max(max_depth, ++depth);
        }
        void end_group(const Location &) override { --depth; }
    };
}

TEST(LibertyParser, GeneratedLibraryParsesCleanly)
{
    Counter counter;
    const auto r = parse_file(LIBERTY_TEST_DATA_DIR "/sta_tt_0p9v_nldm.lib", counter);
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(r->ok()) << r->errors[0].text;
    EXPECT_EQ(counter.cells, 20);
    EXPECT_EQ(counter.depth, 0);
}

// Needs LIBERTY_BENCH_DATA with
// the ISPD22 Nangate45 CCS library; skipped without it.
TEST(LibertyParser, BenchNangate45Ccs)
{
    const char *root = std::getenv("LIBERTY_BENCH_DATA");
    if (!root)
        GTEST_SKIP() << "LIBERTY_BENCH_DATA not set";
    const std::string path = std::string(root) + "/__Nangate/NangateOpenCellLibrary_typical_ccs.lib";
    if (!std::filesystem::exists(path))
        GTEST_SKIP() << path << " not found";
    Counter counter;
    const auto start = std::chrono::steady_clock::now();
    const auto r = parse_file(path, counter);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(r->ok()) << r->errors[0].text;
    EXPECT_GT(counter.cells, 100);
    const double mb = static_cast<double>(r->bytes) / 1e6;
    std::printf("[bench] Nangate45 CCS: %.1f MB in %.3f s = %.0f MB/s, %d cells, %d groups\n", mb, seconds, mb / seconds, counter.cells,
                counter.groups);
    RecordProperty("mb_per_s", static_cast<int>(mb / seconds));
}
