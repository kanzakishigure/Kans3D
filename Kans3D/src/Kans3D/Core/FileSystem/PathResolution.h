#pragma once
#include "Kans3D/Core/Base/Api.h"

#include <filesystem>

namespace Kans
{
    // Resolve links in the existing prefix and allow a missing destination.
    KANS_API std::filesystem::path ResolvePath(const std::filesystem::path& path, std::error_code& error);
    KANS_API std::filesystem::path ResolvePath(const std::filesystem::path& path);

    // Both arguments must be resolved. An empty result indicates an outside path.
    KANS_API std::filesystem::path RelativePathWithin(const std::filesystem::path& path,
                                                      const std::filesystem::path& root);
} // namespace Kans
