#pragma once
#include "Kans3D/Core/Base/Api.h"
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
    KANS_EDITOR_API std::filesystem::path CanonicalFile(const std::filesystem::path& file);
    KANS_EDITOR_API bool SameEditorSource(const std::filesystem::path& current, const std::filesystem::path& requested);
    // Saves through a checked, closed sibling file. For a new source, replace=false creates it exclusively.
    [[nodiscard]] KANS_EDITOR_API std::optional<AssetError>
    WriteEditorSource(const std::filesystem::path& file, const std::string& text, bool replace = true);
    // The project source of `file`; scans the sources again when it is new.
    KANS_EDITOR_API std::variant<SourceAssetMetadata, AssetError> FindSource(EditorAssetImportService&    service,
                                                                             const std::filesystem::path& file);
    KANS_EDITOR_API std::variant<std::monostate, AssetError> StartSavedSource(EditorAssetImportService&    service,
                                                                              const std::filesystem::path& file);
    // Starts rebuilding the project source `file` after an editor saved it; returns the status to
    // show ("Saved; building...", or why no build started).
    KANS_EDITOR_API std::string BuildSavedSource(EditorAssetImportService* service, const std::filesystem::path& file);
    // Turns the status of a started build into its end once the build is over: "Saved." or why it failed. Every
    // other status stays. Editors call it before they draw their status.
    KANS_EDITOR_API void
    UpdateSavedStatus(const EditorAssetImportService* service, const std::filesystem::path& file, std::string& status);
} // namespace Kans
