#pragma once
#include <filesystem>
#include <string>
#include "Kans3D/Asset/Asset.h"

namespace Kans
{
    // A published Product the editor can reference from components.
    struct EditorAssetChoice
    {
        AssetID               ID;
        AssetType             Type = AssetType::None;
        std::string           Name;
        std::filesystem::path SourcePath; // Absolute path of the source file.
        // False for a file nothing was made of yet: ID is the one its asset will have, invalid when only
        // the import can tell what is inside, as with models.
        bool Imported = true;
    };
} // namespace Kans
