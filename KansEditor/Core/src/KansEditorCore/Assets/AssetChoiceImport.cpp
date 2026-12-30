#include "kspch.h"
#include "AssetChoiceImport.h"

namespace Kans
{
    AssetChoiceImport& AssetChoiceImport::Get()
    {
        static AssetChoiceImport instance;
        return instance;
    }

    bool AssetChoiceImport::FileHolds(AssetType type)
    {
        return type == AssetType::Model || type == AssetType::Prefab || type == AssetType::StaticMesh ||
               type == AssetType::Mesh || type == AssetType::Skeleton || type == AssetType::AnimationClip;
    }

    std::string AssetChoiceImport::Label(const EditorAssetChoice& choice, const std::string& name) const
    {
        if (choice.Imported)
            return name;
        const State state = StateOf ? StateOf(choice.SourcePath) : State {};
        if (state.Fraction)
            return name + "  (importing " + std::to_string(int(*state.Fraction * 100)) + "%)";
        if (state.Waiting)
            return name + "  (waiting for import)";
        return name + (state.Error.empty() ? "  (not imported)" : "  (import failed: " + state.Error + ")");
    }

    void AssetChoiceImport::Use(const EditorAssetChoice& choice) const
    {
        if (!choice.Imported && Import)
            Import(choice.SourcePath);
    }

    void AssetChoiceImport::Use(AssetID asset) const
    {
        if (const auto file = Missing.find(asset); file != Missing.end() && Import)
            Import(file->second);
    }
} // namespace Kans
