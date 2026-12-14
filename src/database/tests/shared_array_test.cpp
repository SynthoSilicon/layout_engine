#include "../database.hpp"
#include <gtest/gtest.h>

#include <span>
#include <thread>
#include <vector>

using namespace le;

TEST(SharedArray, IsOnePointerAndEmptyAllocatesNothing)
{
    static_assert(sizeof(SharedArray<double>) == sizeof(void *));
    const SharedArray<double> empty;
    EXPECT_TRUE(empty.empty());
    EXPECT_EQ(empty.data(), nullptr);
    EXPECT_EQ(empty.use_count(), 0u);
    EXPECT_EQ(SharedArray<double>(std::vector<double>{}).data(), nullptr);
}

TEST(SharedArray, CopiesShareTheElements)
{
    const SharedArray<double> table{0.5, 1.5, 2.5};
    const SharedArray<double> copy = table;
    EXPECT_TRUE(copy.shares(table));
    EXPECT_EQ(copy.data(), table.data());
    EXPECT_EQ(table.use_count(), 2u);
    EXPECT_EQ(copy, (std::vector<double>{0.5, 1.5, 2.5}));
    const std::span<const double> view = copy;
    EXPECT_EQ(view.size(), 3u);
    EXPECT_EQ(copy.back(), 2.5);
}

TEST(SharedArray, ReplacingItLeavesEveryCopyAsItWas)
{
    SharedArray<uint32_t> field{1, 2, 3};
    const SharedArray<uint32_t> held = field;
    field = std::vector<uint32_t>{7};
    EXPECT_EQ(held, (std::vector<uint32_t>{1, 2, 3}));
    EXPECT_EQ(field, std::vector<uint32_t>{7});
    EXPECT_FALSE(held.shares(field));
    EXPECT_EQ(held.use_count(), 1u);
}

TEST(SharedArray, EqualArraysCompareEqualWithoutSharing)
{
    const SharedArray<float> a{1.0f, 2.0f};
    const SharedArray<float> b{1.0f, 2.0f};
    EXPECT_EQ(a, b);
    EXPECT_FALSE(a.shares(b));
    EXPECT_NE(a, (SharedArray<float>{1.0f}));
}

// Copies made and dropped on several threads at once leave the count right.
TEST(SharedArray, CopiesOnManyThreads)
{
    const SharedArray<double> table{1.0, 2.0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&]
                             {
                                 for (int i = 0; i < 10000; ++i)
                                 {
                                     SharedArray<double> copy = table;
                                     SharedArray<double> moved = std::move(copy);
                                     ASSERT_EQ(moved.size(), 2u);
                                 } });
    for (std::thread &thread : threads)
        thread.join();
    EXPECT_EQ(table.use_count(), 1u);
}
