#pragma once
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Importer/ImportContext.h"
#include "Kans3D/Asset/Importer/Texture/TextureImportSettings.h"
namespace Kans
{
    std::optional<AssetError>
         MatchSpriteFrames(std::vector<SpriteRegion>& records, const std::vector<glm::uvec4>& boxes, LocalIDMap& ids);
    inline constexpr const char* SpriteSuffixes[] = {"_normal", "_mask", "_emission"};
    std::filesystem::path        SpriteMapPath(const std::filesystem::path&, size_t);
    void                         DiscoverSpriteMaps(const std::filesystem::path&, ImportInputs&);
    std::string SpriteMapHeader(const std::array<AssetID, 3>& maps, std::vector<AssetID>& dependencies);
    bool SpritePixelVisible(const TextureData& picture, size_t index);
    std::vector<glm::uvec4>                             CutSprites(const TextureData&, const SpriteSettings&);
    std::variant<std::vector<SpriteRegion>, AssetError> ReadSpriteRecords(const std::string&);
    std::string                                         WriteSpriteRecords(const std::vector<SpriteRegion>&);
    std::variant<std::monostate, AssetError>
    ImportSprites(const ImportContext&, const TextureData&, const SpriteSettings&, ImportResult&);
} // namespace Kans
