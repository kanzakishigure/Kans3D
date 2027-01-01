#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include "Kans3D/Asset/Importer/Material/MaterialSource.h"

namespace Kans
{
    class AssetRegistry;
    KANS_API std::variant<MaterialSource, AssetError> EmbeddedMaterialSource(const AssetRegistry&         registry,
                                                                             const std::filesystem::path& directory,
                                                                             AssetID                      id,
                                                                             const std::string&           target);
} // namespace Kans
