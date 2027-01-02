#pragma once
#include <filesystem>

namespace Kans::Hub
{
    // Win32's normal path parser stops at MAX_PATH on machines without the
    // long-path policy. Extended paths need absolute, normalized backslashes.
    inline std::filesystem::path Absolute(const std::filesystem::path& path, [[maybe_unused]] bool tree = false)
    {
        auto result = path.is_absolute() ? path : std::filesystem::absolute(path);
#ifdef _WIN32
        result.make_preferred();
        if ((tree || result.native().size() >= 248) && result.native().rfind(L"\\\\?\\", 0) != 0)
        {
            result = result.lexically_normal().make_preferred();
            if (result.native().rfind(L"\\\\", 0) == 0)
                return L"\\\\?\\UNC\\" + result.native().substr(2);
            return L"\\\\?\\" + result.native();
        }
#endif
        return result;
    }
} // namespace Kans::Hub
