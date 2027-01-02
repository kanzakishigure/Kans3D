#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "PluginManifest.h"
namespace Kans
{
    std::filesystem::path EnginePluginDirectory()
    {
        return EnginePluginDirectory(KansFileSystem::GetExecutableDirectory());
    }

    std::filesystem::path EnginePluginDirectory(const std::filesystem::path& executableDirectory)
    {
        namespace fs              = std::filesystem;
        const auto      installed = executableDirectory / "Plugins";
        std::error_code error;
        if (fs::is_directory(installed, error))
            return installed;
        for (auto dir = executableDirectory; !dir.empty() && dir != dir.parent_path(); dir = dir.parent_path())
            if (fs::is_regular_file(dir / "Kans3D/CMakeLists.txt", error) && fs::is_directory(dir / "Plugins", error))
                return dir / "Plugins";
        return installed;
    }
} // namespace Kans
