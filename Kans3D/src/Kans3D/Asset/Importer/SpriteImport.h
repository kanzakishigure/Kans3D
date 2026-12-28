#pragma once
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "ImportContext.h"
#include "TextureImportSettings.h"
namespace Kans
{
    std::vector<glm::uvec4>                             CutSprites(const TextureData&, const SpriteSettings&);
    std::variant<std::vector<SpriteRegion>, AssetError> ReadSpriteRecords(const std::string&);
    std::string                                         WriteSpriteRecords(const std::vector<SpriteRegion>&);
    std::variant<std::monostate, AssetError>
    ImportSprites(const ImportContext&, const TextureData&, const SpriteSettings&, ImportResult&);
} // namespace Kans
