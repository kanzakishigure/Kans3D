#include "kspch.h"
#include "FrameCapture.h"
#include "Kans3D/Core/FileSystem/ToolOutput.h"
#include <stdexcept>
namespace Kans::RenderHardware
{
    void CheckFrameCapturePath(const std::string& path)
    {
        auto extension = std::filesystem::u8path(path).extension().u8string();
        for (char& c : extension)
            if (c >= 'A' && c <= 'Z')
                c += 'a' - 'A';
        if (path.find('\0') != std::string::npos || extension != ".ppm")
            throw std::invalid_argument("Choose a .ppm file for frame capture");
    }
    void WriteFrameCapture(const std::string& path,
                           uint32_t           width,
                           uint32_t           height,
                           const uint8_t*     rgba,
                           bool               bottomUp,
                           bool               bgra)
    {
        CheckFrameCapturePath(path);
        std::string output = "P6\n" + std::to_string(width) + " " + std::to_string(height) + "\n255\n";
        output.reserve(output.size() + size_t(width) * height * 3);
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
            {
                auto pixel = rgba + (size_t(bottomUp ? height - 1 - y : y) * width + x) * 4;
                char rgb[] = {char(pixel[bgra ? 2 : 0]), char(pixel[1]), char(pixel[bgra ? 0 : 2])};
                output.append(rgb, 3);
            }
        if (auto error = SaveToolText(std::filesystem::u8path(path), output))
            throw std::runtime_error(error->Message);
    }
} // namespace Kans::RenderHardware
