#pragma once
#include "ProjectFile.h"

namespace Kans
{
    // Read version fields even when a different editor owns the settings schema.
    // When validating a selection, also decode settings for projects we can open directly.
    enum class ProjectRead
    {
        Version,
        Summary,
        Selection,
        Full
    };
    [[nodiscard]] std::variant<ProjectFile, AssetError> ReadProject(const std::filesystem::path& file, ProjectRead mode);
    [[nodiscard]] std::variant<ProjectFile, AssetError> LoadCompatibleProject(const std::filesystem::path& file);
} // namespace Kans
