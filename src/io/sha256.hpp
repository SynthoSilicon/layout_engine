#pragma once
// SHA-256 (FIPS 180-4), to tell whether a file is still the one it was. With
// the processor's instructions for it where it has them.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace le
{
    class Sha256
    {
    public:
        /// @brief More of the text; any number of parts gives what the whole does.
        void add(std::string_view text);
        /// @brief The hash of what was added, as 64 lower-case hexadecimal digits.
        std::string hex() const;

    private:
        std::array<std::uint32_t, 8> state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::array<unsigned char, 64> rest_{}; // the start of a block that isn't full
        std::uint64_t bytes_ = 0;
    };

    /// @brief One text's.
    std::string sha256(std::string_view text);

    namespace sha256_detail
    {
        /// @brief Whether this processor has the instructions.
        bool has_sha_instructions();
        /// @brief `count` blocks of 64 bytes, without the instructions and, where there are
        /// some, with them.
        void sha256_blocks(std::uint32_t *state, const unsigned char *blocks, std::size_t count);
        void sha256_blocks_fast(std::uint32_t *state, const unsigned char *blocks, std::size_t count);
    }
}
