#pragma once
#include "AssetImporterBase.h"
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
    std::variant<SpriteAtlasSettings, AssetError> ParseSpriteAtlas(const std::string& text);
    std::variant<SpriteAtlasSettings, AssetError> ReadSpriteAtlas(const std::filesystem::path& file);
    std::string                                   WriteSpriteAtlas(const SpriteAtlasSettings& settings);

    struct AtlasFrame
    {
        AssetID            ID;
        SpriteRegion       Region;
        float              PixelsPerUnit;
        const TextureData* Picture;
    };
    struct AtlasPage
    {
        TextureData             Texture;
        std::vector<AtlasFrame> Frames;
        uint64_t                Used = 0;
    };
    std::vector<AtlasPage>
    PackSprites(const SpriteAtlasSettings&, std::vector<AtlasFrame>, std::vector<std::string>& warnings);

    class SpriteAtlasImporter final : public AssetImporterBase
    {
    public:
        uint32_t                               GetVersion() const override { return 2; }
        bool                                   RequiresProductBytes() const override { return true; }
        std::variant<ImportInputs, AssetError> DiscoverInputs(const ImportContext&) const override;
        std::variant<ImportResult, AssetError> Import(const ImportContext&) const override;
    };
} // namespace Kans
