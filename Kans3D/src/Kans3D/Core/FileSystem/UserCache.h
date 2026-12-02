#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <vector>

namespace Kans
{
    std::filesystem::path GetUserCacheDirectory();
    // Store a checksummed entry by atomically replacing its destination.
    bool WriteUserCacheEntry(const std::filesystem::path&, const std::vector<std::byte>&);
    std::optional<std::vector<std::byte>> ReadUserCacheEntry(const std::filesystem::path&, size_t maximumBytes);
} // namespace Kans
