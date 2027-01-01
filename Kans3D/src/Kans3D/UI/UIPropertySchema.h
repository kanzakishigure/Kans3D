#pragma once
#include "Kans3D/Core/Base/Api.h"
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

    KANS_API const std::map<std::string, UIPropertyInfo>& UIPropertySchema();
    KANS_API const std::map<std::string, AssetType>& UIAssetProperties();
} // namespace Kans
