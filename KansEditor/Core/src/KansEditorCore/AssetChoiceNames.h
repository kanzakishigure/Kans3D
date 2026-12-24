#pragma once
#include "EditorAssetChoice.h"
#include <string_view>
#include <vector>

namespace Kans
{
    class EditorAssetImportService;
    class AssetRegistry;
    std::string_view ProductNameFromKey(std::string_view key) noexcept;
    std::string ProductChoiceLabel(std::string_view name, const std::filesystem::path& source);
    void SortAssetChoices(std::vector<EditorAssetChoice>& choices);
    std::vector<EditorAssetChoice> BuildAssetChoices(const EditorAssetImportService& imports, const AssetRegistry& registry);
}
