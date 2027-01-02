#pragma once
#include "ToolOutput.h"
#include <stdexcept>

namespace Kans
{
    inline void CheckPngOutput(const std::filesystem::path& file, const std::vector<std::filesystem::path>& inputs)
    {
        namespace fs   = std::filesystem;
        auto extension = file.extension().u8string();
        for (char& c : extension)
            if (c >= 'A' && c <= 'Z')
                c += 'a' - 'A';
        if (extension != ".png" || file.u8string().find('\0') != std::string::npos)
            throw std::invalid_argument("Choose a .png output file");
        const auto status = fs::symlink_status(file);
        if (fs::exists(status) && !fs::is_regular_file(status))
            throw std::invalid_argument("Choose a regular PNG file for " + file.u8string());
        const auto path = fs::weakly_canonical(fs::absolute(file));
        for (const auto& input : inputs)
        {
            const auto other = fs::weakly_canonical(fs::absolute(input));
#ifdef _WIN32
            const bool same = _wcsicmp(path.c_str(), other.c_str()) == 0;
#else
            const bool same = path == other;
#endif
            if (same || (fs::exists(status) && fs::exists(input) && fs::equivalent(file, input)))
                throw std::invalid_argument("Use separate input and output files for " + file.u8string());
        }
    }

    // The editor and the standalone test renderer link separate copies of stb_image_write.
    template<class Encoder>
    void SavePngOutput(const std::filesystem::path& destination,
                       Encoder                      encode,
                       int                          width,
                       int                          height,
                       int                          channels,
                       const void*                  pixels,
                       int                          stride)
    {
        std::vector<std::byte> output;
        const auto             write = [](void* context, void* data, int count) {
            auto&       encoded = *static_cast<std::vector<std::byte>*>(context);
            const auto* begin   = static_cast<const std::byte*>(data);
            encoded.insert(encoded.end(), begin, begin + count);
        };
        if (!encode(write, &output, width, height, channels, pixels, stride))
            throw std::runtime_error("Cannot write PNG " + destination.u8string());
        if (auto failure = SaveToolOutput(destination, output))
            throw std::runtime_error(failure->Message);
    }
} // namespace Kans
