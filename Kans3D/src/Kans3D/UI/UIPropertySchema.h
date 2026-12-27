#pragma once
#include <map>
#include <string>
#include <vector>
#include "Kans3D/Asset/AssetType.h"

namespace Kans
{
    struct UIPropertyInfo
    {
        std::string              Type;
        std::vector<std::string> Choices;
    };

    const std::map<std::string, UIPropertyInfo>& UIPropertySchema();
    const std::map<std::string, AssetType>&      UIAssetProperties();
} // namespace Kans
