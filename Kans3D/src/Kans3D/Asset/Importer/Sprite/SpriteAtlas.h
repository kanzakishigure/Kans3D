#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Asset/Importer/AssetImporterBase.h"
#include "SpriteImport.h"

namespace Kans
{
    struct SpriteAtlasSettings
    {
        std::vector<std::string> Sources;
        uint32_t                 Size = 2048, Padding = 4;
        bool                     Compress = false;
        TextureFilter            Filter   = TextureFilter::Linear;
    };
    KANS_API std::variant<SpriteAtlasSettings, AssetError> ParseSpriteAtlas(const std::string& text);
    KANS_API std::variant<SpriteAtlasSettings, AssetError> ReadSpriteAtlas(const std::filesystem::path& file);
    KANS_API std::string WriteSpriteAtlas(const SpriteAtlasSettings& settings);

    struct AtlasFrame
    {
        AssetID            ID;
        SpriteRegion       Region;
        float              PixelsPerUnit;
        const TextureData* Picture;
        std::array<const TextureData*, 3> Maps {};
    };
    struct AtlasPage
    {
        TextureData             Texture;
        std::vector<AtlasFrame> Frames;
        uint64_t                Used = 0;
        std::array<TextureData, 3> Maps {};
    };
    std::vector<AtlasPage>
    PackSprites(const SpriteAtlasSettings&, std::vector<AtlasFrame>, std::vector<std::string>& warnings);

    class SpriteAtlasImporter final : public AssetImporterBase
    {
    public:
        uint32_t                               GetVersion() const override { return 4; }
        bool                                   RequiresProductBytes() const override { return true; }
        std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
