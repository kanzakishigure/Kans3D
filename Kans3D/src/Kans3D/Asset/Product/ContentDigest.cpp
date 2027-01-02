#include "kspch.h"
#include "ContentDigest.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>

#include <bcrypt.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#include <immintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#if defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#endif

namespace Kans
{
    namespace
    {
        constexpr std::array<uint32_t, 64> kRounds {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t Rotate(uint32_t value, unsigned bits) { return (value >> bits) | (value << (32 - bits)); }
        void     Compress(std::array<uint32_t, 8>& state, const uint8_t* block)
        {
            std::array<uint32_t, 64> words {};
            for (size_t i = 0; i < 16; ++i)
                words[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
                           (uint32_t(block[i * 4 + 2]) << 8) | block[i * 4 + 3];
            for (size_t i = 16; i < 64; ++i)
            {
                const auto a = words[i - 15], b = words[i - 2];
                words[i] = words[i - 16] + (Rotate(a, 7) ^ Rotate(a, 18) ^ (a >> 3)) + words[i - 7] +
                           (Rotate(b, 17) ^ Rotate(b, 19) ^ (b >> 10));
            }
            auto a = state[0], b = state[1], c = state[2], d = state[3];
            auto e = state[4], f = state[5], g = state[6], h = state[7];
            for (size_t i = 0; i < 64; ++i)
            {
                const auto t1 =
                    h + (Rotate(e, 6) ^ Rotate(e, 11) ^ Rotate(e, 25)) + ((e & f) ^ (~e & g)) + kRounds[i] + words[i];
                const auto t2 = (Rotate(a, 2) ^ Rotate(a, 13) ^ Rotate(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
                h             = g;
                g             = f;
                f             = e;
                e             = d + t1;
                d             = c;
                c             = b;
                b             = a;
                a             = t1 + t2;
            }
            state[0] += a;
            state[1] += b;
            state[2] += c;
            state[3] += d;
            state[4] += e;
            state[5] += f;
            state[6] += g;
            state[7] += h;
        }
#if !defined(_WIN32) && (defined(__x86_64__) || defined(__i386__))
        __attribute__((target("sha,ssse3"))) void CompressSHA(std::array<uint32_t, 8>& state, const uint8_t* block)
        {
            // SHA256RNDS2 alternates the ABEF and CDGH halves, high lane first.
            auto       abef  = _mm_set_epi32(state[0], state[1], state[4], state[5]);
            auto       cdgh  = _mm_set_epi32(state[2], state[3], state[6], state[7]);
            const auto first = abef, second = cdgh;
            const auto swap = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
            __m128i    words[4];
            for (unsigned i = 0; i < 16; ++i)
            {
                auto& w = words[i % 4];
                if (i < 4)
                    w = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(block + 16 * i)), swap);
                else
                {
                    const auto last = words[(i + 3) % 4];
                    w               = _mm_sha256msg1_epu32(w, words[(i + 1) % 4]);
                    w               = _mm_add_epi32(w, _mm_alignr_epi8(last, words[(i + 2) % 4], 4));
                    w               = _mm_sha256msg2_epu32(w, last);
                }
                const auto wk =
                    _mm_add_epi32(w, _mm_loadu_si128(reinterpret_cast<const __m128i*>(kRounds.data() + 4 * i)));
                cdgh = _mm_sha256rnds2_epu32(cdgh, abef, wk);
                abef = _mm_sha256rnds2_epu32(abef, cdgh, _mm_srli_si128(wk, 8));
            }
            abef = _mm_add_epi32(abef, first);
            cdgh = _mm_add_epi32(cdgh, second);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(state.data()),
                             _mm_shuffle_epi32(_mm_unpackhi_epi64(abef, cdgh), 0xb1));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(state.data() + 4),
                             _mm_shuffle_epi32(_mm_unpacklo_epi64(abef, cdgh), 0xb1));
        }

