#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include "Kans3D/Asset/AssetError.h"
#include "Kans3D/Asset/SourceAssetMetaData.h"

namespace Kans
{
    class EditorAssetImportService;
    // The absolute path files are compared by.
    std::filesystem::path CanonicalFile(const std::filesystem::path& file);
    bool SameEditorSource(const std::filesystem::path& current, const std::filesystem::path& requested);
    // Saves through a checked, closed sibling file. For a new source, replace=false creates it exclusively.
    [[nodiscard]] std::optional<AssetError>
    WriteEditorSource(const std::filesystem::path& file, const std::string& text, bool replace = true);
    // The project source of `file`; scans the sources again when it is new.
    std::variant<SourceAssetMetadata, AssetError> FindSource(EditorAssetImportService&    service,
                                                             const std::filesystem::path& file);
    std::variant<std::monostate, AssetError> StartSavedSource(EditorAssetImportService& service,
                                                            const std::filesystem::path& file,
                                                            bool rebuildDependents = false);
    // Starts rebuilding the project source `file` after an editor saved it; returns the status to
    // show ("Saved; building...", or why no build started).
    std::string BuildSavedSource(EditorAssetImportService*    service,
                                 const std::filesystem::path& file,
                                 bool                         rebuildDependents = false);
    // Turns the status of a started build into its end once the build is over: "Saved." or why it failed. Every
    // other status stays. Editors call it before they draw their status.
    void UpdateSavedStatus(const EditorAssetImportService* service, const std::filesystem::path& file, std::string& status);
} // namespace Kans
