#pragma once
#include <filesystem>
#include <string>
#include <variant>
#include "Kans3D/Asset/AssetError.h"

namespace Kans
{
    class EditorAssetImportService;
    std::variant<std::monostate, AssetError> StartSavedSource(EditorAssetImportService& service,
                                                            const std::filesystem::path& file,
                                                            bool rebuildDependents = false);
    // Starts rebuilding the project source `file` after an editor saved it; returns the status to
    // show ("Saved; building...", or why no build started).
    std::string BuildSavedSource(EditorAssetImportService*    service,
                                 const std::filesystem::path& file,
                                 bool                         rebuildDependents = false);
} // namespace Kans