        bool HasSHA()
        {
            unsigned a, b, c, d;
            return __get_cpuid(1, &a, &b, &c, &d) && (c & bit_SSSE3) && __get_cpuid_count(7, 0, &a, &b, &c, &d) &&
                   (b & bit_SHA);
        }
#elif !defined(_WIN32) && defined(__aarch64__)
#ifdef __clang__
        __attribute__((target("sha2")))
#else
        __attribute__((target("+crypto")))
#endif
        void
        CompressSHA(std::array<uint32_t, 8>& state, const uint8_t* block)
        {
            auto       abcd = vld1q_u32(state.data()), efgh = vld1q_u32(state.data() + 4);
            uint32x4_t words[4];
            for (unsigned i = 0; i < 16; ++i)
            {
                auto& w = words[i % 4];
                if (i < 4)
                    w = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(block + 16 * i)));
                else
                    w = vsha256su1q_u32(vsha256su0q_u32(w, words[(i + 1) % 4]), words[(i + 2) % 4], words[(i + 3) % 4]);
                const auto wk       = vaddq_u32(w, vld1q_u32(kRounds.data() + 4 * i));
                const auto previous = abcd;
                abcd                = vsha256hq_u32(abcd, efgh, wk);
                efgh                = vsha256h2q_u32(efgh, previous, wk);
            }
            vst1q_u32(state.data(), vaddq_u32(abcd, vld1q_u32(state.data())));
            vst1q_u32(state.data() + 4, vaddq_u32(efgh, vld1q_u32(state.data() + 4)));
        }
        bool HasSHA()
        {
#if defined(__ARM_FEATURE_SHA2)
            return true;
#elif defined(__linux__)
            return getauxval(AT_HWCAP) & HWCAP_SHA2;
#elif defined(__APPLE__)
            int    supported = 0;
            size_t size      = sizeof(supported);
            return sysctlbyname("hw.optional.arm.FEAT_SHA256", &supported, &size, nullptr, 0) == 0 && supported;
#else
            return false;
#endif
        }
#endif
    } // namespace

    ContentHasher::ContentHasher(Backend backend) : m_Compress(Compress)
    {
        if (backend == Backend::Portable)
            return;
#ifdef _WIN32
        if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &m_Handle, nullptr, 0, nullptr, 0, 0) < 0)
            m_Handle = nullptr;
#elif defined(__x86_64__) || defined(__i386__) || defined(__aarch64__)
        static const bool available = HasSHA();
        if (available)
            m_Compress = CompressSHA;
#endif
    }

    ContentHasher::~ContentHasher()
    {
#ifdef _WIN32
        if (m_Handle)
            BCryptDestroyHash(m_Handle);
#endif
    }

    void ContentHasher::Update(const void* data, size_t size)
    {
        auto bytes = static_cast<const uint8_t*>(data);
#ifdef _WIN32
        if (m_Handle)
        {
            while (size)
            {
                const auto part = static_cast<ULONG>((std::min)(size, size_t(1) << 30));
                if (BCryptHashData(m_Handle, const_cast<PUCHAR>(bytes), part, 0) < 0)
                    throw std::runtime_error("BCrypt could not update SHA-256");
                bytes += part;
                size -= part;
            }
            return;
        }
#endif
        while (size)
        {
            const size_t used  = m_Size % 64;
            const auto   count = (std::min)(size, 64 - used);
            if (count == 64)
                m_Compress(m_State, bytes);
            else
            {
                std::memcpy(m_Block.data() + used, bytes, count);
                if (used + count == 64)
                    m_Compress(m_State, m_Block.data());
            }
            m_Size += count;
            bytes += count;
            size -= count;
        }
    }

    std::string ContentHasher::Finish()
    {
        std::array<uint8_t, 32> result;
#ifdef _WIN32
        if (m_Handle)
        {
            if (BCryptFinishHash(m_Handle, result.data(), 32, 0) < 0)
                throw std::runtime_error("BCrypt could not finish SHA-256");
        }
        else
#endif
        {
            const uint64_t          bits = m_Size * 8;
            std::array<uint8_t, 72> padding {0x80};
            const size_t            count = 64 - (m_Size + 8) % 64;
            for (size_t i = 0; i < 8; ++i)
                padding[count + 7 - i] = static_cast<uint8_t>(bits >> (8 * i));
            Update(padding.data(), count + 8);
            for (size_t i = 0; i < 32; ++i)
                result[i] = static_cast<uint8_t>(m_State[i / 4] >> (24 - 8 * (i % 4)));
        }
        constexpr char hex[] = "0123456789abcdef";
        std::string    digest(64, '0');
        for (size_t i = 0; i < 32; ++i)
        {
            digest[2 * i]     = hex[result[i] >> 4];
            digest[2 * i + 1] = hex[result[i] & 15];
        }
        return digest;
    }

    std::string ComputeContentDigest(const void* data, size_t size)
    {
        ContentHasher hash;
        hash.Update(data, size);
        return hash.Finish();
    }

    std::string ComputeContentDigest(const std::vector<std::byte>& bytes)
    {
        return ComputeContentDigest(bytes.data(), bytes.size());
    }

    bool IsContentDigest(const std::string& digest)
    {
        return digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == std::string::npos;
    }
} // namespace Kans
