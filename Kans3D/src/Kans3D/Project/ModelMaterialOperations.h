#pragma once
#include <filesystem>
#include "Kans3D/Asset/Importer/Material/MaterialSource.h"

namespace Kans
{
    class AssetRegistry;
    std::variant<MaterialSource, AssetError> EmbeddedMaterialSource(const AssetRegistry&         registry,
                                                                    const std::filesystem::path& directory,
                                                                    AssetID                      id,
                                                                    const std::string&           target);
} // namespace Kans
