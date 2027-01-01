#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstddef>
#include <filesystem>
#include <optional>
#include <vector>

namespace Kans
{
    KANS_API std::filesystem::path GetUserCacheDirectory();
    // Store a checksummed entry by atomically replacing its destination.
    KANS_API bool WriteUserCacheEntry(const std::filesystem::path&, const std::vector<std::byte>&);
    KANS_API std::optional<std::vector<std::byte>> ReadUserCacheEntry(const std::filesystem::path&,
                                                                      size_t maximumBytes);
} // namespace Kans
