#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <functional>
#include <map>
#include <optional>
#include <vector>
#include "EditorAssetChoice.h"

namespace Kans
{
    // What every asset picker shares: the choices list files that were never imported too, and choosing
    // one imports it. The editor connects its import queue; without it such a choice is only assigned.
    class AssetChoiceImport
    {
    public:
        struct State
        {
            bool                 Waiting = false; // Behind another import.
            std::optional<float> Fraction;        // Being imported.
            std::string          Error;
        };
        std::function<void(const std::filesystem::path&)>  Import;
        std::function<State(const std::filesystem::path&)> StateOf;
        // The choices without products: the file of each.
        std::map<AssetID, std::filesystem::path> Missing;
        // Files whose contents only their import tells: models with their meshes, skeletons and clips.
        std::vector<EditorAssetChoice> Files;

        static KANS_EDITOR_API AssetChoiceImport& Get();
        // Whether such a file can hold assets of the type.
        static KANS_EDITOR_API bool FileHolds(AssetType type);
        // The name; for a file without products also how far its import is.
        std::string Label(const EditorAssetChoice& choice) const { return Label(choice, choice.Name); }
        KANS_EDITOR_API std::string Label(const EditorAssetChoice& choice, const std::string& name) const;
        // Call for a chosen asset: imports it when nothing was made of it yet.
        KANS_EDITOR_API void Use(const EditorAssetChoice& choice) const;
        KANS_EDITOR_API void Use(AssetID asset) const;
    };
} // namespace Kans
