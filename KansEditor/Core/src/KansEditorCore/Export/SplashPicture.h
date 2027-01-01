#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <exception>
#include <filesystem>
#include "Kans3D/Asset/Runtime/TextureData.h"
#ifdef _WIN32
#include "Kans3D/Platform/Windows/WindowsSplash.h"
#endif
namespace Kans
{
    struct SplashSource
    {
        std::filesystem::path  File, Picture;
        std::vector<std::byte> Bytes;

        // Decoding consumes the source bytes.
        TextureData Decode(std::string* metadataDigest = nullptr);
    };
    SplashSource ReadSplashSource(const std::filesystem::path& root, const std::filesystem::path& picture);
    std::string  SplashWarning(const std::filesystem::path& picture, const std::exception& error);
#ifdef _WIN32
    KANS_EDITOR_API SplashPicture PrepareSplashPicture(const TextureData& texture, glm::vec3 background);
    KANS_EDITOR_API SplashPicture PrepareSplashPicture(const std::filesystem::path& root,
                                                       const SplashSettings&        settings);
#endif
} // namespace Kans
