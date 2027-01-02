#include "kspch.h"
#include "Engine.h"
#include "Kans3D/Core/WorkCancellation.h"
#include <cstdlib>
#include <fstream>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/FileSystem/FileTrace.h"
#include "KansBuild.h"

namespace Kans
{
    std::atomic<bool> FileTrace::Active {false};
    std::mutex        FileTrace::Mutex;
    FileTrace::Paths  FileTrace::Files;

    const std::atomic<bool>*& WorkCancellation::Current()
    {
        static thread_local const std::atomic<bool>* value {};
        return value;
    }

    const char* EngineBuildId() { return KANS_BUILD_ID; }
    std::string EngineLabel() { return std::string(EngineVersion) + " (" + EngineBuildId() + ")"; }

    std::filesystem::path EngineStorageDirectory()
    {
        const std::filesystem::path relative = "Kans3D";
#ifdef _WIN32
        if (const auto* appdata = _wgetenv(L"APPDATA"); appdata && *appdata)
            return std::filesystem::path(appdata) / relative;
        if (const auto* home = _wgetenv(L"HOME"); home && *home)
            return std::filesystem::path(home) / ".config" / relative;
#else
        if (const auto* config = std::getenv("XDG_CONFIG_HOME"); config && *config)
            return std::filesystem::u8path(config) / relative;
        if (const auto* homeDirectory = std::getenv("HOME"); homeDirectory && *homeDirectory)
            return std::filesystem::u8path(homeDirectory) / ".config" / relative;
#endif
        return std::filesystem::path(".config") / relative;
    }

    std::filesystem::path EngineUserDirectory()
    {
        auto directory = EngineStorageDirectory();
        if (!EngineInstallation().Source)
            directory /= EngineVersion;
        return directory;
    }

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
