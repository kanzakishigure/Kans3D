#pragma once
#include "SpriteImport.h"
namespace Kans
{
    inline constexpr auto     SpriteSkeletonKey = "sprite-skeleton";
    inline std::string        SpriteCategoryKey(const std::string& category) { return "sprite-category/" + category; }
    std::optional<AssetError> ImportSpriteRig(const ImportContext&, std::vector<SpriteRegion>&, ImportResult&);
} // namespace Kans
