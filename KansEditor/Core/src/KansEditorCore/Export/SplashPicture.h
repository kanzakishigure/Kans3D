#pragma once
#include <filesystem>
#ifdef _WIN32
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Platform/Windows/WindowsSplash.h"
#endif
namespace Kans
{
    std::filesystem::path SplashSourcePath(const std::filesystem::path& root, const std::filesystem::path& picture);
#ifdef _WIN32
    TextureData   LoadSplashTexture(const std::filesystem::path& root, const std::filesystem::path& picture);
    SplashPicture PrepareSplashPicture(const TextureData& texture, glm::vec3 background);
    SplashPicture PrepareSplashPicture(const std::filesystem::path& root, const SplashSettings& settings);
#endif
} // namespace Kans
