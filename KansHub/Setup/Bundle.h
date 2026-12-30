#pragma once
#include <array>
#include <cstdint>
#include <fstream>
#include <stdexcept>
namespace Kans::Hub::Bundle
{
    // Component ZIPs precede the small Hub ZIP. The latter also carries the component index.
    struct Trailer
    {
        uint64_t                      Offset, Size;
        std::array<unsigned char, 32> Digest;
    };
    static_assert(sizeof(Trailer) == 48);
    inline Trailer ReadTrailer(std::ifstream& stream)
    {
        Trailer header {};
        stream.seekg(-std::streamoff(sizeof(header)), std::ios::end);
        auto end = stream.tellg();
        if (!stream.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.Size >= (1ULL << 31) ||
            header.Size > uint64_t(end) || header.Offset != uint64_t(end) - header.Size)
            throw std::runtime_error("Incomplete setup file.");
        stream.seekg(header.Offset);
        return header;
    }
} // namespace Kans::Hub::Bundle
