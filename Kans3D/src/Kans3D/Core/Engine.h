#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <string>

namespace Kans
{
    inline constexpr const char* EngineVersion = "1.0.1";
    KANS_API const char*         EngineBuildId();
    KANS_API std::string EngineLabel();

    // Only a source build has a KansSource.paths file. The installed layout is relative to the executable.
    struct EnginePaths
    {
        std::filesystem::path Root, Vendor, Video, VisualStudio, Dotnet;
        bool                  Source = false;
    };
    std::filesystem::path       EngineStorageDirectory();
    std::filesystem::path       EngineUserDirectory();
    EnginePaths        ResolveEnginePaths(const std::filesystem::path& directory);
    KANS_API const EnginePaths& EngineInstallation();
} // namespace Kans
