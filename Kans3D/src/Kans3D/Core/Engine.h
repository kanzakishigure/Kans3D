#pragma once
#include <filesystem>
#include <string>

namespace Kans
{
    inline constexpr const char* EngineVersion = "1.0.0";
    const char*                  EngineBuildId();
    std::string                  EngineLabel();

    // Only a source build has a KansSource.paths file. The installed layout is relative to the executable.
    struct EnginePaths
    {
        std::filesystem::path Root, Vendor, Video, VisualStudio, Dotnet;
        bool                  Source = false;
    };
    EnginePaths        ResolveEnginePaths(const std::filesystem::path& directory);
    const EnginePaths& EngineInstallation();
} // namespace Kans
