#pragma once
#include <filesystem>
#include <optional>
#include <string>

namespace Kans
{
    // Empty extension selects a directory. Cancellation has no error.
    std::optional<std::filesystem::path> PickPath(const std::filesystem::path& initial,
                                                  const std::string&           title,
                                                  const std::string&           extension,
                                                  std::string&                 error);
} // namespace Kans
