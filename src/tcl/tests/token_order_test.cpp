#include "../token_order.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <string>
#include <vector>

using namespace le;

TEST(TokenOrder, NumbersGoByTheirValue)
{
    const std::vector<std::string> ordered = {
        "", "D", "D[0]", "D[2]", "D[10]", "a", "a0", "a1b2", "a1b10", "a2", "a10", "a10/x", "a99999999999999999999998", "a99999999999999999999999", "a100000000000000000000000", "ab", "shape:9", "shape:10"};
    for (size_t i = 0; i < ordered.size(); ++i)
    {
        for (size_t j = 0; j < ordered.size(); ++j)
        {
            EXPECT_EQ(token_before(ordered[i], ordered[j]), i < j) << ordered[i] << " and " << ordered[j];
        }
    }
}

TEST(TokenOrder, LeadingZerosDecideOnlyWhenNothingElseDoes)
{
    EXPECT_TRUE(token_before("a01", "a1"));
    EXPECT_FALSE(token_before("a1", "a01"));
    EXPECT_TRUE(token_before("a1b1", "a01b2"));
    EXPECT_TRUE(token_before("a00", "a01"));
    EXPECT_TRUE(token_before("a0", "a00"));
}

TEST(TokenOrder, IsAStrictOrder)
{
    std::mt19937 random(7);
    std::vector<std::string> tokens(60);
    for (std::string &token : tokens)
    {
        for (int length = static_cast<int>(random() % 5); length > 0; --length)
        {
            token += "001a:\xc3"[random() % 6];
        }
    }
    for (const std::string &a : tokens)
    {
        for (const std::string &b : tokens)
        {
            EXPECT_EQ(token_before(a, b) + token_before(b, a), a != b) << a << " and " << b;
            for (const std::string &c : tokens)
            {
                if (token_before(a, b) && token_before(b, c))
                {
                    EXPECT_TRUE(token_before(a, c)) << a << ", " << b << " and " << c;
                }
            }
        }
    }
}

TEST(TokenOrder, SortingGivesTheSameOrderWithoutRepeats)
{
    std::mt19937 random(11);
    for (int round = 0; round < 2000; ++round)
    {
        // Longer than a key, with long numbers, and often starting the same, even within a number.
        const std::string start = std::vector<std::string>{"", "net:u_a/b", "pin:u10", "0", "x00"}[random() % 5];
        std::vector<std::string> strings(random() % 30);
        for (std::string &string : strings)
        {
            string = start;
            for (int length = static_cast<int>(random() % (round % 2 ? 6 : 30)); length > 0; --length)
            {
                string += "0019a:/\xc3"[random() % 8];
            }
        }
        if (round % 100 == 0)
        {
            strings.push_back(start + std::string(300, '7'));
            strings.push_back(start + std::string(299, '7') + "8");
            strings.push_back(start + std::string(256, '9'));
        }
        std::vector<Token<int>> tokens;
        for (const std::string &string : strings)
        {
            tokens.push_back({string, 0});
        }
        sort_tokens(tokens);
        std::vector<std::string> expected = strings;
        std::ranges::sort(expected, token_before);
        const auto repeated = std::ranges::unique(expected);
        expected.erase(repeated.begin(), repeated.end());
        ASSERT_EQ(tokens.size(), expected.size());
        for (size_t i = 0; i < expected.size(); ++i)
        {
            ASSERT_EQ(tokens[i].text, expected[i]) << "round " << round;
        }
    }
}
