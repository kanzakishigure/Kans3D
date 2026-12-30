#include "kspch.h"
#include "Engine.h"
#include <fstream>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "KansBuild.h"

namespace Kans
{
    const char* EngineBuildId() { return KANS_BUILD_ID; }
    std::string EngineLabel() { return std::string(EngineVersion) + " (" + EngineBuildId() + ")"; }

    EnginePaths ResolveEnginePaths(const std::filesystem::path& directory)
    {
        EnginePaths paths;
        paths.Root   = directory;
        paths.Vendor = directory / "Licenses";
        paths.Video  = paths.Vendor / "ffmpeg-bin";
        paths.Dotnet = directory / "dotnet";
        if (std::filesystem::exists(directory / "version"))
            return paths;
        if (std::ifstream source {directory / "KansSource.paths"})
        {
            paths.Source = true;
            for (auto* path : {&paths.Vendor, &paths.Video, &paths.VisualStudio, &paths.Dotnet})
            {
                std::string line;
                if (!std::getline(source, line))
                    throw std::runtime_error("Cannot read KansSource.paths in " + directory.u8string());
                *path = std::filesystem::u8path(line);
            }
        }
        return paths;
    }

    const EnginePaths& EngineInstallation()
    {
        static const auto paths = ResolveEnginePaths(KansFileSystem::GetExecutableDirectory());
        return paths;
    }
} // namespace Kans
