#include "FileSystem.h"

namespace Kans
{
    bool KansFileSystem::IsEditorRoot(const std::filesystem::path& dir)
    {
        if (dir.empty())
            return false;

        std::error_code error;
        return std::filesystem::is_directory(dir / "Resources", error) &&
               std::filesystem::is_regular_file(dir / "KansEditor.ini", error);
    }

    std::optional<std::filesystem::path> KansFileSystem::FindEditorRoot(const std::filesystem::path& executableDir,
                                                                        const std::filesystem::path& currentDir)
    {
        if (IsEditorRoot(executableDir))
            return executableDir;

        for (auto dir = currentDir; !dir.empty(); dir = dir.parent_path())
        {
            if (IsEditorRoot(dir))
                return dir;
            if (dir == dir.parent_path())
                break;
        }
        return std::nullopt;
    }
} // namespace Kans
