#include <vector>
#include "FileSystem.h"
#if defined(_WIN32)
#include <Windows.h>
#endif

namespace Kans
{
    std::filesystem::path KansFileSystem::GetExecutablePath()
    {
#if defined(_WIN32)
        std::vector<wchar_t> executable(32768);
        const auto           length = GetModuleFileNameW(nullptr, executable.data(), DWORD(executable.size()));
        if (length == 0)
            throw std::system_error(GetLastError(), std::system_category(), "GetModuleFileNameW failed");
        if (length >= executable.size())
            throw std::system_error(ERROR_INSUFFICIENT_BUFFER, std::system_category(), "Executable path is too long");
        return std::filesystem::path(std::wstring(executable.data(), length));
#else
        return std::filesystem::read_symlink("/proc/self/exe");
#endif
    }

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
