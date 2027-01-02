#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Kans
{
    class ContentHasher
    {
    public:
        enum class Backend
        {
            Automatic,
            Portable
        };
        explicit KANS_API ContentHasher(Backend backend = Backend::Automatic);
        KANS_API ~ContentHasher();
        ContentHasher(const ContentHasher&)            = delete;
        ContentHasher& operator=(const ContentHasher&) = delete;

        KANS_API void Update(const void* data, size_t size);
        // Finalizes this stream. Use a new hasher for the next message.
        KANS_API std::string Finish();

    private:
        std::array<uint32_t, 8>
            m_State {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::array<uint8_t, 64> m_Block {};
        uint64_t                m_Size = 0;
#ifdef _WIN32
        void* m_Handle = nullptr;
#endif
        void (*m_Compress)(std::array<uint32_t, 8>&, const uint8_t*);
    };

    KANS_API std::string ComputeContentDigest(const void* data, size_t size);
    KANS_API std::string ComputeContentDigest(const std::vector<std::byte>& bytes);
    KANS_API bool        IsContentDigest(const std::string& digest);
} // namespace Kans
