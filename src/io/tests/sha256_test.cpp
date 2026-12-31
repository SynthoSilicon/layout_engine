// SHA-256, against the values that coreutils' sha256sum gives.

#include "../sha256.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

using namespace le;

TEST(Sha256, KnownValues)
{
    EXPECT_EQ(sha256(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(sha256("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(sha256(std::string(1000000, 'a')), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

// Lengths about a block's end, in one part or in several.
TEST(Sha256, AnyParts)
{
    std::mt19937 random(8);
    std::string text;
    for (int i = 0; i < 300; ++i)
        text += static_cast<char>(random());
    for (std::size_t length = 0; length <= text.size(); ++length)
    {
        const std::string_view all = std::string_view(text).substr(0, length);
        Sha256 parts;
        for (std::size_t at = 0; at < length;)
        {
            const std::size_t part = random() % 90;
            parts.add(all.substr(at, part));
            at += part;
        }
        ASSERT_EQ(parts.hex(), sha256(all)) << length;
    }
}

// The processor's instructions do the same as the code for those without.
TEST(Sha256, WithAndWithoutInstructions)
{
    if (!sha256_detail::has_sha_instructions())
        GTEST_SKIP() << "this processor has no SHA instructions";
    std::mt19937 random(8);
    for (const std::size_t count : {1u, 2u, 7u})
    {
        std::vector<unsigned char> data(64 * count);
        for (unsigned char &byte : data)
            byte = static_cast<unsigned char>(random());
        std::uint32_t slow[8], fast[8];
        for (int i = 0; i < 8; ++i)
            slow[i] = fast[i] = static_cast<std::uint32_t>(random());
        sha256_detail::sha256_blocks(slow, data.data(), count);
        sha256_detail::sha256_blocks_fast(fast, data.data(), count);
        EXPECT_TRUE(std::ranges::equal(slow, fast)) << count;
    }
}
