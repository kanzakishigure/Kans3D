#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "EditorAssetChoice.h"
#include <string_view>
#include <vector>

namespace Kans
{
    class EditorAssetImportService;
    class AssetRegistry;
    class Project;
    class SourceAssetMetadata;
    KANS_EDITOR_API std::vector<EditorAssetChoice> BuildAssetChoices(Project&                                project,
                                                                     const AssetRegistry&                    registry,
                                                                     const std::vector<SourceAssetMetadata>& known,
                                                                     std::vector<EditorAssetChoice>*         files);
    std::string_view ProductNameFromKey(std::string_view key) noexcept;
    std::string ProductChoiceLabel(std::string_view name, const std::filesystem::path& source);
    void SortAssetChoices(std::vector<EditorAssetChoice>& choices);
    // Every asset of the project, also those whose file was never imported. `files` gets the files without
    // products whose contents are not known before the import.
    KANS_EDITOR_API std::vector<EditorAssetChoice> BuildAssetChoices(const EditorAssetImportService& imports,
                                                                     const AssetRegistry&            registry,
                                                                     std::vector<EditorAssetChoice>* files = nullptr);
}
