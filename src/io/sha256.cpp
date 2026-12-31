#include "sha256.hpp"

#include <algorithm>
#include <bit>

#if defined(__x86_64__)
#include <cpuid.h>
#include <immintrin.h>
#endif

namespace le
{
    namespace
    {
        alignas(16) constexpr std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

        void blocks(std::uint32_t *state, const unsigned char *data, std::size_t count)
        {
            static const bool fast = sha256_detail::has_sha_instructions();
            (fast ? sha256_detail::sha256_blocks_fast : sha256_detail::sha256_blocks)(state, data, count);
        }
    }

    namespace sha256_detail
    {
        void sha256_blocks(std::uint32_t *state, const unsigned char *data, std::size_t count)
        {
            for (; count > 0; --count, data += 64)
            {
                std::uint32_t w[64];
                for (int i = 0; i < 16; ++i)
                    w[i] = std::uint32_t{data[4 * i]} << 24 | std::uint32_t{data[4 * i + 1]} << 16 | std::uint32_t{data[4 * i + 2]} << 8 | data[4 * i + 3];
                for (int i = 16; i < 64; ++i)
                {
                    const std::uint32_t a = w[i - 15], b = w[i - 2];
                    w[i] = w[i - 16] + (std::rotr(a, 7) ^ std::rotr(a, 18) ^ a >> 3) + w[i - 7] + (std::rotr(b, 17) ^ std::rotr(b, 19) ^ b >> 10);
                }
                auto [a, b, c, d, e, f, g, h] = std::array{state[0], state[1], state[2], state[3], state[4], state[5], state[6], state[7]};
                // One round; the next one has every name moved on by one.
                const auto round = [&w](int i, std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t &d, std::uint32_t e, std::uint32_t f, std::uint32_t g, std::uint32_t &h)
                {
                    h += (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) + (g ^ (e & (f ^ g))) + k[i] + w[i];
                    d += h;
                    h += (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) + ((a & b) | (c & (a | b)));
                };
                for (int i = 0; i < 64; i += 8)
                {
                    round(i, a, b, c, d, e, f, g, h);
                    round(i + 1, h, a, b, c, d, e, f, g);
                    round(i + 2, g, h, a, b, c, d, e, f);
                    round(i + 3, f, g, h, a, b, c, d, e);
                    round(i + 4, e, f, g, h, a, b, c, d);
                    round(i + 5, d, e, f, g, h, a, b, c);
                    round(i + 6, c, d, e, f, g, h, a, b);
                    round(i + 7, b, c, d, e, f, g, h, a);
                }
                const std::uint32_t after[] = {a, b, c, d, e, f, g, h};
                for (int i = 0; i < 8; ++i)
                    state[i] += after[i];
            }
        }

#if defined(__x86_64__)
        bool has_sha_instructions()
        {
            unsigned a = 0, b = 0, c = 0, d = 0;
            if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & bit_SSSE3) || !(c & bit_SSE4_1))
                return false;
            return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & 1u << 29);
        }

        __attribute__((target("sha,sse4.1,ssse3"))) void sha256_blocks_fast(std::uint32_t *state, const unsigned char *data, std::size_t count)
        {
            // The instructions want the state as (a b e f) and (c d g h).
            const __m128i swap = _mm_set_epi64x(0x0c0d0e0f08090a0b, 0x0405060700010203);
            const __m128i dcba = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(state)), 0xb1);
            const __m128i hgfe = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(state + 4)), 0x1b);
            __m128i abef = _mm_alignr_epi8(dcba, hgfe, 8), cdgh = _mm_blend_epi16(hgfe, dcba, 0xf0);
            for (; count > 0; --count, data += 64)
            {
                const __m128i abef_before = abef, cdgh_before = cdgh;
                __m128i w[4];
                for (int i = 0; i < 16; ++i)
                {
                    __m128i &now = w[i % 4];
                    if (i < 4)
                        now = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i *>(data + 16 * i)), swap);
                    else
                    {
                        const __m128i last = w[(i + 3) % 4], before = w[(i + 2) % 4];
                        now = _mm_sha256msg2_epu32(_mm_add_epi32(_mm_sha256msg1_epu32(now, w[(i + 1) % 4]), _mm_alignr_epi8(last, before, 4)), last);
                    }
                    const __m128i with_k = _mm_add_epi32(now, _mm_load_si128(reinterpret_cast<const __m128i *>(k + 4 * i)));
                    cdgh = _mm_sha256rnds2_epu32(cdgh, abef, with_k);
                    abef = _mm_sha256rnds2_epu32(abef, cdgh, _mm_shuffle_epi32(with_k, 0x0e));
                }
                abef = _mm_add_epi32(abef, abef_before);
                cdgh = _mm_add_epi32(cdgh, cdgh_before);
            }
            const __m128i feba = _mm_shuffle_epi32(abef, 0x1b), dchg = _mm_shuffle_epi32(cdgh, 0xb1);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(state), _mm_blend_epi16(feba, dchg, 0xf0));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(state + 4), _mm_alignr_epi8(dchg, feba, 8));
        }
#else
        bool has_sha_instructions() { return false; }
        void sha256_blocks_fast(std::uint32_t *state, const unsigned char *data, std::size_t count) { sha256_blocks(state, data, count); }
#endif
    }

    void Sha256::add(std::string_view text)
    {
        const auto *data = reinterpret_cast<const unsigned char *>(text.data());
        std::size_t left = text.size(), held = bytes_ % 64;
        bytes_ += left;
        if (held > 0)
        {
            const std::size_t part = std::min(left, 64 - held);
            std::copy_n(data, part, rest_.begin() + static_cast<std::ptrdiff_t>(held));
            data += part;
            left -= part;
            if (held + part < 64)
                return;
            blocks(state_.data(), rest_.data(), 1);
        }
        blocks(state_.data(), data, left / 64);
        std::copy_n(data + left / 64 * 64, left % 64, rest_.begin());
    }

    std::string Sha256::hex() const
    {
        // A 1, zeros, and the length in bits in the last eight bytes of a block.
        std::array<std::uint32_t, 8> state = state_;
        unsigned char end[128] = {};
        const std::size_t held = bytes_ % 64, size = held < 56 ? 64 : 128;
        std::copy_n(rest_.begin(), held, end);
        end[held] = 0x80;
        for (std::size_t i = 0; i < 8; ++i)
            end[size - 1 - i] = static_cast<unsigned char>(bytes_ * 8 >> 8 * i);
        blocks(state.data(), end, size / 64);
        std::string out;
        for (const std::uint32_t word : state)
            for (int shift = 28; shift >= 0; shift -= 4)
                out += "0123456789abcdef"[word >> shift & 15];
        return out;
    }

    std::string sha256(std::string_view text)
    {
        Sha256 all;
        all.add(text);
        return all.hex();
    }
}
