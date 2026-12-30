#pragma once
#include <cstdint>
#include <stdexcept>
#include "Kans3D/Asset/Product/ContentDigest.h"

namespace Kans::ShaderArchive
{
    using Bytes = std::vector<std::byte>;
    inline void Check(bool valid, const char* message)
    {
        if (!valid)
            throw std::invalid_argument(message);
    }

    struct Writer
    {
        Bytes Data;

        void Word(uint32_t value)
        {
            for (unsigned shift = 0; shift < 32; shift += 8)
                Data.push_back(std::byte(value >> shift));
        }
        void Count(size_t value)
        {
            Check(value <= UINT32_MAX, "Shader record exceeds the 32-bit count field");
            Word(uint32_t(value));
        }
        void Text(const std::string& value)
        {
            Count(value.size());
            for (char c : value)
                Data.push_back(std::byte(c));
        }
        Bytes Finish()
        {
            Text(ComputeContentDigest(Data));
            return std::move(Data);
        }
    };

    class Reader
    {
    public:
        explicit Reader(const Bytes& bytes) : m_Data(bytes), m_End(bytes.size())
        {
            Check(m_End >= 68, "Incomplete shader archive");
            m_Pos             = m_End - 68;
            const auto digest = Text();
            m_End -= 68;
            Check(IsContentDigest(digest) && ComputeContentDigest({bytes.begin(), bytes.begin() + m_End}) == digest,
                  "Shader archive checksum failed");
            m_Pos = 0;
        }
        uint32_t Word()
        {
            Check(m_End - m_Pos >= 4, "Incomplete shader record");
            uint32_t value = 0;
            for (unsigned shift = 0; shift < 32; shift += 8)
                value |= uint32_t(m_Data[m_Pos++]) << shift;
            return value;
        }
        uint32_t Count(size_t stride = 4)
        {
            const auto count = Word();
            Check(count <= (m_End - m_Pos) / stride, "Invalid shader record count");
            return count;
        }
        std::string Text()
        {
            const auto length = Count(1);
            const auto begin  = m_Pos;
            m_Pos += length;
            return {reinterpret_cast<const char*>(m_Data.data() + begin), length};
        }
        void Finish() const { Check(m_Pos == m_End, "Trailing shader data"); }

    private:
        const Bytes& m_Data;
        size_t       m_End, m_Pos = 0;
    };
} // namespace Kans::ShaderArchive
