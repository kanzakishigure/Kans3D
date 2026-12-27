#pragma once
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
        explicit ContentHasher(Backend backend = Backend::Automatic);
        ~ContentHasher();
        ContentHasher(const ContentHasher&)            = delete;
        ContentHasher& operator=(const ContentHasher&) = delete;

        void Update(const void* data, size_t size);
        // Finalizes this stream. Use a new hasher for the next message.
        std::string Finish();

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

    std::string ComputeContentDigest(const void* data, size_t size);
    std::string ComputeContentDigest(const std::vector<std::byte>& bytes);
    bool        IsContentDigest(const std::string& digest);
} // namespace Kans
